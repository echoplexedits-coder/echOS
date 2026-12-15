/*
 * EchOS — native user processes.
 *
 * A process is one executable, one private address space, one user stack, one
 * descriptor table and one thread. Creation is a straight line, and every step
 * that can fail undoes itself:
 *
 *   validate spec -> resolve path -> find slot -> new space
 *   -> elf_load (validates the whole file, then maps it)
 *   -> build the initial stack
 *   -> install the standard descriptors -> publish the slot
 *
 * Until the slot is published nothing else in the kernel can see the process,
 * so a failure at any point simply destroys the space it had been building:
 * the loader only ever adds mappings to a fresh space, which makes
 * vmm_space_destroy() a complete cleanup rather than a best effort.
 *
 * The initial stack is the SysV-process-startup shape, built top-down inside
 * the 16 KiB user stack:
 *
 *   high  strings: argv[argc-1] ... argv[0] then env strings
 *         padding to 16 bytes
 *         argc                     <- rsp at the entry point
 *         argv[0..argc-1], NULL
 *         envp[0..envc-1], NULL
 *         auxv pairs ..., AT_NULL 0
 *   low   0x...FFF0000  USER_STACK_BASE (the stack never grows below this,
 *                                        because everything above it that the
 *                                        program uses is mapped on demand --
 *                                        and nothing maps below it)
 *
 * rsp is 16-byte aligned at the entry point and every pointer in the block
 * points into mapped, user-readable stack memory. If argv, envp and the auxv
 * do not fit in USER_STACK_HEADROOM the process is refused, never truncated.
 */

#include <echos/process.h>
#include <echos/gfxipc.h>
#include <echos/syscall.h>
#include <echos/elf.h>
#include <echos/fd.h>
#include <echos/thread.h>
#include <echos/scheduler.h>
#include <echos/irq.h>
#include <echos/vmm.h>
#include <echos/pmm.h>
#include <echos/vfs.h>
#include <echos/gdt.h>
#include <echos/pit.h>
#include <echos/abi.h>
#include <echos/vma.h>
#include <echos/types.h>
#include <echos/panic.h>
#include <echos/kprintf.h>
#include <echos/signal.h>
#include "process_internal.h"

#define PAGE VMM_PAGE_SIZE

/* kernel/proc/entry.S builds the iretq frame with these selector values. */
void enter_user_mode(uint64_t entry, uint64_t stack)
    __attribute__((noreturn));
void enter_user_mode_regs(const struct user_regs *regs)
    __attribute__((noreturn));

_Static_assert(GDT_USER_CODE_SEL == 0x23, "entry.S pushes CS 0x23");
_Static_assert(GDT_USER_DATA_SEL == 0x1B, "entry.S pushes SS 0x1B");

_Static_assert(PROCESS_ARG_MAX <= 16, "argv array is sized for PROCESS_ARG_MAX");
_Static_assert(PROCESS_ENV_MAX <= 16, "envp array is sized for PROCESS_ENV_MAX");

/* Environment every process gets unless the caller supplies its own. */
static const char *const default_environment[] = {
    "ECHOS=1",
    "PATH=/BIN",
    "TERM=none",
};
#define DEFAULT_ENVIRONMENT_COUNT \
    ((uint32_t)(sizeof(default_environment) / sizeof(default_environment[0])))

/* The slot layout lives in process_internal.h, shared with signal.c. */
struct process processes[PROCESS_MAX];
static uint32_t next_pid = 1;
static uint64_t process_created;
static uint64_t process_killed;
static uint64_t cow_faults;
static uint64_t demand_pages;

/* ------------------------------------------------------------------------- */
/* Small helpers                                                             */
/* ------------------------------------------------------------------------- */

static uint64_t string_length(const char *text) {
    uint64_t length = 0;
    while (text[length] != '\0') {
        length++;
    }
    return length;
}

/* Copy at most size-1 bytes and terminate; true when it all fit. */
static bool copy_string(char *target, const char *source, uint64_t size) {
    uint64_t i = 0;
    while (source[i] != '\0' && i + 1 < size) {
        target[i] = source[i];
        i++;
    }
    target[i] = '\0';
    return source[i] == '\0';
}

static void zero_frame(uint64_t frame) {
    uint64_t *words = (uint64_t *)vmm_phys_to_virt(frame);
    for (uint64_t i = 0; i < PAGE / sizeof(uint64_t); i++) {
        words[i] = 0;
    }
}

/*
 * Write `length` bytes into `space` at `address` through the direct map. Used
 * only for the process's own newly created stack, whose pages this file just
 * mapped; a missing page is a bug here, not a user error.
 */
static bool space_write(uint64_t space, uint64_t address, const void *data,
                        uint64_t length) {
    const uint8_t *source = data;
    uint64_t done = 0;
    while (done < length) {
        uint64_t at = address + done;
        uint64_t page = at & ~(PAGE - 1);
        uint64_t within = at - page;
        uint64_t chunk = PAGE - within;
        if (chunk > length - done) {
            chunk = length - done;
        }
        uint64_t frame = vmm_space_translate(space, page);
        if (frame == 0) {
            return false;
        }
        uint8_t *target = (uint8_t *)vmm_phys_to_virt(frame & ~(PAGE - 1));
        for (uint64_t i = 0; i < chunk; i++) {
            target[within + i] = source[done + i];
        }
        done += chunk;
    }
    return true;
}

