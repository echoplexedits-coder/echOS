#include <echos/module.h>
#include <echos/unistd.h>
#include <echos/string.h>

#define LIMIT (2u * 1024 * 1024)
#define PAGE 4096
#define RW (ECHOS_PROT_READ | ECHOS_PROT_WRITE)
#define PRIVATE (ECHOS_MAP_PRIVATE | ECHOS_MAP_ANONYMOUS)

#include "elf64.h"

static bool fits(size_t offset, size_t bytes, size_t size) {
    return offset <= size && bytes <= size - offset;
}

void module_close(struct module *m) {
    if (m->base) munmap(m->base, m->size);
    *m = (struct module){0};
}

/* Only relative relocations are independent of other libraries and TLS. */
static bool relocate(struct module *m, size_t addr, size_t len) {
    if (!fits(addr, len, m->size) || addr % 8) return false;
    struct dynamic *d = (void *)(m->base + addr);
    size_t hash = 0, rela = 0, bytes = 0;
    bool terminated = false;
    for (size_t i = 0; i < len / sizeof(*d); i++) {
        if (!d[i].tag) { terminated = true; break; }
        size_t v = d[i].value;
        switch (d[i].tag) {
            case 4: hash = v; break;
            case 5: m->strings = v; break;
            case 6: m->symbols = v; break;
            case 7: rela = v; break;
            case 8: bytes = v; break;
            case 9: if (v != sizeof(struct relocation)) return false; break;
            case 10: m->names = v; break;
            case 11: if (v != sizeof(struct symbol)) return false; break;
            case 1: case 12: case 13: case 17: case 22: case 23:
            case 25: case 26: case 36: return false;
        }
    }
    if (!terminated || !hash || hash % 4 || !fits(hash, 8, m->size) ||
        !m->symbols || m->symbols % 8 || !m->strings ||
        !fits(m->strings, m->names, m->size)) return false;
    m->count = ((uint32_t *)(m->base + hash))[1];
    if (!fits(m->symbols, m->count * sizeof(struct symbol), m->size) ||
        !fits(rela, bytes, m->size) || rela % 8 ||
        bytes % sizeof(struct relocation)) return false;
    struct relocation *r = (void *)(m->base + rela);
    for (size_t i = 0; i < bytes / sizeof(*r); i++) {
        if (r[i].info != 8 || r[i].addend >= m->size ||
            !fits(r[i].offset, 8, m->size) || r[i].offset % 8) return false;
        *(uintptr_t *)(m->base + r[i].offset) = (uintptr_t)m->base + r[i].addend;
    }
    return true;
}

static bool load(struct module *m, uint8_t *file, size_t n) {
    struct header *h = (void *)file;
    if (n < sizeof(*h) || memcmp(h->ident, "\177ELF\2\1\1", 7) ||
        h->machine != 62 || h->type != 3 || h->stride != sizeof(struct segment) ||
        h->count > 64 || h->phoff % 8 ||
        !fits(h->phoff, h->count * h->stride, n)) return false;
    struct segment *p = (void *)(file + h->phoff);
    size_t dyn = 0, length = 0;
    for (int i = 0; i < h->count; i++) {
        struct segment s = p[i];
        if (s.type == 3 || s.type == 7) return false; /* interpreter or TLS */
        if (s.type == 2) { dyn = s.addr; length = s.bytes; }
        if (s.type != 1 || !s.memory) continue;
        if (s.bytes > s.memory || !fits(s.offset, s.bytes, n) ||
            !fits(s.addr, s.memory, LIMIT) || (s.flags & 3) == 3 ||
            !(s.flags & 4) || s.alignment > PAGE) return false;
        size_t end = (s.addr + s.memory + PAGE - 1) & ~(size_t)(PAGE - 1);
        if (end > m->size) m->size = end;
    }
    if (!m->size || !length) return false;
    uint8_t *base = mmap(NULL, m->size, RW, PRIVATE);
    if (base == MAP_FAILED) return false;
    m->base = base;
    /* Commit every page before applying per-segment permissions. */
    memset(base, 0, m->size);
    for (int i = 0; i < h->count; i++)
        if (p[i].type == 1 && p[i].memory)
            memcpy(base + p[i].addr, file + p[i].offset, p[i].bytes);
    if (!relocate(m, dyn, length)) return false;
    size_t previous = 0;
    for (int i = 0; i < h->count; i++) {
        struct segment s = p[i];
        if (s.type != 1 || !s.memory) continue;
        size_t start = s.addr & ~(size_t)(PAGE - 1);
        int prot = ECHOS_PROT_READ | (s.flags & 2 ? ECHOS_PROT_WRITE : 0) |
                   (s.flags & 1 ? ECHOS_PROT_EXEC : 0);
        if (start < previous || mprotect(base + start, s.addr + s.memory - start, prot))
            return false;
        previous = s.addr + s.memory;
    }
    return true;
}

bool module_open(struct module *out, const char *path) {
    *out = (struct module){0};
    int fd = open(path, O_RDONLY);
    if (fd < 0) return false;
    uint8_t *file = mmap(NULL, LIMIT, RW, PRIVATE);
    bool ok = false;
    if (file != MAP_FAILED) {
        size_t n = 0;
        uint8_t chunk[512];
        while (n < LIMIT) {
            int got = read(fd, chunk, sizeof(chunk));
            if (got < 0) break;
            if (!got) { ok = load(out, file, n); break; }
            if ((size_t)got > LIMIT - n) break;
            memcpy(file + n, chunk, got);
            n += got;
        }
        munmap(file, LIMIT);
    }
    close(fd);
    if (!ok) module_close(out);
    return ok;
}

void *module_function(const struct module *m, const char *name) {
    if (!m->base) return NULL;
    const struct symbol *symbols = (void *)(m->base + m->symbols);
    size_t len = strlen(name) + 1;
    for (size_t i = 0; i < m->count; i++) {
        const struct symbol *s = symbols + i;
        if (s->info == 0x12 && s->section && s->value < m->size &&
            fits(s->name, len, m->names) &&
            !memcmp(m->base + m->strings + s->name, name, len))
            return m->base + s->value;
    }
    return NULL;
}
