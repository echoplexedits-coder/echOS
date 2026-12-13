/* Minimal eager x86-64 linker for trusted freestanding PIE applications.
 * The interpreter itself must have zero runtime relocations. */
#include <echos/module.h>
#include <echos/abi.h>
#include "../lib/elf64.h"

struct program {
    const struct segment *ph;
    size_t count;
    uintptr_t base;
};

/* Only access tables and relocation targets inside appropriate PT_LOADs. */
static void *range(const struct program *p, size_t off, size_t bytes, bool write) {
    for (size_t i = 0; i < p->count; i++) {
        const struct segment *s = p->ph + i;
        if (s->type != 1 || off < s->addr || (write && !(s->flags & 2))) continue;
        size_t delta = off - s->addr;
        size_t limit = write ? s->memory : s->bytes;
        if (delta < limit && bytes <= limit - delta)
            return (void *)(p->base + off);
    }
    return NULL;
}

static const char *name_at(const char *strings, size_t size, size_t off) {
    for (size_t i = off; i < size && i - off < 128; i++)
        if (!strings[i]) return strings + off;
    return NULL;
}

static bool bind(const struct program *p, const struct segment *dynamic) {
    const struct dynamic *d = range(p, dynamic->addr, dynamic->bytes, false);
    if (!d || dynamic->addr % 8) return false;
    size_t names = 0, str = 0, sym = 0, needed = 0, plt = 0, bytes = 0;
    size_t rela = 0, relasz = 0;
    bool end = false;
    for (size_t i = 0; i < dynamic->bytes / sizeof(*d); i++) {
        size_t value = d[i].value;
        if (!d[i].tag) { end = true; break; }
        switch (d[i].tag) {
            case 1: if (needed || !value) return false; needed = value; break;
            case 2: bytes = value; break;
            case 5: str = value; break;
            case 6: sym = value; break;
            case 10: names = value; break;
            case 11: if (value != sizeof(struct symbol)) return false; break;
            case 20: if (value != 7) return false; break; /* DT_RELA */
            case 23: plt = value; break;
            case 7: rela = value; break;
            case 8: relasz = value; break;
            case 9: if (value != sizeof(struct relocation)) return false; break;
            case 12: case 13: case 17: case 22:
            case 25: case 26: case 36: return false;
        }
    }
    if (!end || !needed || !sym || sym % 8 || !str || !plt || plt % 8 ||
        !bytes || bytes % sizeof(struct relocation)) return false;
    const char *strings = range(p, str, names, false);
    const struct relocation *r = range(p, plt, bytes, false);
    if (!strings || !r) return false;
    const char *lib = name_at(strings, names, needed);
    if (!lib) return false;
    char path[16] = "/";
    size_t n = 0;
    while (lib[n]) {
        char c = lib[n];
        if (n >= 12 || !((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                         (n && c == '.'))) return false;
        path[n + 1] = c;
        n++;
    }
    if (relasz) {
        if (!rela || rela % 8 || relasz % sizeof(struct relocation)) return false;
        const struct relocation *relative = range(p, rela, relasz, false);
        if (!relative) return false;
        for (size_t i = 0; i < relasz / sizeof(*relative); i++) {
            const struct relocation *a = relative + i;
            if (a->info != 8 || a->offset % 8 ||
                !range(p, a->addend, 1, false)) return false;
            uintptr_t *dest = range(p, a->offset, sizeof(*dest), true);
            if (!dest) return false;
            *dest = p->base + a->addend;
        }
    }
    struct module m;
    if (!n || !module_open(&m, path)) return false;
    for (size_t i = 0; i < bytes / sizeof(*r); i++) {
        size_t index = r[i].info >> 32;
        if ((uint32_t)r[i].info != 7 || r[i].addend || r[i].offset % 8 ||
            index > (UINT64_MAX - sym) / sizeof(struct symbol)) return false;
        const struct symbol *s = range(p, sym + index * sizeof(*s), sizeof(*s), false);
        uintptr_t *target = range(p, r[i].offset, sizeof(*target), true);
        if (!s || !target || s->section) return false;
        const char *name = name_at(strings, names, s->name);
        void *fn = name ? module_function(&m, name) : NULL;
        if (!fn) return false;
        *target = (uintptr_t)fn;
    }
    return true;
}

uintptr_t link_program(const uintptr_t *stack) {
    const uintptr_t *aux = stack + stack[0] + 2;
    while (*aux) aux++;
    struct program p = {0};
    uintptr_t entry = 0, interp = 0;
    for (aux++; *aux; aux += 2) {
        switch (*aux) {
            case AT_PHDR: p.ph = (void *)aux[1]; break;
            case AT_PHNUM: p.count = aux[1]; break;
            case AT_PHENT: if (aux[1] != sizeof(*p.ph)) return 0; break;
            case AT_ENTRY: entry = aux[1]; break;
            case AT_BASE: interp = aux[1]; break;
        }
    }
    if (!p.ph || !interp || !entry || p.count > 64) return 0;
    const struct segment *dyn = NULL;
    for (size_t i = 0; i < p.count; i++) {
        if (p.ph[i].type == 6) p.base = (uintptr_t)p.ph - p.ph[i].addr;
        if (p.ph[i].type == 2) dyn = &p.ph[i];
        if (p.ph[i].type == 7) return 0; /* TLS */
    }
    return p.base == ELF_LOAD_MIN && dyn && bind(&p, dyn) ? entry : 0;
}