/* Map the whole user stack, zeroed, writable, non-executable. */
static bool map_user_stack(uint64_t space, uint64_t size) {
    for (uint64_t address = USER_STACK_TOP - size; address < USER_STACK_TOP;
         address += PAGE) {
        uint64_t frame = pmm_alloc_frame();
        if (frame == 0) {
            return false;
        }
        if (!vmm_space_map_page(space, address, frame,
                                VMM_WRITABLE | VMM_NO_EXECUTE)) {
            pmm_free_frame(frame);
            return false;
        }
        zero_frame(frame);
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/* Initial stack                                                             */
/* ------------------------------------------------------------------------- */

struct stack_builder {
    uint64_t space;
    uint64_t cursor;
    bool ok;
};

static bool stack_push(struct stack_builder *builder, const void *data,
                       uint64_t length) {
    if (!builder->ok) {
        return false;
    }
    if (length > builder->cursor - USER_STACK_BASE) {
        builder->ok = false;
        return false;
    }
    builder->cursor -= length;
    if (!space_write(builder->space, builder->cursor, data, length)) {
        builder->ok = false;
        return false;
    }
    return true;
}

static bool stack_push_u64(struct stack_builder *builder, uint64_t value) {
    return stack_push(builder, &value, sizeof(value));
}

static bool build_initial_stack(uint64_t space, const struct elf_image *image,
                                const struct process_spec *spec,
                                uint64_t interpreter_base, bool gnu,
                                uint64_t *rsp_out) {
    if (!map_user_stack(space, gnu ? GNU_STACK_SIZE : USER_STACK_SIZE)) {
        return false;
    }

    static const char *const gnu_env[] = {
        "PATH=/BIN", "HOME=/", "LANG=C", "LD_LIBRARY_PATH=/LIB"
    };
    const char *const *envp = gnu ? gnu_env : default_environment;
    uint32_t envc = gnu ? sizeof(gnu_env) / sizeof(*gnu_env) : DEFAULT_ENVIRONMENT_COUNT;
    if (spec->envp != NULL) {
        envp = spec->envp;
        envc = spec->envc;
    }

    uint64_t argv_pointers[PROCESS_ARG_MAX];
    uint64_t env_pointers[PROCESS_ENV_MAX];

    struct stack_builder builder = {
        .space = space,
        .cursor = USER_STACK_TOP,
        .ok = true,
    };

    /*
     * Strings first, highest addresses first, so the pointer block below them
     * can be built without moving anything. Environment strings sit below the
     * argument strings; the order inside each array is preserved because the
     * pointers are what the program reads.
     */
    for (uint32_t i = envc; i > 0; i--) {
        const char *text = envp[i - 1];
        uint64_t length = string_length(text) + 1;
        if (!stack_push(&builder, text, length)) {
            return false;
        }
        env_pointers[i - 1] = builder.cursor;
    }
    for (uint32_t i = spec->argc; i > 0; i--) {
        const char *text = spec->argv[i - 1];
        uint64_t length = string_length(text) + 1;
        if (!stack_push(&builder, text, length)) {
            return false;
        }
        argv_pointers[i - 1] = builder.cursor;
    }

    /* AT_ENTRY names the program even when the interpreter runs first. */
    struct {
        uint64_t key;
        uint64_t value;
    } auxv[16];
    uint64_t auxv_count = 0;
    if (gnu) {
        uint64_t seed[2];
        if (hardware_random(seed, 2) != 0 ||
            !stack_push(&builder, seed, sizeof(seed))) return false;
        auxv[auxv_count].key = 25; /* AT_RANDOM, 16 bytes for glibc guards */
        auxv[auxv_count++].value = builder.cursor;
        if (!stack_push(&builder, spec->path, string_length(spec->path) + 1))
            return false;
        auxv[auxv_count].key = 31; /* AT_EXECFN */
        auxv[auxv_count++].value = builder.cursor;
        auxv[auxv_count].key = 17; /* AT_CLKTCK */
        auxv[auxv_count++].value = timer_frequency();
        /* Unprivileged single-user ABI, with no set-ID transitions. */
        for (unsigned key = 11; key <= 14; key++) {
            auxv[auxv_count].key = key; /* UID, EUID, GID, EGID */
            auxv[auxv_count++].value = GNU_USER_ID;
        }
        auxv[auxv_count].key = 23; /* AT_SECURE */
        auxv[auxv_count++].value = 0;
    }
    if (image->phdr_address != 0) {
        auxv[auxv_count].key = AT_PHDR;
        auxv[auxv_count].value = image->phdr_address;
        auxv_count++;
        auxv[auxv_count].key = AT_PHENT;
        auxv[auxv_count].value = image->phdr_size;
        auxv_count++;
        auxv[auxv_count].key = AT_PHNUM;
        auxv[auxv_count].value = image->phdr_count;
        auxv_count++;
    }
    auxv[auxv_count].key = AT_PAGESZ;
    auxv[auxv_count].value = PAGE;
    auxv_count++;
    auxv[auxv_count].key = AT_BASE;
    auxv[auxv_count].value = interpreter_base;
    auxv_count++;
    auxv[auxv_count].key = AT_ENTRY;
    auxv[auxv_count].value = image->entry;
    auxv_count++;

    /*
     * The block is: argc, argv, NULL, envp, NULL, auxv pairs, AT_NULL 0. Its
     * size decides where it must start so that rsp lands 16-byte aligned.
     */
    uint64_t block_bytes = 8 * (3 + (uint64_t)spec->argc + envc) +
                           16 * (auxv_count + 1);
    uint64_t block = builder.cursor & ~(uint64_t)0xF;
    if ((block_bytes % 16) != 0) {
        /*
         * An odd number of 8-byte slots. Starting the block 8 bytes lower
         * keeps rsp -- which points at argc -- on a 16-byte boundary, which
         * is what the SysV entry state promises and what crt0 relies on.
         */
        block -= 8;
    }
    if (block > builder.cursor || block <= USER_STACK_BASE) {
        return false;
    }

    /* Auxv terminator is written first, so it ends up last in the vector. */
    builder.cursor = block;
    if (!stack_push_u64(&builder, 0) || !stack_push_u64(&builder, 0)) {
        return false;
    }
    for (uint64_t i = auxv_count; i > 0; i--) {
        if (!stack_push_u64(&builder, auxv[i - 1].value) ||
            !stack_push_u64(&builder, auxv[i - 1].key)) {
            return false;
        }
    }
    if (!stack_push_u64(&builder, 0)) { /* envp terminator */
        return false;
    }
    for (uint32_t i = envc; i > 0; i--) {
        if (!stack_push_u64(&builder, env_pointers[i - 1])) {
            return false;
        }
    }
    if (!stack_push_u64(&builder, 0)) { /* argv terminator */
        return false;
    }
    for (uint32_t i = spec->argc; i > 0; i--) {
        if (!stack_push_u64(&builder, argv_pointers[i - 1])) {
            return false;
        }
    }
    if (!stack_push_u64(&builder, (uint64_t)spec->argc)) {
        return false;
    }

    if (!builder.ok) {
        return false;
    }
    if (builder.cursor != block - block_bytes) {
        return false; /* the layout arithmetic above is wrong; do not guess */
    }
    if ((builder.cursor & 0xF) != 0) {
        return false; /* rsp must be 16-byte aligned at the entry point */
    }
    /*
     * Refuse rather than run with a stack that leaves the program no room:
     * everything the program can use beyond this was already zeroed, but only
     * the part that is not initial data is really its own.
     */
    if (USER_STACK_TOP - builder.cursor > USER_STACK_HEADROOM) {
        return false;
    }

    *rsp_out = builder.cursor;
    return true;
}

/* ------------------------------------------------------------------------- */
/* VFS source for the loader                                                 */
/* ------------------------------------------------------------------------- */

struct vfs_elf_source {
    struct vfs_node node;
};

static bool vfs_elf_read(void *context, uint64_t offset, void *buffer,
                         uint64_t length) {
    struct vfs_elf_source *source = context;
    if (source == NULL || length == 0) {
        return length == 0;
    }
    size_t bytes_read = 0;
    if (!vfs_read(&source->node, offset, buffer, (size_t)length, &bytes_read)) {
        return false;
    }
    return bytes_read == (size_t)length;
}

/* ------------------------------------------------------------------------- */
/* Creation                                                                  */
/* ------------------------------------------------------------------------- */

static struct process *free_slot(void) {
    for (uint64_t i = 0; i < PROCESS_MAX; i++) {
        if (processes[i].pid == 0 || processes[i].state == PROCESS_REAPED) {
            return &processes[i];
        }
    }
    return NULL;
}

static uint32_t slot_index(const struct process *process) {
    return (uint32_t)(process - processes);
}

static struct process *process_by_pid(uint32_t pid) {
    for (uint64_t i = 0; i < PROCESS_MAX; i++) {
        if (processes[i].pid == pid && processes[i].state != PROCESS_REAPED) {
            return &processes[i];
        }
    }
    return NULL;
}

/*
 * The one place a process state changes. An illegal edge is a kernel bug, not
 * a user error: silently allowing it would leave a process in a state the
 * rest of the kernel never expects (ready and blocked at once, zombie and
 * running at once), so it is a panic.
 */
static bool transition_allowed(enum process_state from,
                               enum process_state to) {
    switch (from) {
        case PROCESS_CREATED:
            return to == PROCESS_READY || to == PROCESS_REAPED;
        case PROCESS_READY:
            return to == PROCESS_RUNNING || to == PROCESS_REAPED;
        case PROCESS_RUNNING:
            /*
             * A stop is taken by the process's own thread at a return-to-user
             * boundary, so the edge is RUNNING -> STOPPED: process_stop() is
             * called from signal_deliver_pending(), which runs in the very
             * thread that is about to park. Leaving this edge out made the
             * first SIGTSTP delivered to a ring 3 program a kernel panic.
             */
            return to == PROCESS_BLOCKED || to == PROCESS_STOPPED ||
                   to == PROCESS_ZOMBIE || to == PROCESS_REAPED;
        case PROCESS_BLOCKED:
            /*
             * BLOCKED -> STOPPED is legal but never taken today: a blocked
             * process is interrupted first, so its own thread returns from the
             * blocking call as RUNNING and stops from there. It is allowed so
             * that a future wake-and-stop path does not have to change this
             * table, and it is documented as unused rather than pretended to
             * be exercised.
             */
            return to == PROCESS_READY || to == PROCESS_RUNNING ||
                   to == PROCESS_STOPPED || to == PROCESS_REAPED;
        /*
         * Milestone 18. A process stops from RUNNING (its own thread parks
         * itself at a return-to-user boundary) or from BLOCKED (it was woken
         * to take the stop), and it resumes as RUNNING because the parked
         * thread picks up exactly where it stopped. A stopped process may be
         * killed, so ZOMBIE/REAPED are legal too.
         */
        case PROCESS_STOPPED:
            return to == PROCESS_RUNNING || to == PROCESS_READY ||
                   to == PROCESS_ZOMBIE || to == PROCESS_REAPED;
        case PROCESS_ZOMBIE:
            return to == PROCESS_REAPED;
        case PROCESS_REAPED:
            return to == PROCESS_CREATED; /* slot reused by a new process */
    }
    return false;
}

static void process_set_state(struct process *process, enum process_state to) {
    if (process->pid == 0) {
        /* A slot that was never published has no state to maintain. */
        process->state = to;
        return;
    }
    if (!transition_allowed(process->state, to)) {
        kprintf("Process %u   : illegal transition %s -> %s\n",
                process->pid, process_state_name(process->state),
                process_state_name(to));
        panic("process: illegal state transition");
    }
    process->state = to;
}

/*
 * Load a program into a brand new address space. This is the whole
 * transactional front half of both process_create() and process_exec(): it
 * either returns a fully built (space, entry, rsp) triple or destroys what it
 * made and reports the error. Callers commit it -- or throw it away -- after.
 */
static bool gnu_path(const char *path) {
    size_t n = string_length(path);
    return n >= 4 && path[n-4] == '.' && path[n-3] == 'G' &&
           path[n-2] == 'N' && path[n-1] == 'U';
}

static bool build_image(const char *path, const struct process_spec *spec,
                        uint64_t *space_out, uint64_t *entry_out,
                        uint64_t *rsp_out, enum process_error *error,
                        enum elf_status *elf) {
    struct vfs_node node;
    if (!vfs_lookup(path, &node)) {
        *error = PROCESS_ERR_NOT_FOUND;
        return false;
    }
    if (node.type != VFS_NODE_FILE) {
        *error = PROCESS_ERR_NOT_FILE;
        return false;
    }

    uint64_t space = vmm_create_space();
    if (space == 0) {
        *error = PROCESS_ERR_MEMORY;
        return false;
    }

    struct vfs_elf_source vfs_source = {.node = node};
    struct elf_source source = {
        .context = &vfs_source,
        .read = vfs_elf_read,
        .size = node.size,
    };
    struct elf_image image;
    uint64_t interpreter_base = 0, interpreter_entry = 0;
    enum elf_status status = elf_load(space, &source, &image);
    /* Both interpreters have fixed install paths. Never follow an
     * arbitrary PT_INTERP string supplied by an executable. */
    size_t n = string_length(path);
    bool ext = n >= 4 && path[n-4] == '.';
    bool pie = ext && path[n-3] == 'P' && path[n-2] == 'I' && path[n-1] == 'E';
    bool gnu = gnu_path(path);
    if (gnu && status == ELF_OK) status = ELF_ERR_DYNAMIC;
    if (status == ELF_ERR_TYPE && (pie || gnu)) {
        struct vfs_elf_source ld;
        status = ELF_ERR_DYNAMIC;
        if (vfs_lookup(gnu ? "/LIB/LD.SO" : "/BIN/LD.SO", &ld.node) &&
            ld.node.type == VFS_NODE_FILE) {
            struct elf_source linker = {
                .context = &ld, .read = vfs_elf_read, .size = ld.node.size
            };
            struct elf_pair pair;
            status = elf_map_pair(space, &source, &linker, &pair);
            if (status == ELF_OK) {
                image = pair.program;
                interpreter_base = pair.interpreter_base;
                interpreter_entry = pair.interpreter.entry;
            }
        }
    }
    if (status != ELF_OK) {
        vmm_space_destroy(space);
        *elf = status;
        *error = PROCESS_ERR_ELF;
        return false;
    }

    uint64_t rsp = 0;
    if (!build_initial_stack(space, &image, spec, interpreter_base, gnu, &rsp)) {
        /* Nothing was published; the space holds every frame it got. */
        vmm_space_destroy(space);
        *error = PROCESS_ERR_STACK;
        return false;
    }

    /*
     * The entry point and the initial stack are what the CPU is handed. A
     * failure here would be a loader/stack bug, not a bad file, so it is a
     * panic: running with either value wrong cannot be recovered from.
     */
    if (vmm_space_translate(space, image.entry) == 0) {
        panic("process: the loaded entry point is not mapped");
    }
    if (vmm_space_translate(space, rsp) == 0) {
        panic("process: the initial stack pointer is not mapped");
    }

    *space_out = space;
    *entry_out = interpreter_entry ? interpreter_entry : image.entry;
    *rsp_out = rsp;
    *error = PROCESS_OK;
    *elf = ELF_OK;
    return true;
}

static bool spec_valid(const struct process_spec *spec) {
    if (spec == NULL || spec->path == NULL || spec->name == NULL) {
        return false;
    }
    if (spec->argc == 0 || spec->argc > PROCESS_ARG_MAX || spec->argv == NULL) {
        return false;
    }
    for (uint32_t i = 0; i < spec->argc; i++) {
        if (spec->argv[i] == NULL) {
            return false;
        }
        if (string_length(spec->argv[i]) >= PROCESS_STRING_MAX) {
            return false;
        }
    }
    if (spec->envc > PROCESS_ENV_MAX || (spec->envc != 0 && spec->envp == NULL)) {
        return false;
    }
    for (uint32_t i = 0; i < spec->envc; i++) {
        if (spec->envp[i] == NULL) {
            return false;
        }
        if (string_length(spec->envp[i]) >= PROCESS_STRING_MAX) {
            return false;
        }
    }
    return true;
}

struct process *process_create(const struct process_spec *spec,
                               enum process_error *error,
                               enum elf_status *elf) {
    enum process_error failure = PROCESS_OK;
    enum elf_status elf_status = ELF_OK;
    struct process *process = NULL;

    if (!spec_valid(spec)) {
        failure = PROCESS_ERR_ARGUMENT;
        goto done;
    }

    process = free_slot();
    if (process == NULL) {
        failure = PROCESS_ERR_NO_SLOT;
        goto done;
    }

    uint64_t space = 0;
    uint64_t entry = 0;
    uint64_t rsp = 0;
    if (!build_image(spec->path, spec, &space, &entry, &rsp, &failure,
                     &elf_status)) {
        process = NULL;
        goto done;
    }

    process->pid = next_pid++;
    process->parent = PROCESS_NO_PARENT;
    process->children = 0;
    process->started = false;
    process->space = space;
    process->entry = entry;
    process->initial_rsp = rsp;
    process->start_tick = 0;
    process->exit_status = 0;
    process->fault_vector = 0;
    process->thread = NULL;
    process->forked = false;
    process->state = PROCESS_CREATED;
    vma_space_init(&process->vmas);
    process->mmap_hint = VMA_BASE;
    process->pgid = process->pid;
    process->sid = process->pid;
    process->priority = THREAD_PRIORITY_DEFAULT;
    /*
     * A fresh program starts with the default dispositions, an empty mask and
     * nothing pending. It inherits none of that from the kernel -- only fork()
     * and exec() have an ancestor to inherit from.
     */
    process->sig_pending = 0;
    process->sig_blocked = 0;
    process->sig_restorer = 0;
    process->stop_signal = 0;
    process->stop_pending = false;
    process->continue_pending = false;
    process->sig_channel = (uint64_t)(uintptr_t)&process->sig_channel;
    process->signals_delivered = 0;
    for (uint32_t i = 0; i < ECHOS_NSIG; i++) {
        process->sig_handler[i] = ECHOS_SIG_DFL;
        process->sig_handler_mask[i] = 0;
    }
    copy_string(process->name, spec->name, PROCESS_NAME_MAX);
    copy_string(process->exec_path, spec->path, SYS_PATH_MAX);
    process->gnu = gnu_path(spec->path);
    if (process->gnu) process->vmas.limit = VMA_MAX;
    process->group_exiting = false;
    process->worker_refs = 0;
    process->brk = 0;
    fd_table_init(&process->fds);
    process_created++;

done:
    if (error != NULL) {
        *error = failure;
    }
    if (elf != NULL) {
        *elf = elf_status;
    }
    return (failure == PROCESS_OK) ? process : NULL;
}

/*
 * Runs on the new thread's kernel stack, which is what RSP0 points at.
 *
 * A process created from an ELF image starts at the entry point the loader
 * produced. A fork() child instead resumes the exact user instruction the
 * parent was executing when it called fork -- the saved frame in
 * `fork_regs` -- with rax set to 0, which is how fork tells the two apart.
 */
static void process_user_entry(void *argument) {
    struct process *process = argument;
    process_mark_running(process);

    if (process->forked) {
        enter_user_mode_regs(&process->fork_regs);
    } else {
        enter_user_mode(process->entry, process->initial_rsp);
    }
    for (;;) {
        /* Neither entry point returns. */
    }
}

/* Release a slot for reuse. The process must already own nothing. */
static void release_slot(struct process *process) {
    process_set_state(process, PROCESS_REAPED);
    process->pid = 0;
    process->parent = PROCESS_NO_PARENT;
    process->children = 0;
    process->started = false;
    process->forked = false;
    process->thread = NULL;
    /*
     * Signal state must not leak into the next user of this slot: a handler
     * address from the dead image would be a wild jump in the new one.
     */
    process->sig_pending = 0;
    process->sig_blocked = 0;
    process->sig_restorer = 0;
    process->stop_signal = 0;
    process->stop_pending = false;
    process->continue_pending = false;
    process->signals_delivered = 0;
    for (uint32_t i = 0; i < ECHOS_NSIG; i++) {
        process->sig_handler[i] = ECHOS_SIG_DFL;
        process->sig_handler_mask[i] = 0;
    }
}

/*
 * A process is going away. Its children must not keep pointing at a slot that
 * is about to be reused, so they are adopted by the kernel (the documented
 * orphan policy): the next child that exits is released immediately instead of
 * waiting for a parent that no longer exists. A child that is already a zombie
 * has nothing left to wait for, so it is released now.
 */
static void reparent_children(struct process *process) {
    for (uint32_t i = 0; i < PROCESS_MAX; i++) {
        if ((process->children & (1u << i)) == 0) {
            continue;
        }
        struct process *child = &processes[i];
        process->children &= ~(1u << i);
        child->parent = PROCESS_NO_PARENT;
        if (child->state == PROCESS_ZOMBIE) {
            release_slot(child);
        } else if (child->state == PROCESS_STOPPED) {
            /*
             * Nobody is left to send SIGCONT, so an orphaned stopped child
             * would be stuck forever. Continuing it lets it run to completion
             * and be released on exit (the documented orphan policy).
             */
            process_continue(child);
        }
    }
}

/*
 * The thread's reap hook: called by the scheduler once the CPU is no longer
 * running on this thread's stack, and after the thread structure is gone. That
 * makes it the safe point at which the address space can be freed -- CR3 may
 * still hold it, but vmm_space_destroy() loads the kernel space before it
 * releases a single frame, and the kernel half is shared by every space.
 *
 * The slot itself survives as a zombie when there is a parent to collect it.
 * A kernel process (or an orphan) has nobody to collect it, so its slot is
 * released here, which is what the boot demos' leak counters expect.
 */
static void process_release(void *owner) {
    struct process *process = owner;
    if (process == NULL) {
        return;
    }
    process->thread = NULL;
    if (process->worker_refs) return;
    /*
     * Shared memory goes first: it unmaps the mappings it owns (dropping the
     * mapping's frame references) and frees the objects that are no longer
     * attached. Destroying the address space afterwards releases whatever is
     * left, so no frame is released twice.
     */
    syscall_stream_release(process);
    gfxipc_process_exit(process);
    /*
     * The graphics server is told the process is gone here as well as in
     * process_exit(): a process killed by a fatal signal or a CPU exception
     * never runs its own exit path, and its windows must still disappear.
     * A second notification for a process that did call exit() is harmless:
     * by then the server has no windows left for that pid.
     */
    gfxipc_notify_exit(process_pid(process));
    if (process->space != 0) {
        vmm_space_destroy(process->space);
        process->space = 0;
    }
    fd_table_reset(&process->fds);

    if (process->parent != PROCESS_NO_PARENT) {
        process_set_state(process, PROCESS_ZOMBIE);
        process_wake_parent(process);
    } else {
        release_slot(process);
    }
}

/* The scheduler owns each kernel stack. The shared process owns the
 * address space and descriptors until the very last stack is reaped. */
static void worker_release(void *owner) {
    struct process *p = owner;
    if (--p->worker_refs == 0 && !p->thread) process_release(p);
}

static void worker_entry(void *arg) {
    struct process *p = process_current();
    if (!p->group_exiting) enter_user_mode_regs(arg);
}

bool process_group_exiting(const struct process *p) {
    return p->group_exiting;
}

uint64_t process_stack_size(const struct process *p) {
    return p->gnu ? GNU_STACK_SIZE : USER_STACK_SIZE;
}

bool process_has_workers(struct process *p) {
    return p->worker_refs != 0;
}

uint32_t process_tid(struct process *p) {
    struct thread *self = thread_current();
    return self == p->thread ? p->pid : self->id + 0x10000;
}

/* Called with IF clear. Validate the parent TID slot before allocating the
 * thread, and publish the TID before making the child runnable. */
int64_t process_clone_worker(struct process *p, const struct user_regs *regs,
                             uint64_t tls, uint32_t *parent_tid, uint64_t clear_tid) {
    if (p->group_exiting || !p->gnu) return -ECHOS_ENOSYS;
    unsigned index = 0;
    while (index < PROCESS_WORKERS && p->workers[index]) index++;
    if (index == PROCESS_WORKERS) return -ECHOS_EAGAIN;
    struct thread *worker = thread_create_pending("pthread", worker_entry,
                                                   &p->worker_regs[index]);
    if (!worker) return -ECHOS_ENOMEM;
    p->worker_regs[index] = *regs;
    worker->space = p->space;
    worker->owner = p;
    worker->on_reap = worker_release;
    worker->fs_base = tls;
    worker->clear_tid = clear_tid;
    scheduler_set_priority(worker, p->priority);
    p->workers[index] = worker;
    p->worker_refs++;
    uint32_t tid = worker->id + 0x10000;
    *parent_tid = tid;
    thread_start(worker);
    return tid;
}

/* Private futex wait channels are kernel addresses, never raw user
 * pointers. Equal virtual addresses in two processes cannot interact. */
unsigned process_futex_wake(struct process *p, uint64_t addr, unsigned count) {
    unsigned woken = 0;
    for (unsigned i = 0; i <= PROCESS_WORKERS && woken < count; i++) {
        struct thread *t = i == PROCESS_WORKERS ? p->thread : p->workers[i];
        if (t && t->futex_addr == addr)
            woken += scheduler_wake_one((uint64_t)(uintptr_t)&t->futex_addr);
    }
    return woken;
}

void process_thread_leaving(struct process *p, struct thread *self) {
    if (self == p->thread) return;
    for (unsigned i = 0; i < PROCESS_WORKERS; i++) {
        if (p->workers[i] != self) continue;
        p->workers[i] = NULL;
        uint32_t zero = 0;
        if (self->clear_tid && !p->group_exiting &&
            echos_copy_to_user(p->space, self->clear_tid, &zero, sizeof(zero)))
            process_futex_wake(p, self->clear_tid, 1);
        break;
    }
}

static void stop_group(struct process *p) {
    if (!p->worker_refs) return;
    p->group_exiting = true;
    if (p->thread) scheduler_interrupt_thread(p->thread);
    for (unsigned i = 0; i < PROCESS_WORKERS; i++)
        if (p->workers[i]) scheduler_interrupt_thread(p->workers[i]);
}

bool process_start(struct process *process) {
    if (process == NULL || process->pid == 0 ||
        process->state != PROCESS_CREATED) {
        return false;
    }

    /*
     * Built but not enqueued: the space and the reap hook have to be in place
     * before the scheduler can see the thread, or a tick could run a thread
     * with no address space or reap it with no cleanup path.
     */
    struct thread *thread =
        thread_create_pending(process->name, process_user_entry, process);
    if (thread == NULL) {
        vmm_space_destroy(process->space);
        process->space = 0;
        fd_table_reset(&process->fds);
        release_slot(process);
        return false;
    }
    thread->space = process->space;
    thread->on_reap = process_release;
    thread->owner = process;
    scheduler_set_priority(thread, process->priority);

    process->thread = thread;
    process->started = true;
    process->start_tick = timer_ticks();
    process_set_state(process, PROCESS_READY);
    thread_start(thread);
    return true;
}

/* ------------------------------------------------------------------------- */
/* fork, exec, wait                                                          */
/* ------------------------------------------------------------------------- */

static const char *path_basename(const char *path) {
    const char *base = path;
    for (const char *cursor = path; *cursor != '\0'; cursor++) {
        if (*cursor == '/') {
            base = cursor + 1;
        }
    }
    return base;
}

int64_t process_fork(struct process *parent, const struct user_regs *regs) {
    if (parent == NULL || regs == NULL || parent->space == 0) {
        return -ECHOS_EINVAL;
    }

    /*
     * The whole creation is one interrupt-disabled critical section: the child
     * must not become runnable, or the free slot visible to another fork,
     * before every field -- address space, descriptors, register state -- is
     * complete. Each failure leaves nothing behind.
     */
    uint64_t flags = irq_save_disable();

    struct process *child = free_slot();
    if (child == NULL) {
        irq_restore(flags);
        return -ECHOS_EAGAIN;
    }

    uint64_t space = vmm_create_space();
    if (space == 0) {
        irq_restore(flags);
        return -ECHOS_ENOMEM;
    }
    /*
     * Copy-on-write: writable pages are shared and made read-only in both
     * spaces, so fork no longer copies an image nobody writes. A partial copy
     * is exactly what destroying the fresh space cleans up (it drops the
     * child's references and leaves the parent's pages correct, if perhaps
     * still read-only).
     */
    if (!vmm_space_clone_cow(space, parent->space)) {
        vmm_space_destroy(space);
        irq_restore(flags);
        return -ECHOS_ENOMEM;
    }

    /*
     * The child keeps the parent's name but in its own buffer: a thread name
     * points into its process slot, so sharing the parent's buffer would make
     * the child log itself under whatever process reuses that slot later.
     */
    copy_string(child->name, parent->name, PROCESS_NAME_MAX);
    struct thread *thread =
        thread_create_pending(child->name, process_user_entry, child);
    if (thread == NULL) {
        vmm_space_destroy(space);
        irq_restore(flags);
        return -ECHOS_ENOMEM;
    }

    uint32_t index = slot_index(child);

    /*
     * Reset the slot before it is published. A fresh slot has never had a pid
     * and its state defaults to CREATED; a reused slot is REAPED. Clearing the
     * state while pid is still 0 is the one transition that is not subject to
     * the legality table -- there is no published process to keep consistent
     * yet -- so it must happen before the new pid is assigned.
     */
    process_set_state(child, PROCESS_CREATED);
    child->pid = next_pid++;
    child->parent = slot_index(parent);
    child->children = 0;
    child->started = true;
    child->space = space;
    child->entry = regs->rip;
    child->initial_rsp = regs->rsp;
    child->start_tick = timer_ticks();
    child->exit_status = 0;
    child->fault_vector = 0;
    child->thread = thread;
    child->forked = true;
    child->fork_regs = *regs;
    child->fork_regs.rax = 0; /* the child's fork() returns 0 */
    /*
     * The area list is copied with the pages: the child owns the same
     * anonymous regions, and a page the parent had not touched yet stays
     * untouchable in the child until the child itself faults on it (the
     * COW clone only shares pages that are actually mapped).
     */
    child->vmas.limit = parent->vmas.limit;
    child->vmas.count = parent->vmas.count;
    for (uint32_t i = 0; i < child->vmas.count; i++)
        child->vmas.entries[i] = parent->vmas.entries[i];
    child->mmap_hint = parent->mmap_hint;
    child->gnu = parent->gnu;
    child->group_exiting = false;
    child->worker_refs = 0;
    child->brk = parent->brk;
    copy_string(child->exec_path, parent->exec_path, SYS_PATH_MAX);
    thread->fs_base = parent->thread->fs_base;
    /* A fork child starts in the parent's group and session, as POSIX does;
     * it may move itself afterwards. It inherits the scheduling class too, so
     * a low-priority background process does not become a normal one by
     * forking. */
    child->pgid = parent->pgid;
    child->sid = parent->sid;
    child->priority = parent->priority;

    /*
     * Signal inheritance, as POSIX specifies: dispositions survive fork (the
     * handler address is valid in the copy of the image), the mask survives,
     * and the pending set does not -- a signal generated for the parent is not
     * a signal generated for the child.
     */
    child->sig_pending = 0;
    child->sig_blocked = parent->sig_blocked;
    child->sig_restorer = parent->sig_restorer;
    child->stop_signal = 0;
    child->stop_pending = false;
    child->continue_pending = false;
    child->sig_channel = (uint64_t)(uintptr_t)&child->sig_channel;
    child->signals_delivered = 0;
    for (uint32_t i = 0; i < ECHOS_NSIG; i++) {
        child->sig_handler[i] = parent->sig_handler[i];
        child->sig_handler_mask[i] = parent->sig_handler_mask[i];
    }

    /*
     * Descriptor inheritance: the child gets its own table, one independent
     * offset per file, and its own reference to each pipe end. Nothing is
     * shared that one side closing could break for the other.
     */
    fd_table_clone(&parent->fds, &child->fds);

    thread->space = space;
    thread->on_reap = process_release;
    thread->owner = child;
    scheduler_set_priority(thread, child->priority);

    parent->children |= 1u << index;
    process_created++;
    process_set_state(child, PROCESS_READY);

    irq_restore(flags);
    thread_start(thread);
    return (int64_t)child->pid;
}

bool process_exec(struct process *process, const char *path,
                  const char *const *argv, uint32_t argc,
                  enum process_error *error, enum elf_status *elf) {
    enum process_error failure = PROCESS_ERR_ARGUMENT;
    enum elf_status status = ELF_OK;

    if (process == NULL || path == NULL || process->state != PROCESS_RUNNING) {
        goto fail;
    }

    struct process_spec spec = {
        .path = path,
        .name = process->name,
        .argv = argv,
        .argc = argc,
    };
    if (!spec_valid(&spec)) {
        goto fail;
    }

    uint64_t space = 0;
    uint64_t entry = 0;
    uint64_t rsp = 0;
    if (!build_image(path, &spec, &space, &entry, &rsp, &failure, &status)) {
        goto fail;
    }

    /*
     * Commit. Everything above this line could fail without touching the
     * running image; from here on there is no failure path, because a process
     * whose new image is built has already committed to becoming it.
     */
    syscall_stream_release(process);
    uint64_t old_space = process->space;
    struct thread *self = thread_current();
    if (self == NULL || self->owner != process) {
        panic("exec: the calling thread does not own the process");
    }

    process->space = space;
    process->entry = entry;
    process->initial_rsp = rsp;
    process->forked = false;
    self->space = space;
    self->fs_base = 0;
    gdt_set_fs_base(0);
    process->brk = 0;
    process->gnu = gnu_path(path);
    copy_string(process->exec_path, path, SYS_PATH_MAX);
    for (int i = 0; i < ECHOS_FD_MAX; i++) {
        struct file_descriptor *fd = fd_lookup(&process->fds, i);
        if (fd && (fd->flags & FD_CLOEXEC))
            fd_close(&process->fds, i);
    }
    /* The new image starts with no anonymous areas and its own mmap window. */
    vma_space_clear(&process->vmas);
    if (process->gnu) process->vmas.limit = VMA_MAX;
    process->mmap_hint = VMA_BASE;
    copy_string(process->name, path_basename(path), PROCESS_NAME_MAX);

    vmm_switch_space(space);
    if (old_space != 0) {
        vmm_space_destroy(old_space);
    }

    enter_user_mode(entry, rsp);
    return true; /* unreachable */

fail:
    if (error != NULL) {
        *error = failure;
    }
    if (elf != NULL) {
        *elf = status;
    }
    return false;
}

/*
 * The wait options this kernel understands. Anything else is refused rather
 * than ignored: a caller asking for an option that is not implemented would
 * otherwise wait in a way it did not ask for.
 */
#define WAIT_OPTIONS_SUPPORTED \
    ((uint32_t)(ECHOS_WNOHANG | ECHOS_WUNTRACED | ECHOS_WCONTINUED))

/* Does `child` match the pid/pgid selector of this wait? */
static bool wait_matches(const struct process *parent, uint32_t slot,
                         const struct process *child, int64_t want_pid,
                         uint32_t group) {
    if ((parent->children & (1u << slot)) == 0) {
        return false;
    }
    if (want_pid > 0) {
        return child->pid == (uint32_t)want_pid;
    }
    if (group != 0) {
        return child->pgid == group;
    }
    return true; /* want_pid == -1: any child */
}

int64_t process_wait(struct process *parent, int64_t want_pid,
                     uint32_t options, uint64_t *status) {
    if (parent == NULL || parent->pid == 0) {
        return -ECHOS_ECHILD;
    }
    if ((options & ~WAIT_OPTIONS_SUPPORTED) != 0) {
        return -ECHOS_EINVAL;
    }
    if (want_pid == 0) {
        return -ECHOS_EINVAL; /* "my group" is not a waitpid selector here */
    }
    uint32_t group = (want_pid < -1) ? (uint32_t)(-want_pid) : 0;

    for (;;) {
        uint64_t flags = irq_save_disable();
        bool matched = false;

        for (uint32_t i = 0; i < PROCESS_MAX; i++) {
            struct process *child = &processes[i];
            if (!wait_matches(parent, i, child, want_pid, group)) {
                continue;
            }
            matched = true;

            if (child->state == PROCESS_ZOMBIE) {
                uint32_t pid = child->pid;
                if (status != NULL) {
                    *status = child->exit_status;
                }
                parent->children &= ~(1u << i);
                release_slot(child);
                irq_restore(flags);
                return (int64_t)pid;
            }

            /*
             * A stop or a continue is a state change, not an end: the child
             * keeps its slot, its address space and its status, and the same
             * transition is reported exactly once (the pending flag is cleared
             * under the same lock that reports it).
             */
            if ((options & ECHOS_WUNTRACED) != 0 &&
                child->state == PROCESS_STOPPED && child->stop_pending) {
                uint32_t pid = child->pid;
                child->stop_pending = false;
                if (status != NULL) {
                    *status = ECHOS_WSTATUS_STOPPED |
                              (uint64_t)(child->stop_signal & 0xFF);
                }
                irq_restore(flags);
                return (int64_t)pid;
            }
            if ((options & ECHOS_WCONTINUED) != 0 && child->continue_pending) {
                uint32_t pid = child->pid;
                child->continue_pending = false;
                if (status != NULL) {
                    *status = ECHOS_WSTATUS_CONTINUED | (uint64_t)SIGCONT;
                }
                irq_restore(flags);
                return (int64_t)pid;
            }
        }

        /*
         * Nothing to report. Before blocking, prove the request can ever be
         * satisfied: a pid that is not our child, or a selector that matches
         * no child at all, is a caller error, not a wait.
         */
        if (!matched) {
            irq_restore(flags);
            return -ECHOS_ECHILD;
        }
        if ((options & ECHOS_WNOHANG) != 0) {
            irq_restore(flags);
            return 0;
        }
        /*
         * A delivered signal interrupts the wait. The signal itself is taken
         * at the syscall boundary; returning -EINTR here is what makes that
         * boundary reachable. Nothing was consumed, so the caller may simply
         * wait again.
         */
        if (signal_interrupts_syscall(parent)) {
            irq_restore(flags);
            return -ECHOS_EINTR;
        }

        process_mark_blocked(parent);
        /* The exit path wakes this exact address; interrupts are off, so no
         * wakeup can be lost between the check above and the block. */
        scheduler_block((uint64_t)(uintptr_t)parent);
        /* The scheduler already marked us RUNNING when it resumed this thread
         * (it also moved BLOCKED -> READY when we were woken), so only a
         * thread that woke while idling inside scheduler_block() can still be
         * BLOCKED here. mark_running() is the guarded version. */
        process_mark_running(parent);
        irq_restore(flags);
    }
}

void process_wake_parent(struct process *process) {
    if (process == NULL || process->parent == PROCESS_NO_PARENT) {
        return;
    }
    if (process->parent >= PROCESS_MAX) {
        panic("process: a child holds an invalid parent slot");
    }
    struct process *parent = &processes[process->parent];
    scheduler_wake_all((uint64_t)(uintptr_t)parent);
}

/* ------------------------------------------------------------------------- */
/* State                                                                     */
/* ------------------------------------------------------------------------- */

struct process *process_current(void) {
    struct thread *thread = thread_current();
    if (thread == NULL || thread->owner == NULL || thread->space == 0) {
        return NULL;
    }
    return thread->owner;
}

void process_exit(struct process *process, uint64_t status) {
    if (process == NULL) {
        return;
    }
    stop_group(process);
    process->exit_status = status;
    /* A process that exits is not stopped any more, and a stale stop report
     * must not be handed to the parent alongside the exit status. */
    process->stop_signal = 0;
    process->stop_pending = false;
    process->sig_pending = 0;
    /*
     * Children are adopted now, not at reap time: between the exit and the
     * reap the slot still exists, but its children must never wait for a
     * parent that is already on its way out.
     */
    reparent_children(process);
    /*
     * The graphics server must know which windows to forget now, not when the
     * zombie is reaped: a dead client's surface has to disappear from the
     * screen as soon as the process is gone. A kernel process (from 0) is
     * never a client.
     */
    gfxipc_notify_exit(process_pid(process));
}

void process_note_fault(struct process *process, uint64_t vector) {
    if (process == NULL) {
        return;
    }
    stop_group(process);
    process->exit_status = PROCESS_STATUS_FAULTED;
    process->fault_vector = vector;
    process->stop_signal = 0;
    process->stop_pending = false;
    process->sig_pending = 0;
    process_killed++;
    reparent_children(process);
}

void process_mark_running(struct process *process) {
    if (process != NULL && process->state != PROCESS_RUNNING) {
        process_set_state(process, PROCESS_RUNNING);
    }
}

void process_mark_blocked(struct process *process) {
    if (process != NULL && process->state == PROCESS_RUNNING) {
        process_set_state(process, PROCESS_BLOCKED);
    }
}

void process_mark_ready(struct process *process) {
    if (process != NULL && process->state == PROCESS_BLOCKED) {
        process_set_state(process, PROCESS_READY);
    }
}

const char *process_state_name(enum process_state state) {
    switch (state) {
        case PROCESS_CREATED: return "created";
        case PROCESS_READY: return "ready";
        case PROCESS_RUNNING: return "running";
        case PROCESS_BLOCKED: return "blocked";
        case PROCESS_ZOMBIE: return "zombie";
        case PROCESS_REAPED: return "reaped";
        case PROCESS_STOPPED: return "stopped";
    }
    return "?";
}

uint32_t process_pid(const struct process *process) {
    return (process != NULL) ? process->pid : 0;
}

uint32_t process_ppid(const struct process *process) {
    if (process == NULL || process->parent == PROCESS_NO_PARENT ||
        process->parent >= PROCESS_MAX) {
        return 0;
    }
    return processes[process->parent].pid;
}

enum process_state process_state(const struct process *process) {
    return (process != NULL) ? process->state : PROCESS_REAPED;
}

uint64_t process_space(const struct process *process) {
    return (process != NULL) ? process->space : 0;
}

const char *process_name(const struct process *process) {
    return (process != NULL) ? process->name : "?";
}

uint64_t process_entry_point(const struct process *process) {
    return (process != NULL) ? process->entry : 0;
}

uint64_t process_stack_pointer(const struct process *process) {
    return (process != NULL) ? process->initial_rsp : 0;
}

bool process_live(const struct process *process) {
    return process != NULL && process->pid != 0 &&
           process->state != PROCESS_REAPED;
}

bool process_finished(const struct process *process) {
    return process != NULL &&
           (process->state == PROCESS_ZOMBIE ||
            process->state == PROCESS_REAPED);
}

uint64_t process_exit_status(const struct process *process) {
    return (process != NULL) ? process->exit_status : 0;
}

/* The per-process syscall bounce buffer; never NULL for a live process. */
uint8_t *process_io_buffer(struct process *process) {
    return (process != NULL) ? process->io_buffer : NULL;
}

struct fd_table *process_fd_table(struct process *process) {
    return (process != NULL) ? &process->fds : NULL;
}

uint64_t process_elapsed_ticks(const struct process *process) {
    if (process == NULL || !process->started) {
        return 0;
    }
    return timer_ticks() - process->start_tick;
}

uint64_t process_count(void) {
    return process_created;
}

uint64_t process_kill_count(void) {
    return process_killed;
}

uint64_t process_live_count(void) {
    uint64_t live = 0;
    for (uint64_t i = 0; i < PROCESS_MAX; i++) {
        if (processes[i].pid != 0 &&
            processes[i].state != PROCESS_REAPED) {
            live++;
        }
    }
    return live;
}

uint64_t process_state_count(enum process_state state) {
    uint64_t count = 0;
    for (uint64_t i = 0; i < PROCESS_MAX; i++) {
        if (processes[i].pid != 0 && processes[i].state == state) {
            count++;
        }
    }
    return count;
}

uint32_t process_child_count(const struct process *parent) {
    if (parent == NULL) {
        return 0;
    }
    uint32_t count = 0;
    for (uint32_t i = 0; i < PROCESS_MAX; i++) {
        if ((parent->children & (1u << i)) != 0) {
            count++;
        }
    }
    return count;
}

/* ------------------------------------------------------------------------- */
/* Anonymous memory, demand paging and copy-on-write faults (Milestone 11)   */
/* ------------------------------------------------------------------------- */

struct vma_space *process_vma_space(struct process *process) {
    return (process != NULL) ? &process->vmas : NULL;
}

uint64_t process_mmap_hint(const struct process *process) {
    return (process != NULL) ? process->mmap_hint : 0;
}

void process_set_mmap_hint(struct process *process, uint64_t hint) {
    if (process != NULL) {
        process->mmap_hint = hint;
    }
}

/*
 * Resolve a page fault that is a normal part of running a program, rather than
 * a reason to kill it. Called by the exception handler before it prints or
 * counts anything, with interrupts still disabled on the faulting thread.
 *
 *   - A write to a present, copy-on-write page: give this address space its
 *     own frame (the fork path shared the old one). This is the store that
 *     makes copy-on-write invisible to the program that performs it.
 *
 *   - A read or write of an address inside a lazy anonymous area that has never
 *     been touched: allocate a zeroed frame with the area's permissions. This
 *     is demand paging, and it is why mmap costs no frames until used.
 *
 * Everything else -- a write to genuinely read-only memory, an access outside
 * every area, an instruction fetch from a non-executable page, a kernel-mode
 * fault -- is not resolvable and returns false, so the caller kills the
 * process (or panics, for a kernel fault). An allocation failure also returns
 * false: the process dies rather than continuing with a page it does not own.
 */
bool process_handle_fault(struct process *process, uint64_t error,
                          uint64_t address) {
    if (process == NULL || process->space == 0) {
        return false;
    }
    if ((error & 0x4) == 0) {
        return false; /* not a user-mode access */
    }

    bool present = (error & 0x1) != 0;
    bool write = (error & 0x2) != 0;

    if (present) {
        if (!write) {
            return false; /* protection fault the program must not make */
        }
        if (!vmm_space_is_cow(process->space, address)) {
            return false;
        }
        if (!vmm_space_resolve_cow(process->space, address)) {
            return false; /* out of frames: the process cannot continue */
        }
        cow_faults++;
        return true;
    }

    struct vma_entry *area = vma_space_find(&process->vmas, address);
    if (area == NULL || !(area->flags & VMA_LAZY) ||
        (area->flags & VMA_RESERVED) || (write && !(area->prot & VMM_WRITABLE)) ||
        ((error & 16) && (area->prot & VMM_NO_EXECUTE))) {
        return false;
    }
    if (!vmm_space_map_new_page(process->space, address, area->prot)) {
        return false;
    }
    demand_pages++;
    return true;
}

int64_t process_map_anon(struct process *process, uint64_t hint,
                         uint64_t length, uint64_t prot,
                         uint64_t *address_out) {
    if (process == NULL || process->space == 0 || length == 0 ||
        address_out == NULL) {
        return -ECHOS_EINVAL;
    }
    const uint64_t page = VMM_PAGE_SIZE;
    if (length > VMA_LIMIT - VMA_BASE) {
        return -ECHOS_EINVAL; /* larger than the whole user mapping window */
    }
    uint64_t rounded = (length + page - 1) & ~(page - 1);
    if (rounded < length) {
        return -ECHOS_EINVAL; /* length wrapped */
    }
    if (hint != 0 && (hint & (page - 1)) != 0) {
        return -ECHOS_EINVAL;
    }

    uint64_t candidate = (hint != 0) ? hint
                                     : process->mmap_hint;
    uint64_t start = vma_space_find_gap(&process->vmas, candidate, rounded);
    if (start == 0 || (hint != 0 && start != hint)) {
        /* The address window is exhausted, or the caller asked for an address
         * that is already occupied and must not be silently moved. */
        return -ECHOS_ENOMEM;
    }
    if (!vma_space_add(&process->vmas, start, rounded, prot,
                       VMA_ANON | VMA_LAZY)) {
        return -ECHOS_ENOMEM; /* all VMA slots in use */
    }

    if (start + rounded > process->mmap_hint) {
        process->mmap_hint = start + rounded;
    }
    *address_out = start;
    return 0;
}

int64_t process_map_frames(struct process *process, uint64_t hint,
                           const uint64_t *frames, uint64_t page_count,
                           uint64_t prot, uint64_t *address_out) {
    if (process == NULL || process->space == 0 || frames == NULL ||
        page_count == 0 || address_out == NULL) {
        return -ECHOS_EINVAL;
    }
    const uint64_t page = VMM_PAGE_SIZE;
    if (page_count > (VMA_LIMIT - VMA_BASE) / page) {
        return -ECHOS_EINVAL;
    }
    uint64_t length = page_count * page;
    if (hint != 0 && (hint & (page - 1)) != 0) {
        return -ECHOS_EINVAL;
    }

    uint64_t candidate = (hint != 0) ? hint : process->mmap_hint;
    uint64_t start = vma_space_find_gap(&process->vmas, candidate, length);
    if (start == 0 || (hint != 0 && start != hint)) {
        return -ECHOS_ENOMEM;
    }

    /* The data is present from the first store: no lazy flag, because these
     * frames already exist and the page fault handler must never try to
     * create a page for them. */
    if (!vma_space_add(&process->vmas, start, length, prot, VMA_ANON)) {
        return -ECHOS_ENOMEM;
    }

    uint64_t flags = VMM_USER | (prot & (VMM_WRITABLE | VMM_SHARED)) |
                     VMM_NO_EXECUTE;
    uint64_t mapped = 0;
    for (uint64_t index = 0; index < page_count; index++) {
        if (!vmm_space_map_page(process->space, start + index * page,
                                frames[index], flags)) {
            for (uint64_t done = 0; done < mapped; done++) {
                vmm_space_unmap_page(process->space, start + done * page);
            }
            (void)vma_space_remove(&process->vmas, start, length);
            return -ECHOS_ENOMEM;
        }
        mapped++;
    }

    if (start + length > process->mmap_hint) {
        process->mmap_hint = start + length;
    }
    *address_out = start;
    return 0;
}

int64_t process_unmap(struct process *process, uint64_t address,
                      uint64_t length) {
    if (process == NULL || process->space == 0 || length == 0) {
        return -ECHOS_EINVAL;
    }
    const uint64_t page = VMM_PAGE_SIZE;
    if ((address & (page - 1)) != 0 || address + length < address) {
        return -ECHOS_EINVAL;
    }
    uint64_t end = (address + length + page - 1) & ~(page - 1);

    if (address < VMA_BASE || end <= address || end > VMA_LIMIT)
        return -ECHOS_EINVAL;
    /* Reserve metadata for any split before releasing a frame. Only walk
     * owned ranges, even if the caller passes a very large sparse hole. */
    struct vma_entry *first = vma_space_find(&process->vmas, address);
    if (first && first->start < address && first->end > end &&
        process->vmas.count == process->vmas.limit) return -ECHOS_ENOMEM;
    for (uint32_t i = 0; i < process->vmas.count; i++) {
        const struct vma_entry *area = &process->vmas.entries[i];
        uint64_t from = area->start > address ? area->start : address;
        uint64_t to = area->end < end ? area->end : end;
        for (uint64_t at = from; at < to; at += page)
            vmm_space_unmap_page(process->space, at);
    }
    if (!vma_space_remove(&process->vmas, address, end - address))
        return -ECHOS_ENOMEM;
    return 0;
}

int64_t process_protect(struct process *process, uint64_t address,
                        uint64_t length, uint64_t prot) {
    if (process == NULL || process->space == 0 || length == 0) {
        return -ECHOS_EINVAL;
    }
    const uint64_t page = VMM_PAGE_SIZE;
    if ((address & (page - 1)) != 0 || address + length < address) {
        return -ECHOS_EINVAL;
    }
    uint64_t end = (address + length + page - 1) & ~(page - 1);

    struct vma_entry *area = vma_space_find(&process->vmas, address);
    if (area == NULL || end <= address || end > VMA_LIMIT)
        return -ECHOS_EINVAL;

    /* Future lazy pages follow the area; already mapped pages follow now. */
    if (area->end < end || area->prot != prot || (area->flags & VMA_RESERVED)) {
        area = vma_space_protect(&process->vmas, address, length, prot);
        if (!area) return -ECHOS_ENOMEM;
    }
    for (uint64_t page_address = address; page_address < end;
         page_address += page) {
        if (vmm_space_translate(process->space, page_address) == 0) {
            continue; /* not touched yet: the area's permissions apply later */
        }
        if (!vmm_space_protect_page(process->space, page_address, area->prot)) {
            return -ECHOS_ENOMEM;
        }
    }
    return 0;
}

const char *process_exec_path(const struct process *process) {
    return process->exec_path;
}

/* Keep the break separate from the upward-growing mmap hint. Like Linux,
 * return the old break on failure. Only grow a contiguous private area. */
uint64_t process_brk(struct process *p, uint64_t requested) {
    const uint64_t base = VMA_LIMIT - 32 * 1024 * 1024;
    if (!p->brk) p->brk = base;
    if (requested < base || requested > VMA_LIMIT) return p->brk;
    uint64_t old = (p->brk + PAGE - 1) & ~(PAGE - 1);
    uint64_t end = (requested + PAGE - 1) & ~(PAGE - 1);
    if (end > old) {
        if (old == base) {
            if (!vma_space_add(&p->vmas, base, end - base,
                               VMM_WRITABLE | VMM_NO_EXECUTE, VMA_ANON | VMA_LAZY))
                return p->brk;
        } else {
            struct vma_entry *heap = vma_space_find(&p->vmas, base);
            if (!heap || !(heap->flags & VMA_LAZY) || heap->end != old ||
                vma_space_find_gap(&p->vmas, old, end - old) != old) return p->brk;
            heap->end = end;
        }
    } else if (end < old) {
        struct vma_entry *heap = vma_space_find(&p->vmas, base);
        if (!heap || !(heap->flags & VMA_LAZY) || heap->end != old ||
            process_unmap(p, end, old - end) != 0) return p->brk;
    }
    return p->brk = requested;
}

uint32_t process_pgid(const struct process *process) {
    return (process != NULL) ? process->pgid : 0;
}

uint32_t process_sid(const struct process *process) {
    return (process != NULL) ? process->sid : 0;
}

struct process *process_find(uint32_t pid) {
    return process_by_pid(pid);
}

struct process *process_next_live(uint32_t from, uint32_t *next_index) {
    for (uint32_t i = from; i < PROCESS_MAX; i++) {
        if (processes[i].pid != 0 && processes[i].state != PROCESS_REAPED) {
            if (next_index != NULL) {
                *next_index = i + 1;
            }
            return &processes[i];
        }
    }
    if (next_index != NULL) {
        *next_index = PROCESS_MAX;
    }
    return NULL;
}

struct thread *process_thread(const struct process *process) {
    return (process != NULL) ? process->thread : NULL;
}

/*
 * setsid(). The rule is the POSIX one, stated in terms of what this kernel
 * can actually check: a process that already leads a group (its pid equals its
 * pgid) may only start a new session if it is alone in that group, because
 * otherwise it would leave its members in a group whose leader is in another
 * session -- a state every group scan here would then have to special-case.
 */
int64_t process_setsid(struct process *process) {
    if (process == NULL || process->pid == 0) {
        return -ECHOS_EINVAL;
    }
    if (process->pgid == process->pid) {
        for (uint32_t i = 0; i < PROCESS_MAX; i++) {
            if (i == slot_index(process)) {
                continue;
            }
            struct process *other = &processes[i];
            if (other->pid != 0 && other->state != PROCESS_REAPED &&
                other->pgid == process->pgid) {
                return -ECHOS_EPERM;
            }
        }
    }
    process->sid = process->pid;
    process->pgid = process->pid;
    return (int64_t)process->sid;
}

int64_t process_getsid(struct process *caller, int64_t pid) {
    if (caller == NULL) {
        return -ECHOS_EINVAL;
    }
    struct process *target = caller;
    if (pid > 0 && (uint32_t)pid != caller->pid) {
        target = process_by_pid((uint32_t)pid);
        if (target == NULL) {
            return -ECHOS_ESRCH;
        }
        /* The same session rule signal sending uses; see signal.c. */
        if (target->sid != caller->sid) {
            return -ECHOS_EPERM;
        }
    } else if (pid < 0) {
        return -ECHOS_EINVAL;
    }
    return (int64_t)target->sid;
}

/* ------------------------------------------------------------------------- */
/* Signal-facing state (Milestone 18)                                       */
/* ------------------------------------------------------------------------- */

uint32_t process_pending(const struct process *process) {
    return (process != NULL) ? process->sig_pending : 0;
}

void process_set_pending(struct process *process, uint32_t set) {
    if (process != NULL) {
        process->sig_pending = set;
    }
}

void process_add_pending(struct process *process, int signum) {
    if (process == NULL || signum <= 0 || signum >= ECHOS_NSIG) {
        return;
    }
    process->sig_pending |= 1u << (signum - 1);
}

uint32_t process_signal_blocked(const struct process *process) {
    return (process != NULL) ? process->sig_blocked : 0;
}

void process_set_signal_blocked(struct process *process, uint32_t set) {
    if (process == NULL) {
        return;
    }
    /* SIGKILL and SIGSTOP can never be blocked, whatever a caller asks. */
    process->sig_blocked = set & ~(uint32_t)ECHOS_SIG_UNTRAPPABLE;
}

uint64_t process_signal_handler(const struct process *process, int signum) {
    if (process == NULL || signum <= 0 || signum >= ECHOS_NSIG) {
        return ECHOS_SIG_DFL;
    }
    return process->sig_handler[signum];
}

bool process_signal_handler_set(struct process *process, int signum,
                                uint64_t handler, uint64_t mask) {
    if (process == NULL || signum <= 0 || signum >= ECHOS_NSIG) {
        return false;
    }
    if ((ECHOS_SIG_UNTRAPPABLE & (1u << (signum - 1))) != 0) {
        return false; /* SIGKILL and SIGSTOP cannot be caught or ignored */
    }
    process->sig_handler[signum] = handler;
    process->sig_handler_mask[signum] = mask & ~(uint32_t)ECHOS_SIG_UNTRAPPABLE;
    return true;
}

uint64_t process_signal_handler_mask(const struct process *process,
                                     int signum) {
    if (process == NULL || signum <= 0 || signum >= ECHOS_NSIG) {
        return 0;
    }
    return process->sig_handler_mask[signum];
}

uint64_t process_signal_restorer(const struct process *process) {
    return (process != NULL) ? process->sig_restorer : 0;
}

void process_set_signal_restorer(struct process *process, uint64_t restorer) {
    if (process != NULL) {
        process->sig_restorer = restorer;
    }
}

bool process_stop_unreported(const struct process *process) {
    return process != NULL && process->stop_pending;
}

bool process_continue_unreported(const struct process *process) {
    return process != NULL && process->continue_pending;
}

uint64_t process_signals_delivered(void) {
    uint64_t total = 0;
    for (uint32_t i = 0; i < PROCESS_MAX; i++) {
        total += processes[i].signals_delivered;
    }
    return total;
}

/*
 * Park a stopped process's own thread. Runs at a return-to-user boundary, so
 * the user context is already saved in the interrupt frame on this stack: the
 * thread simply never returns to it until SIGCONT wakes it, which is why a
 * stopped process costs no frames and loses no state.
 *
 * The state change happens *before* the thread blocks, so a parent that looks
 * at the process while it is being stopped sees STOPPED (and the report flag)
 * rather than a process that is blocked for no visible reason.
 */
void process_stop(struct process *process, int signum) {
    if (process == NULL || process->pid == 0) {
        return;
    }
    if (process->state == PROCESS_STOPPED) {
        return;
    }
    process->stop_signal = (uint32_t)signum;
    process->stop_pending = true;
    if (process->state == PROCESS_RUNNING) {
        process_set_state(process, PROCESS_STOPPED);
    }
    process_wake_parent(process);

    /*
     * Block on this slot's own channel. Nothing else ever waits on it, so a
     * stray SIGCONT for a process that is not stopped cannot wake the wrong
     * thread. Interrupts are off for the check-and-block: a SIGCONT that
     * arrives between the state change above and the block below still wins,
     * because process_continue() marks the state RUNNING and the loop in
     * scheduler_block() sees it before sleeping.
     */
    uint64_t flags = irq_save_disable();
    if (process->state == PROCESS_STOPPED) {
        scheduler_block(process->sig_channel);
        process_mark_running(process);
    }
    irq_restore(flags);
}

void process_continue(struct process *process) {
    if (process == NULL || process->pid == 0) {
        return;
    }
    if (process->state != PROCESS_STOPPED) {
        return;
    }
    process->stop_signal = 0;
    process->stop_pending = false;
    process->continue_pending = true;
    process->sig_pending &= ~(1u << (SIGSTOP - 1));
    process_set_state(process, PROCESS_RUNNING);
    scheduler_wake_all(process->sig_channel);
    process_wake_parent(process);
}

void process_note_signal(struct process *process, int signum) {
    if (process == NULL) {
        return;
    }
    stop_group(process);
    process->exit_status = ECHOS_WSTATUS_SIGNALLED |
                           (uint64_t)((uint32_t)signum & 0xFF);
    process->stop_signal = 0;
    process_killed++;
    reparent_children(process);
}

static struct process *find_by_pid(uint32_t pid) {
    if (pid == 0) {
        return NULL;
    }
    for (uint32_t i = 0; i < PROCESS_MAX; i++) {
        struct process *process = &processes[i];
        if (process->pid == pid && process->state != PROCESS_REAPED) {
            return process;
        }
    }
    return NULL;
}

int64_t process_setpgid(struct process *caller, int64_t pid, int64_t pgid) {
    if (caller == NULL) {
        return -ECHOS_EINVAL;
    }

    struct process *target = NULL;
    if (pid == 0 || pid == (int64_t)caller->pid) {
        target = caller;
    } else if (pid > 0) {
        target = find_by_pid((uint32_t)pid);
        if (target == NULL) {
            return -ECHOS_ESRCH;
        }
        if (target->parent != slot_index(caller)) {
            /* A process may only move its own children, never a peer. */
            return -ECHOS_EPERM;
        }
    } else {
        return -ECHOS_EINVAL;
    }

    if (pgid < 0) {
        return -ECHOS_EINVAL;
    }
    uint32_t group = (pgid == 0) ? target->pid : (uint32_t)pgid;

    /* The group must already exist in the target's own session: a live
     * process carrying it, or the target itself as a one-member group (which
     * is what pgid 0 selects). A group from another session would make a
     * process signalable by a session it does not belong to. */
    bool exists = (group == target->pid);
    for (uint32_t i = 0; i < PROCESS_MAX && !exists; i++) {
        if (processes[i].pid != 0 &&
            processes[i].state != PROCESS_REAPED &&
            processes[i].pgid == group && processes[i].sid == target->sid) {
            exists = true;
        }
    }
    if (!exists) {
        return -ECHOS_EPERM;
    }

    target->pgid = group;
    return 0;
}

int process_priority(const struct process *process) {
    return (process != NULL) ? process->priority : THREAD_PRIORITY_DEFAULT;
}

void process_set_priority(struct process *process, int priority) {
    if (process == NULL) {
        return;
    }
    if (priority < THREAD_PRIORITY_MIN) {
        priority = THREAD_PRIORITY_MIN;
    }
    if (priority > THREAD_PRIORITY_MAX) {
        priority = THREAD_PRIORITY_MAX;
    }
    process->priority = priority;
    if (process->thread != NULL) {
        scheduler_set_priority(process->thread, priority);
    }
}

uint64_t process_cow_fault_count(void) {
    return cow_faults;
}

uint64_t process_demand_page_count(void) {
    return demand_pages;
}

bool process_info_get(uint32_t index, struct process_info *out) {
    if (out == NULL) {
        return false;
    }
    uint64_t flags = irq_save_disable();
    uint32_t seen = 0;
    for (uint32_t i = 0; i < PROCESS_MAX; i++) {
        struct process *process = &processes[i];
        if (process->pid == 0 || process->state == PROCESS_REAPED) {
            continue;
        }
        if (seen == index) {
            out->pid = process->pid;
            out->ppid = process_ppid(process);
            out->state = (uint32_t)process->state;
            out->pad = 0;
            out->exit_status = process->exit_status;
            out->ticks = process->started ? process->start_tick : 0;
            if (out->ticks != 0) {
                out->ticks = timer_ticks() - out->ticks;
            }
            /*
             * Zero the whole field before copying. copy_string() stops at the
             * terminator and leaves the rest of the array untouched, so a
             * shorter name used to hand the remaining bytes of this (stack)
             * structure to ring 3 verbatim -- an information leak, and enough
             * to make PROCESSTEST's "names are terminated" check fail.
             */
            for (uint32_t c = 0; c < PROCESS_NAME_MAX; c++) {
                out->name[c] = '\0';
            }
            copy_string(out->name, process->name, PROCESS_NAME_MAX);
            irq_restore(flags);
            return true;
        }
        seen++;
    }
    irq_restore(flags);
    return false;
}
