/*
 * EchOS — system call dispatcher.
 *
 * Everything here runs with interrupts disabled, on the calling thread's
 * kernel stack, with CR3 still holding that thread's address space. That last
 * point is what makes copy-in/copy-out a plain read and write: the user pages a
 * syscall names are mapped in the space the kernel is already running on, and
 * nothing can change the tables while the gate is open.
 *
 * Nothing from ring 3 is trusted. A pointer is validated page by page against
 * the caller's own page tables before a byte of it is touched, lengths are
 * bounded before they are used, file descriptors are only ever looked up in the
 * caller's own table, and error returns are -errno, never a fabricated success.
 *
 * The kernel's answer to a bad argument is a negative return, not a panic: a
 * program passing a wild pointer is a program's problem. A panic is reserved
 * for the cases that mean the kernel itself is inconsistent -- a syscall
 * arriving from ring 0, a thread without a space, or an address space that is
 * not the one in CR3.
 */

#include <echos/syscall.h>
#include <echos/gdt.h>
#include <echos/vma.h>
#include <echos/process.h>
#include <echos/gfxipc.h>
#include <echos/fd.h>
#include <echos/thread.h>
#include <echos/scheduler.h>
#include <echos/vmm.h>
#include <echos/vfs.h>
#include <echos/pit.h>
#include <echos/pmm.h>
#include <echos/heap.h>
#include <echos/clock.h>
#include <echos/console.h>
#include <echos/pci.h>
#include <echos/net.h>
#include <echos/nic.h>
#include <echos/pipe.h>
#include <echos/signal.h>
#include <echos/tty.h>
#include <echos/irq.h>
#include <echos/idt.h>
#include <echos/io.h>
#include <echos/kprintf.h>
#include <echos/panic.h>
#include <echos/abi.h>
#include <echos/types.h>

#define PAGE VMM_PAGE_SIZE
#define UINT64_LIMIT 0xFFFFFFFFFFFFFFFFULL

static uint64_t syscalls;
static uint64_t syscall_writes;
static uint64_t syscall_reads;
static uint64_t syscall_opens;
static uint64_t syscall_closes;
static uint64_t syscall_exits;
static uint64_t syscall_getpid;
static uint64_t syscall_getticks;
static uint64_t syscall_rejects;
static uint64_t syscall_forks;
static uint64_t syscall_execs;
static uint64_t syscall_waits;
static uint64_t syscall_pipes;
static uint64_t syscall_sleeps;

/*
 * SYS_READ copies through this bounce buffer so that the VFS never writes
 * straight into user memory. Safe as a single static buffer: `int 0x80` is an
 * interrupt gate, so there is exactly one syscall in flight on this CPU and no
 * preemption is possible while it runs.
 */


/*
 * A user pointer is only usable when the whole range is below the user limit
 * and mapped by the caller's own page tables. `address == 0` is rejected
 * explicitly: no process has page zero, so accepting it would only hide a bug.
 */
static bool user_prepare_write(uint64_t space, uint64_t address,
                               uint64_t length);
static bool user_prepare_read(uint64_t space, uint64_t address,
                              uint64_t length);
static bool copy_to_user(uint64_t space, uint64_t address, const void *data,
                         uint64_t length);
static bool copy_from_user(uint64_t space, uint64_t address, void *data,
                           uint64_t length);

static bool user_range(uint64_t space, uint64_t address, uint64_t length) {
    if (address == 0 || length == 0) {
        return false;
    }
    if (address > UINT64_LIMIT - length) {
        return false; /* the range wraps */
    }
    return vmm_space_user_range(space, address, length);
}

/*
 * Copy a NUL-terminated string out of user memory, one page at a time, with a
 * hard capacity. Returns the length (excluding the terminator) or -errno.
 * A string that runs past `capacity` is refused rather than truncated.
 */
static int64_t copy_user_string(uint64_t space, uint64_t address, char *target,
                                uint64_t capacity) {
    uint64_t done = 0;
    while (done < capacity) {
        uint64_t at = address + done;
        if (at < address) {
            return -ECHOS_EFAULT;
        }
        uint64_t page_left = PAGE - (at & (PAGE - 1));
        uint64_t chunk = capacity - done;
        if (chunk > page_left) {
            chunk = page_left;
        }
        /* The string may live in a lazy page; load it in on demand first. */
        if (!user_prepare_read(space, at, chunk)) {
            return -ECHOS_EFAULT;
        }
        const char *source = (const char *)(uintptr_t)at;
        for (uint64_t i = 0; i < chunk; i++) {
            target[done] = source[i];
            if (source[i] == '\0') {
                return (int64_t)done;
            }
            done++;
        }
    }
    return -ECHOS_EINVAL; /* no terminator within the limit */
}

/* ------------------------------------------------------------------------- */
/* Individual calls                                                          */
/* ------------------------------------------------------------------------- */

static int64_t sys_write(uint64_t space, struct process *process, uint64_t fd,
                         uint64_t buffer, uint64_t length) {
    if (fd >= ECHOS_FD_MAX) {
        return -ECHOS_EBADF;
    }
    struct file_descriptor *descriptor =
        fd_lookup(process_fd_table(process), (int64_t)fd);
    if (descriptor == NULL) {
        return -ECHOS_EBADF;
    }
    if (!fd_writable(descriptor)) {
        /* Files are read-only and stdin is not writable. */
        return -ECHOS_EBADF;
    }
    if (length == 0) {
        return 0;
    }
    if (length > SYS_WRITE_MAX) {
        return -ECHOS_EINVAL;
    }
    /*
     * Reading the source may need a lazy page materialised first; the load
     * runs in ring 0, where the page fault would not be the process's.
     */
    if (!user_prepare_read(space, buffer, length)) {
        return -ECHOS_EFAULT;
    }

    /*
     * Copied into the process's own bounce buffer first, so the fd layer never
     * touches user memory directly and a blocking pipe write cannot let
     * another process overwrite the bytes. A console write stops at a NUL; a
     * pipe write is binary and may block when the buffer is full.
     */
    uint8_t *copy = process_io_buffer(process);
    const uint8_t *source = (const uint8_t *)(uintptr_t)buffer;
    for (uint64_t i = 0; i < length; i++) {
        copy[i] = source[i];
    }
    return fd_write(descriptor, copy, length);
}

static int64_t sys_read(uint64_t space, struct process *process, uint64_t fd,
                        uint64_t buffer, uint64_t length) {
    if (fd >= ECHOS_FD_MAX) {
        return -ECHOS_EBADF;
    }
    struct file_descriptor *descriptor =
        fd_lookup(process_fd_table(process), (int64_t)fd);
    if (descriptor == NULL) {
        return -ECHOS_EBADF;
    }
    if (length == 0) {
        return 0; /* a zero-length read is a successful no-op */
    }
    if (length > SYS_READ_MAX) {
        return -ECHOS_EINVAL;
    }
    /*
     * The kernel will store the bytes into the user buffer itself, so a
     * copy-on-write or lazy page must be resolved while the fault is still
     * attributable to this process. This has to happen before fd_read()
     * consumes any input: failing afterwards would lose the bytes.
     */
    if (!user_prepare_write(space, buffer, length)) {
        return -ECHOS_EFAULT;
    }

    uint8_t *bounce = process_io_buffer(process);
    /* A Linux peer may close the descriptor or remap the destination
     * while this thread sleeps. Pin the pipe and revalidate on wake. */
    struct pipe *pin = descriptor->kind == FD_PIPE_READ && process_has_workers(process)
                           ? descriptor->pipe : NULL;
    if (pin) pipe_add_reader(pin);
    int64_t got = fd_read(descriptor, bounce, length);
    if (pin) pipe_drop_reader(pin);
    if (got <= 0) {
        return got; /* an error, or end of file */
    }
    if (pin && !user_prepare_write(space, buffer, got)) return -ECHOS_EFAULT;

    uint8_t *target = (uint8_t *)(uintptr_t)buffer;
    for (int64_t i = 0; i < got; i++) {
        target[i] = bounce[i];
    }
    return got;
}

/*
 * open() with the flag set from <echos/abi.h>. The combination is validated
 * before the filesystem is touched, so an unsupported request cannot create a
 * file it then refuses to hand back: O_TRUNC without write access and O_EXCL
 * without O_CREAT are both errors, not best-effort requests.
 *
 * O_APPEND is kept on the descriptor and applied at each write; O_TRUNC is
 * applied once, here, so the file exists and is empty even if the caller never
 * writes to it.
 */
static int64_t sys_open(uint64_t space, struct process *process, uint64_t path,
                        uint64_t flags) {
    if ((flags & ~(uint64_t)ECHOS_O_SUPPORTED) != 0) {
        return -ECHOS_EINVAL;
    }
    uint32_t access = (uint32_t)flags & O_ACCMODE;
    if (access != O_RDONLY && access != O_WRONLY && access != O_RDWR) {
        return -ECHOS_EINVAL;
    }
    if ((flags & O_TRUNC) != 0 && access == O_RDONLY) {
        return -ECHOS_EINVAL;
    }
    if ((flags & O_EXCL) != 0 && (flags & O_CREAT) == 0) {
        return -ECHOS_EINVAL;
    }

    char copy[SYS_PATH_MAX];
    int64_t length = copy_user_string(space, path, copy, sizeof(copy));
    if (length < 0) {
        return length;
    }
    if (length == 0 || copy[0] != '/') {
        return -ECHOS_EINVAL; /* only absolute paths are resolvable */
    }
    if (copy[length - 1] == '/') {
        return -ECHOS_EISDIR; /* a trailing slash names a directory */
    }

    struct vfs_node node;
    bool exists = vfs_lookup(copy, &node);
    if (exists && node.type == VFS_NODE_DIRECTORY) {
        return -ECHOS_EISDIR;
    }
    if (!exists) {
        if ((flags & O_CREAT) == 0) {
            return -ECHOS_ENOENT;
        }
        int status = vfs_create(copy, &node);
        if (status < 0) {
            return status;
        }
    } else if ((flags & O_CREAT) != 0 && (flags & O_EXCL) != 0) {
        return -ECHOS_EEXIST;
    }

    if ((flags & O_TRUNC) != 0 && access != O_RDONLY) {
        int status = vfs_truncate(&node, 0);
        if (status < 0) {
            if (!exists) {
                (void)vfs_unlink(copy); /* do not leave a half-made file */
            }
            return status;
        }
    }

    return fd_open(process_fd_table(process), &node, (uint32_t)flags);
}

/* Copy an absolute path argument, shared by the mutation calls below. */
static int64_t open_path_argument(uint64_t space, uint64_t pointer, char *copy,
                                  size_t size) {
    int64_t length = copy_user_string(space, pointer, copy, size);
    if (length < 0) {
        return length;
    }
    if (length == 0 || copy[0] != '/') {
        return -ECHOS_EINVAL;
    }
    return 0;
}

static int64_t sys_mkdir(uint64_t space, uint64_t path) {
    char copy[SYS_PATH_MAX];
    int64_t status = open_path_argument(space, path, copy, sizeof(copy));
    if (status < 0) {
        return status;
    }
    struct vfs_node node;
    return vfs_mkdir(copy, &node);
}

static int64_t sys_unlink(uint64_t space, uint64_t path) {
    char copy[SYS_PATH_MAX];
    int64_t status = open_path_argument(space, path, copy, sizeof(copy));
    if (status < 0) {
        return status;
    }
    return vfs_unlink(copy);
}

static int64_t sys_rmdir(uint64_t space, uint64_t path) {
    char copy[SYS_PATH_MAX];
    int64_t status = open_path_argument(space, path, copy, sizeof(copy));
    if (status < 0) {
        return status;
    }
    return vfs_rmdir(copy);
}

static int64_t sys_rename(uint64_t space, uint64_t from, uint64_t to) {
    char old_path[SYS_PATH_MAX];
    char new_path[SYS_PATH_MAX];
    int64_t status = open_path_argument(space, from, old_path, sizeof(old_path));
    if (status < 0) {
        return status;
    }
    status = open_path_argument(space, to, new_path, sizeof(new_path));
    if (status < 0) {
        return status;
    }
    return vfs_rename(old_path, new_path);
}

static int64_t sys_close(struct process *process, uint64_t fd) {
    if (fd >= ECHOS_FD_MAX) {
        return -ECHOS_EBADF;
    }
    return fd_close(process_fd_table(process), (int64_t)fd);
}

/*
 * A kernel copy into or out of a user buffer runs in ring 0 with CR0.WP set.
 * Two kinds of page a program legitimately owns are not directly usable there:
 *
 *   - copy-on-write pages are read-only in every space that shares them, so a
 *     kernel store would fault in ring 0 (this is exactly what a shell child
 *     doing read(2) into a static buffer after fork used to hit);
 *   - lazy anonymous pages are not mapped at all until first touch, so even a
 *     kernel load would fault.
 *
 * Both must be resolved on the process's behalf before the copy, exactly as a
 * user-mode access would resolve them through the fault handler. A page the
 * program itself made read-only with mprotect is different: the kernel must
 * not override that, so a write into it is refused with EFAULT.
 */
static bool user_prepare_write(uint64_t space, uint64_t address,
                               uint64_t length) {
    if (!address || !length || address >= USER_SPACE_LIMIT ||
        length > USER_SPACE_LIMIT - address) return false;
    struct process *process = process_current();
    uint64_t last = (address + length - 1) & ~(PAGE - 1);
    for (uint64_t page = address & ~(PAGE - 1);; page += PAGE) {
        if (vmm_space_is_cow(space, page)) {
            if (!vmm_space_resolve_cow(space, page)) {
                return false; /* out of frames: EFAULT is the safe answer */
            }
        } else if (vmm_space_translate(space, page) == 0) {
            /*
             * A valid lazy region is materialised; anything else is invalid.
             * Only the process that owns this space can be faulted in, and a
             * syscall always runs for it.
             */
            if (process == NULL || process_space(process) != space ||
                !process_handle_fault(process, 0x6, page)) {
                return false;
            }
        } else if (!vmm_space_is_writable(space, page)) {
            return false;
        }
        if (!vmm_space_user_range(space, page, PAGE)) return false;
        if (page == last) break;
    }
    return true;
}

static bool user_prepare_read(uint64_t space, uint64_t address,
                              uint64_t length) {
    if (!address || !length || address >= USER_SPACE_LIMIT ||
        length > USER_SPACE_LIMIT - address) return false;
    struct process *process = process_current();
    uint64_t last = (address + length - 1) & ~(PAGE - 1);
    for (uint64_t page = address & ~(PAGE - 1);; page += PAGE) {
        if (vmm_space_translate(space, page) == 0) {
            if (process == NULL || process_space(process) != space ||
                !process_handle_fault(process, 0x4, page)) {
                return false;
            }
        }
        if (!vmm_space_user_range(space, page, PAGE)) return false;
        if (page == last) break;
    }
    return true;
}

bool echos_copy_to_user(uint64_t space, uint64_t address, const void *data,
                        uint64_t length) {
    return copy_to_user(space, address, data, length);
}

bool echos_copy_from_user(uint64_t space, uint64_t address, void *data,
                          uint64_t length) {
    return copy_from_user(space, address, data, length);
}

static bool copy_to_user(uint64_t space, uint64_t address, const void *data,
                         uint64_t length) {
    if (!user_prepare_write(space, address, length)) {
        return false;
    }
    uint8_t *target = (uint8_t *)(uintptr_t)address;
    const uint8_t *source = data;
    for (uint64_t i = 0; i < length; i++) {
        target[i] = source[i];
    }
    return true;
}

/* Copy a validated user buffer into a kernel structure. */
static bool copy_from_user(uint64_t space, uint64_t address, void *data,
                           uint64_t length) {
    if (!user_prepare_read(space, address, length)) {
        return false;
    }
    const uint8_t *source = (const uint8_t *)(uintptr_t)address;
    uint8_t *target = data;
    for (uint64_t i = 0; i < length; i++) {
        target[i] = source[i];
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/* Milestone 9: process lifecycle, IPC, input, directories                   */
/* ------------------------------------------------------------------------- */

static struct user_regs saved_regs(const struct interrupt_frame *frame) {
    return (struct user_regs){
        .rax = frame->rax,
        .rbx = frame->rbx,
        .rcx = frame->rcx,
        .rdx = frame->rdx,
        .rsi = frame->rsi,
        .rdi = frame->rdi,
        .rbp = frame->rbp,
        .rsp = frame->rsp,
        .r8 = frame->r8,
        .r9 = frame->r9,
        .r10 = frame->r10,
        .r11 = frame->r11,
        .r12 = frame->r12,
        .r13 = frame->r13,
        .r14 = frame->r14,
        .r15 = frame->r15,
        .rip = frame->rip,
        .rflags = frame->rflags,
    };
}

static int64_t sys_fork(struct process *process,
                        const struct interrupt_frame *frame) {
    struct user_regs regs = saved_regs(frame);
    /* The child resumes at the instruction after int 0x80 with rax = 0. */
    regs.rax = 0;

    int64_t pid = process_fork(process, &regs);
    if (pid > 0) {
        syscall_forks++;
    }
    return pid;
}

static int64_t sys_exec(uint64_t space, struct process *process, uint64_t path,
                        uint64_t argv_ptr) {
    char path_copy[SYS_PATH_MAX];
    int64_t length = copy_user_string(space, path, path_copy, sizeof(path_copy));
    if (length < 0) {
        return length;
    }
    if (length == 0 || path_copy[0] != '/') {
        return -ECHOS_EINVAL; /* exec paths are absolute */
    }

    /*
     * argv: a NULL-terminated array of user pointers. The array and every
     * string in it are validated and copied before the loader sees anything,
     * so a bad pointer cannot leave a half-built image behind.
     */
    static char strings[SYS_ARG_MAX][PROCESS_STRING_MAX];
    const char *argv[SYS_ARG_MAX];
    uint32_t argc = 0;

    if (argv_ptr != 0) {
        if (!user_prepare_read(space, argv_ptr, sizeof(uint64_t))) {
            return -ECHOS_EFAULT;
        }
        for (uint32_t i = 0; i < SYS_ARG_MAX; i++) {
            uint64_t slot = argv_ptr + (uint64_t)i * sizeof(uint64_t);
            /* A lazy argv array is materialised page by page as we walk it. */
            if (!user_prepare_read(space, slot, sizeof(uint64_t))) {
                return -ECHOS_EFAULT;
            }
            uint64_t pointer = *(const uint64_t *)(uintptr_t)slot;
            if (pointer == 0) {
                break;
            }
            int64_t copied = copy_user_string(space, pointer, strings[i],
                                              PROCESS_STRING_MAX);
            if (copied < 0) {
                return copied;
            }
            argv[i] = strings[i];
            argc++;
            if (i + 1 == SYS_ARG_MAX) {
                /* No terminator inside the array: refuse rather than guess. */
                return -ECHOS_E2BIG;
            }
        }
    }
    if (argc == 0) {
        /* execv requires at least argv[0]. */
        argv[0] = path_copy;
        argc = 1;
    }

    enum process_error error = PROCESS_OK;
    enum elf_status elf = ELF_OK;
    if (!process_exec(process, path_copy, argv, argc, &error, &elf)) {
        syscall_rejects++;
        kprintf("Syscall     : exec \"%s\" refused (%d, %s)\n", path_copy,
                (int)error, elf_status_name(elf));
        switch (error) {
            case PROCESS_ERR_NOT_FOUND: return -ECHOS_ENOENT;
            case PROCESS_ERR_NOT_FILE: return -ECHOS_EISDIR;
            case PROCESS_ERR_ELF: return -ECHOS_ENOEXEC;
            case PROCESS_ERR_STACK: return -ECHOS_E2BIG;
            case PROCESS_ERR_MEMORY: return -ECHOS_ENOMEM;
            case PROCESS_ERR_NO_SLOT: return -ECHOS_EAGAIN;
            case PROCESS_ERR_ARGUMENT: return -ECHOS_EINVAL;
            case PROCESS_OK: break;
        }
        return -ECHOS_EINVAL;
    }
    /* process_exec() committed: this line is unreachable. */
    syscall_execs++;
    return 0;
}

static int64_t sys_wait(uint64_t space, struct process *process, int64_t pid,
                        uint64_t status_ptr, uint64_t options) {
    if (status_ptr != 0 && !user_range(space, status_ptr, sizeof(uint64_t))) {
        return -ECHOS_EFAULT;
    }
    if (options > UINT32_MAX) {
        return -ECHOS_EINVAL;
    }

    uint64_t status = 0;
    int64_t collected = process_wait(process, pid, (uint32_t)options, &status);
    if (collected < 0) {
        return collected;
    }
    syscall_waits++;
    if (status_ptr != 0) {
        if (!copy_to_user(space, status_ptr, &status, sizeof(status))) {
            /* The child is already collected; report the bad pointer. */
            return -ECHOS_EFAULT;
        }
    }
    return collected;
}

static int64_t sys_pipe(uint64_t space, struct process *process,
                        uint64_t fds_ptr, uint32_t flags) {
    if (!user_prepare_write(space, fds_ptr, 2 * sizeof(int32_t))) {
        return -ECHOS_EFAULT;
    }
    int fds[2] = {-1, -1};
    int result = fd_pipe(process_fd_table(process), fds);
    if (result < 0) {
        return result;
    }
    for (int i = 0; i < 2; i++)
        fd_lookup(process_fd_table(process), fds[i])->flags |= flags;
    int32_t out[2] = {(int32_t)fds[0], (int32_t)fds[1]};
    if (!copy_to_user(space, fds_ptr, out, sizeof(out))) {
        /* Roll the descriptors back so a failed copy cannot leak the pipe. */
        fd_close(process_fd_table(process), fds[0]);
        fd_close(process_fd_table(process), fds[1]);
        return -ECHOS_EFAULT;
    }
    syscall_pipes++;
    return 0;
}

static int64_t sys_getinfo(uint64_t space, uint64_t index, uint64_t out_ptr) {
    if (!user_range(space, out_ptr, sizeof(struct echos_procinfo))) {
        return -ECHOS_EFAULT;
    }
    if (index > PROCESS_MAX) {
        return 0; /* past the end of the table: same answer as "no more" */
    }

    struct process_info info;
    if (!process_info_get((uint32_t)index, &info)) {
        return 0;
    }
    /*
     * Every byte handed to ring 3 is written here, explicitly: the structure
     * lives on the kernel stack, and a field left unset would publish whatever
     * the previous frame left behind.
     */
    struct echos_procinfo copy;
    uint8_t *raw = (uint8_t *)&copy;
    for (uint64_t i = 0; i < sizeof(copy); i++) {
        raw[i] = 0;
    }
    copy.pid = info.pid;
    copy.ppid = info.ppid;
    copy.state = info.state;
    copy.pad0 = 0;
    copy.exit_status = info.exit_status;
    copy.ticks = info.ticks;
    for (uint32_t i = 0; i < sizeof(copy.name); i++) {
        copy.name[i] = (i < PROCESS_NAME_MAX) ? info.name[i] : '\0';
    }
    if (!copy_to_user(space, out_ptr, &copy, sizeof(copy))) {
        return -ECHOS_EFAULT;
    }
    return 1;
}

static int64_t sys_opendir(uint64_t space, struct process *process,
                           uint64_t path) {
    char copy[SYS_PATH_MAX];
    int64_t length = copy_user_string(space, path, copy, sizeof(copy));
    if (length < 0) {
        return length;
    }
    if (length == 0 || copy[0] != '/') {
        return -ECHOS_EINVAL;
    }

    struct vfs_node node;
    if (!vfs_lookup(copy, &node)) {
        return -ECHOS_ENOENT;
    }
    if (node.type != VFS_NODE_DIRECTORY) {
        return -ECHOS_ENOTDIR;
    }
    return fd_opendir(process_fd_table(process), &node);
}

static int64_t sys_readdir(uint64_t space, struct process *process, uint64_t fd,
                           uint64_t entry_ptr) {
    if (!user_range(space, entry_ptr, sizeof(struct echos_dirent))) {
        return -ECHOS_EFAULT;
    }
    if (fd >= ECHOS_FD_MAX) {
        return -ECHOS_EBADF;
    }
    struct file_descriptor *descriptor =
        fd_lookup(process_fd_table(process), (int64_t)fd);
    if (descriptor == NULL) {
        return -ECHOS_EBADF;
    }
    if (descriptor->kind != FD_DIRECTORY) {
        return -ECHOS_ENOTDIR;
    }

    struct vfs_dirent entry;
    if (!fd_readdir(descriptor, &entry)) {
        return 0; /* end of directory */
    }

    struct echos_dirent copy;
    for (uint32_t i = 0; i < ECHOS_DIRENT_NAME_MAX; i++) {
        copy.name[i] = (i < VFS_NAME_MAX) ? entry.name[i] : '\0';
    }
    copy.name[ECHOS_DIRENT_NAME_MAX - 1] = '\0';
    copy.type = (entry.type == VFS_NODE_DIRECTORY) ? ECHOS_DIRENT_DIRECTORY
                                                   : ECHOS_DIRENT_FILE;
    copy.pad0 = 0;
    copy.size = entry.size;
    if (!copy_to_user(space, entry_ptr, &copy, sizeof(copy))) {
        return -ECHOS_EFAULT;
    }
    return 1;
}

static int64_t sys_meminfo(uint64_t space, uint64_t out_ptr) {
    if (!user_range(space, out_ptr, sizeof(struct echos_meminfo))) {
        return -ECHOS_EFAULT;
    }
    struct echos_meminfo info;
    info.frames_total = pmm_total_frames();
    info.frames_free = pmm_free_frame_count();
    info.user_frames = vmm_user_frame_count();
    info.user_spaces = vmm_user_space_count();
    info.heap_used = heap_used_bytes();
    info.heap_free = heap_free_bytes();
    info.tick_hz = timer_frequency();
    info.processes = process_count();
    info.threads = thread_count();
    if (!copy_to_user(space, out_ptr, &info, sizeof(info))) {
        return -ECHOS_EFAULT;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Milestone 11: memory mappings, stat, time, process groups, priorities     */
/* ------------------------------------------------------------------------- */

/* Translate ECHOS_PROT_* into page-table permission bits. */
static uint64_t vmm_prot(uint64_t prot) {
    uint64_t flags = 0;
    if ((prot & ECHOS_PROT_WRITE) != 0) {
        flags |= VMM_WRITABLE;
    }
    if ((prot & ECHOS_PROT_EXEC) == 0) {
        flags |= VMM_NO_EXECUTE;
    }
    return flags;
}

static int64_t sys_mmap(struct process *process, uint64_t address,
                        uint64_t length, uint64_t prot, uint64_t flags) {
    /*
     * Only anonymous private mappings are backed by real functionality. A
     * file-backed mapping would need a page cache the VFS does not have, and a
     * shared mapping would need a lifetime story no current object provides;
     * both are refused explicitly rather than approximated.
     */
    if ((flags & ~(uint64_t)ECHOS_MAP_SUPPORTED) != 0) {
        return -ECHOS_ENOTSUP;
    }
    if ((flags & (ECHOS_MAP_PRIVATE | ECHOS_MAP_ANONYMOUS)) !=
        (ECHOS_MAP_PRIVATE | ECHOS_MAP_ANONYMOUS)) {
        return -ECHOS_EINVAL;
    }
    if ((prot & ~(uint64_t)(ECHOS_PROT_READ | ECHOS_PROT_WRITE |
                            ECHOS_PROT_EXEC)) != 0) {
        return -ECHOS_EINVAL;
    }
    if ((prot & ECHOS_PROT_READ) == 0) {
        /* x86 page tables cannot forbid reads in user mode, so PROT_NONE and
         * write-only mappings are refused instead of being handed back as
         * silently readable memory. */
        return -ECHOS_ENOTSUP;
    }
    if (length == 0) {
        return -ECHOS_EINVAL;
    }
    if ((address & (PAGE - 1)) != 0) {
        return -ECHOS_EINVAL;
    }

    uint64_t base = 0;
    int64_t result = process_map_anon(process, address, length, vmm_prot(prot),
                                      &base);
    if (result < 0) {
        return result;
    }
    return (int64_t)base;
}

static int64_t sys_munmap(struct process *process, uint64_t address,
                          uint64_t length) {
    int64_t result = process_unmap(process, address, length);
    if (!result) gfxipc_shm_release(process, address, length);
    return result;
}

static int64_t sys_mprotect(struct process *process, uint64_t address,
                            uint64_t length, uint64_t prot) {
    if ((prot & ~(uint64_t)(ECHOS_PROT_READ | ECHOS_PROT_WRITE |
                            ECHOS_PROT_EXEC)) != 0) {
        return -ECHOS_EINVAL;
    }
    if ((prot & ECHOS_PROT_READ) == 0) {
        return -ECHOS_ENOTSUP; /* see sys_mmap */
    }
    return process_protect(process, address, length, vmm_prot(prot));
}

static int64_t sys_memstats(uint64_t space, uint64_t out_ptr) {
    if (!user_range(space, out_ptr, sizeof(struct echos_memstats))) {
        return -ECHOS_EFAULT;
    }
    struct echos_memstats stats;
    stats.frames_total = pmm_total_frames();
    stats.frames_free = pmm_free_frame_count();
    stats.frames_used = pmm_used_frame_count();
    stats.frames_peak = pmm_peak_used_frames();
    stats.frames_shared = pmm_shared_frame_count();
    stats.alloc_calls = pmm_alloc_count();
    stats.release_calls = pmm_release_count();
    stats.double_frees = pmm_double_free_count();
    stats.out_of_memory = pmm_out_of_memory_count();
    stats.largest_free_run = pmm_largest_free_run();
    stats.user_frames = vmm_user_frame_count();
    stats.user_tables = vmm_user_table_count();
    stats.user_spaces = vmm_user_space_count();
    stats.page_size = PAGE;
    stats.tick_hz = timer_frequency();
    if (!copy_to_user(space, out_ptr, &stats, sizeof(stats))) {
        return -ECHOS_EFAULT;
    }
    return 0;
}

static void copy_text(char *target, uint64_t size, const char *source) {
    uint64_t i = 0;
    for (; i + 1 < size && source[i] != '\0'; i++) {
        target[i] = source[i];
    }
    target[i] = '\0';
}

static int64_t sys_uname(uint64_t space, uint64_t out_ptr) {
    if (!user_range(space, out_ptr, sizeof(struct echos_utsname))) {
        return -ECHOS_EFAULT;
    }
    struct echos_utsname name;
    for (uint64_t i = 0; i < sizeof(name); i++) {
        ((char *)&name)[i] = '\0';
    }
    copy_text(name.sysname, sizeof(name.sysname), "EchOS");
    copy_text(name.release, sizeof(name.release), "0.1");
    copy_text(name.version, sizeof(name.version), "Milestone 11");
    copy_text(name.machine, sizeof(name.machine), "x86_64");
    if (!copy_to_user(space, out_ptr, &name, sizeof(name))) {
        return -ECHOS_EFAULT;
    }
    return 0;
}

static int64_t sys_clock_gettime(uint64_t space, uint64_t clock_id,
                                 uint64_t out_ptr) {
    if (clock_id != ECHOS_CLOCK_MONOTONIC && clock_id != ECHOS_CLOCK_UPTIME) {
        return -ECHOS_EINVAL; /* no wall clock exists on this machine */
    }
    if (!user_range(space, out_ptr, sizeof(struct echos_timespec))) {
        return -ECHOS_EFAULT;
    }
    uint64_t nanoseconds = clock_monotonic_ns();
    struct echos_timespec value;
    value.seconds = (int64_t)(nanoseconds / 1000000000ULL);
    value.nanoseconds = (int64_t)(nanoseconds % 1000000000ULL);
    if (!copy_to_user(space, out_ptr, &value, sizeof(value))) {
        return -ECHOS_EFAULT;
    }
    return 0;
}

static int64_t sys_nanosleep(uint64_t space, struct process *process,
                             uint64_t request_ptr) {
    if (!user_range(space, request_ptr, sizeof(struct echos_timespec))) {
        return -ECHOS_EFAULT;
    }
    struct echos_timespec request;
    if (!copy_from_user(space, request_ptr, &request, sizeof(request))) {
        return -ECHOS_EFAULT;
    }
    if (request.seconds < 0 || request.nanoseconds < 0 ||
        request.nanoseconds >= 1000000000LL) {
        return -ECHOS_EINVAL;
    }
    uint64_t total_ns = (uint64_t)request.seconds * 1000000000ULL +
                        (uint64_t)request.nanoseconds;
    uint64_t tick_ns = 1000000000ULL / timer_frequency();
    uint64_t ticks = (total_ns + tick_ns - 1) / tick_ns;
    if (ticks > SYS_SLEEP_MAX) {
        /* Long sleeps are refused, not shortened: a program that asks for an
         * hour and gets a second would be silently wrong. */
        return -ECHOS_EINVAL;
    }
    if (ticks != 0) {
        process_mark_blocked(process);
        thread_sleep_ticks(ticks);
        process_mark_running(process);
        /*
         * A signal wakes the sleeper early, so the sleep is only complete when
         * nothing deliverable arrived. Reporting -EINTR is honest: the caller
         * did not get the interval it asked for, and nothing else was lost.
         */
        if (signal_interrupts_syscall(process)) {
            return -ECHOS_EINTR;
        }
    }
    return 0;
}

static int64_t sys_getpgrp(struct process *process) {
    return (int64_t)process_pgid(process);
}

static int64_t sys_setpgid(struct process *process, uint64_t pid,
                           uint64_t pgid) {
    return process_setpgid(process, (int64_t)pid, (int64_t)pgid);
}

static int64_t sys_getprio(struct process *process) {
    return (int64_t)process_priority(process);
}

static int64_t sys_setprio(struct process *process, uint64_t priority) {
    if (priority > THREAD_PRIORITY_MAX) {
        return -ECHOS_EINVAL;
    }
    process_set_priority(process, (int)priority);
    return 0;
}

static int64_t sys_schedstat(uint64_t space, struct process *process,
                             uint64_t out_ptr) {
    if (!user_range(space, out_ptr, sizeof(struct echos_schedstat))) {
        return -ECHOS_EFAULT;
    }
    struct scheduler_stats stats;
    scheduler_get_stats(&stats);
    struct echos_schedstat copy;
    copy.switches = stats.switches;
    copy.preemptions = stats.preemptions;
    copy.yields = stats.yields;
    copy.blocks = stats.blocks;
    copy.wakeups = stats.wakeups;
    copy.sleeps = stats.sleeps;
    copy.idle_ticks = stats.idle_ticks;
    copy.max_ready = stats.max_ready;
    copy.reaped = stats.reaped;
    copy.threads = thread_count();
    copy.live_threads = thread_live_count();
    copy.priority = (uint64_t)process_priority(process);
    if (!copy_to_user(space, out_ptr, &copy, sizeof(copy))) {
        return -ECHOS_EFAULT;
    }
    return 0;
}

static void fill_stat(struct echos_stat *out, enum vfs_node_type type,
                      uint64_t size) {
    out->type = (type == VFS_NODE_DIRECTORY) ? ECHOS_STAT_DIRECTORY
                                             : ECHOS_STAT_FILE;
    out->pad0 = 0;
    out->size = size;
    out->inode = 0; /* the FAT filesystem has no inode numbers to report */
}

static int64_t sys_fstat(uint64_t space, struct process *process, uint64_t fd,
                         uint64_t out_ptr) {
    if (fd >= ECHOS_FD_MAX) {
        return -ECHOS_EBADF;
    }
    if (!user_range(space, out_ptr, sizeof(struct echos_stat))) {
        return -ECHOS_EFAULT;
    }
    struct file_descriptor *descriptor =
        fd_lookup(process_fd_table(process), (int64_t)fd);
    if (descriptor == NULL) {
        return -ECHOS_EBADF;
    }
    if (descriptor->kind != FD_FILE && descriptor->kind != FD_DIRECTORY) {
        return -ECHOS_ENOTSUP; /* pipes and the console have no metadata */
    }

    struct echos_stat info;
    fill_stat(&info, descriptor->node.type, descriptor->node.size);
    if (!copy_to_user(space, out_ptr, &info, sizeof(info))) {
        return -ECHOS_EFAULT;
    }
    return 0;
}

static int64_t sys_stat(uint64_t space, uint64_t path_ptr,
                        uint64_t out_ptr) {
    char path[SYS_PATH_MAX];
    int64_t length = copy_user_string(space, path_ptr, path, sizeof(path));
    if (length < 0) {
        return length;
    }
    if (length == 0 || path[0] != '/') {
        return -ECHOS_EINVAL;
    }
    if (!user_range(space, out_ptr, sizeof(struct echos_stat))) {
        return -ECHOS_EFAULT;
    }

    struct vfs_node node;
    if (!vfs_lookup(path, &node)) {
        return -ECHOS_ENOENT;
    }
    struct echos_stat info;
    fill_stat(&info, node.type, node.size);
    if (!copy_to_user(space, out_ptr, &info, sizeof(info))) {
        return -ECHOS_EFAULT;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Milestone 18: signals, sessions and the terminal                          */
/* ------------------------------------------------------------------------- */

static int64_t sys_kill(struct process *process, uint64_t pid,
                        uint64_t signum) {
    return signal_send(process, (int64_t)pid, (int64_t)signum);
}

/*
 * sigaction(). Only the dispositions this kernel has are accepted, and a real
 * handler must come with a restorer that is mapped in the caller's own
 * program window: a handler the kernel could enter but never leave is refused
 * here rather than discovered at delivery time.
 */
static int64_t sys_sigaction(uint64_t space, struct process *process,
                             uint64_t signum, uint64_t act_ptr,
                             uint64_t old_ptr) {
    if (!signal_valid((int64_t)signum)) {
        return -ECHOS_EINVAL;
    }
    if ((ECHOS_SIG_UNTRAPPABLE & (1u << ((uint32_t)signum - 1))) != 0) {
        return -ECHOS_EINVAL; /* SIGKILL and SIGSTOP have no settable action */
    }
    if (old_ptr != 0 &&
        !user_range(space, old_ptr, sizeof(struct echos_sigaction))) {
        return -ECHOS_EFAULT;
    }

    if (act_ptr != 0) {
        struct echos_sigaction act;
        if (!copy_from_user(space, act_ptr, &act, sizeof(act))) {
            return -ECHOS_EFAULT;
        }
        if (act.flags != 0) {
            return -ECHOS_EINVAL;
        }
        if (act.mask > UINT32_MAX) {
            return -ECHOS_EINVAL;
        }
        if (act.handler > ECHOS_SIG_IGN) {
            if (!signal_handler_address_ok(process, act.handler)) {
                return -ECHOS_EFAULT;
            }
            if (act.restorer == 0 ||
                !signal_handler_address_ok(process, act.restorer)) {
                return -ECHOS_EFAULT;
            }
            process_set_signal_restorer(process, act.restorer);
        }
        if (!process_signal_handler_set(process, (int)signum, act.handler,
                                        act.mask)) {
            return -ECHOS_EINVAL;
        }
    }

    if (old_ptr != 0) {
        struct echos_sigaction old;
        old.handler = process_signal_handler(process, (int)signum);
        old.restorer = process_signal_restorer(process);
        old.mask = process_signal_handler_mask(process, (int)signum);
        old.flags = 0;
        if (!copy_to_user(space, old_ptr, &old, sizeof(old))) {
            return -ECHOS_EFAULT;
        }
    }
    return 0;
}

static int64_t sys_sigprocmask(uint64_t space, struct process *process,
                               uint64_t how, uint64_t set_ptr,
                               uint64_t old_ptr) {
    if (old_ptr != 0 && !user_range(space, old_ptr, sizeof(uint64_t))) {
        return -ECHOS_EFAULT;
    }
    /*
     * `how` is validated even when `set` is NULL. POSIX lets a query ignore it,
     * but a call carrying a nonsense operation is a caller bug, and silently
     * answering 0 hides it: SIGMASKTEST's unknown-action case used to pass.
     */
    if (how > ECHOS_SIG_SETMASK) {
        return -ECHOS_EINVAL;
    }
    uint32_t previous = process_signal_blocked(process);

    if (set_ptr != 0) {
        uint64_t raw = 0;
        if (!copy_from_user(space, set_ptr, &raw, sizeof(raw))) {
            return -ECHOS_EFAULT;
        }
        if ((raw & ~(uint64_t)ECHOS_SIG_FULL_MASK) != 0) {
            return -ECHOS_EINVAL;
        }
        uint32_t set = (uint32_t)raw;
        uint32_t result = previous;
        if (how == ECHOS_SIG_BLOCK) {
            result = previous | set;
        } else if (how == ECHOS_SIG_UNBLOCK) {
            result = previous & ~set;
        } else {
            result = set;
        }
        /* SIGKILL/SIGSTOP are stripped by the setter, never by the caller. */
        process_set_signal_blocked(process, result);
    }

    if (old_ptr != 0) {
        uint64_t out = (uint64_t)previous;
        if (!copy_to_user(space, old_ptr, &out, sizeof(out))) {
            return -ECHOS_EFAULT;
        }
    }
    return 0;
}

static int64_t sys_sigpending(uint64_t space, struct process *process,
                              uint64_t out_ptr) {
    if (!user_range(space, out_ptr, sizeof(uint64_t))) {
        return -ECHOS_EFAULT;
    }
    uint64_t pending = (uint64_t)process_pending(process);
    if (!copy_to_user(space, out_ptr, &pending, sizeof(pending))) {
        return -ECHOS_EFAULT;
    }
    return 0;
}

/*
 * sigsuspend(): install `mask`, wait for a signal that would do something, and
 * restore the previous mask. It always reports -EINTR: the contract is that a
 * signal handler ran (or the process stopped), not that a value was produced.
 */
static int64_t sys_sigsuspend(uint64_t space, struct process *process,
                              uint64_t mask_ptr) {
    if (!user_range(space, mask_ptr, sizeof(uint64_t))) {
        return -ECHOS_EFAULT;
    }
    uint64_t raw = 0;
    if (!copy_from_user(space, mask_ptr, &raw, sizeof(raw))) {
        return -ECHOS_EFAULT;
    }
    if ((raw & ~(uint64_t)ECHOS_SIG_FULL_MASK) != 0) {
        return -ECHOS_EINVAL;
    }

    uint32_t saved = process_signal_blocked(process);
    process_set_signal_blocked(process, (uint32_t)raw);

    /*
     * The syscall gate runs with interrupts disabled, so the check-and-block
     * below cannot miss a generation: a signal that arrives while this thread
     * idles inside scheduler_block() wakes it through the channel. Nothing is
     * ever waited on that could not arrive, because only a signal, a kill or a
     * stop can end this wait.
     */
    uint64_t flags = irq_save_disable();
    while (!signal_interrupts_syscall(process)) {
        if (process_space(process) == 0) {
            break; /* the process is being torn down underneath us */
        }
        process_mark_blocked(process);
        scheduler_block((uint64_t)(uintptr_t)process);
        process_mark_running(process);
    }
    irq_restore(flags);

    process_set_signal_blocked(process, saved);
    return -ECHOS_EINTR;
}

static int64_t sys_tcgetattr(uint64_t space, uint64_t fd, uint64_t out_ptr) {
    if (fd != ECHOS_FD_STDIN && fd != ECHOS_FD_STDOUT &&
        fd != ECHOS_FD_STDERR) {
        return -ECHOS_ENOTTY;
    }
    if (!user_range(space, out_ptr, sizeof(struct echos_termios))) {
        return -ECHOS_EFAULT;
    }
    struct echos_termios settings;
    tty_get_termios(tty_console(), &settings);
    if (!copy_to_user(space, out_ptr, &settings, sizeof(settings))) {
        return -ECHOS_EFAULT;
    }
    return 0;
}

static int64_t sys_tcsetattr(uint64_t space, uint64_t fd, uint64_t action,
                             uint64_t settings_ptr) {
    if (fd != ECHOS_FD_STDIN && fd != ECHOS_FD_STDOUT &&
        fd != ECHOS_FD_STDERR) {
        return -ECHOS_ENOTTY;
    }
    if (!user_range(space, settings_ptr, sizeof(struct echos_termios))) {
        return -ECHOS_EFAULT;
    }
    struct echos_termios settings;
    if (!copy_from_user(space, settings_ptr, &settings, sizeof(settings))) {
        return -ECHOS_EFAULT;
    }
    if (action > UINT32_MAX) {
        return -ECHOS_EINVAL;
    }
    return tty_set_termios(tty_console(), (uint32_t)action, &settings);
}

static int64_t sys_tcgetpgrp(uint64_t fd) {
    if (fd != ECHOS_FD_STDIN && fd != ECHOS_FD_STDOUT &&
        fd != ECHOS_FD_STDERR) {
        return -ECHOS_ENOTTY;
    }
    return (int64_t)tty_foreground_pgrp(tty_console());
}

static int64_t sys_tcsetpgrp(struct process *process, uint64_t fd,
                             uint64_t pgid) {
    if (fd != ECHOS_FD_STDIN && fd != ECHOS_FD_STDOUT &&
        fd != ECHOS_FD_STDERR) {
        return -ECHOS_ENOTTY;
    }
    if (pgid == 0 || pgid > UINT32_MAX) {
        return -ECHOS_EINVAL;
    }
    return tty_set_foreground(tty_console(), process, (uint32_t)pgid);
}

/* ------------------------------------------------------------------------- */
/* Dispatcher                                                                */
/* ------------------------------------------------------------------------- */

void syscall_init(void) {
    syscalls = 0;
    syscall_writes = 0;
    syscall_reads = 0;
    syscall_opens = 0;
    syscall_closes = 0;
    syscall_exits = 0;
    syscall_getpid = 0;
    syscall_getticks = 0;
    syscall_rejects = 0;
    syscall_forks = 0;
    syscall_execs = 0;
    syscall_waits = 0;
    syscall_pipes = 0;
    syscall_sleeps = 0;
}

/*
 * Called from the network wait loops while a system call is blocked in them.
 * The `int 0x80` gate runs with interrupts masked, so without this the PIT could
 * not advance and no network deadline would ever expire. Interrupts are enabled
 * only for the duration of one poll iteration and the original state is
 * restored immediately.
 */
static void net_syscall_relax(void) {
    uint64_t flags;
    __asm__ volatile("pushfq; popq %0" : "=r"(flags));
    interrupts_enable();
    __asm__ volatile("pause");
    if ((flags & 0x200) == 0) interrupts_disable();
}

/* Wait loops may be preempted by another network caller. Keep the hook
 * installed until the last waiter returns, or its timer would stop. */
static unsigned net_waiters;
static void begin_net_wait(void) {
    if (!net_waiters++) net_set_wait_hook(net_syscall_relax);
}
static void end_net_wait(void) {
    if (!--net_waiters) net_set_wait_hook(NULL);
}

/* One TCP endpoint exists in net.c. Ownership lives across syscalls and
 * is released on reap, even after a fault or a cancelled download. */
static struct net_tcp_conn stream;
static struct process *stream_owner;
static bool http_busy;

void syscall_stream_release(struct process *p) {
    if (p && stream_owner == p) {
        net_tcp_close(&stream, 0);
        stream_owner = NULL;
    }
}

static int64_t stream_io(struct process *p, uint64_t op, uint64_t arg, uint64_t n) {
    uint64_t space = process_space(p);
    uint8_t *data = process_io_buffer(p);
    if (op == TCP_OPEN) {
        if (!net_ready()) return -ECHOS_ENODEV;
        if (stream_owner || http_busy) return -ECHOS_EAGAIN;
        if (!arg || (n != 80 && n != 443)) return -ECHOS_EINVAL;
        stream_owner = p;
        begin_net_wait();
        bool ok = net_tcp_connect(&stream, arg, n, 75);
        end_net_wait();
        if (!ok) stream_owner = NULL;
        return ok ? 0 : -ECHOS_EIO;
    }
    if (stream_owner != p) return -ECHOS_EBADF;
    if (op == TCP_CLOSE) {
        syscall_stream_release(p);
        return 0;
    }
    if (!n || n > SYS_IO_MAX) return -ECHOS_EINVAL;
    if (op == TCP_SEND) {
        if (n > NET_TCP_TX_CAPACITY) n = NET_TCP_TX_CAPACITY;
        if (!copy_from_user(space, arg, data, n)) return -ECHOS_EFAULT;
        begin_net_wait();
        int sent = net_tcp_send(&stream, data, n, 75);
        end_net_wait();
        return sent < 0 ? -ECHOS_EIO : sent;
    }
    if (op != TCP_RECV) return -ECHOS_EINVAL;
    net_poll();
    if (!stream.rx_length && !stream.fin && !stream.reset) return -ECHOS_EAGAIN;
    if (!user_prepare_write(space, arg, n)) return -ECHOS_EFAULT;
    int got = net_tcp_recv(&stream, data, n, 0);
    if (got < 0) return -ECHOS_EIO;
    return !got || copy_to_user(space, arg, data, got) ? got : -ECHOS_EFAULT;
}

static int64_t poll_events(struct process *p, uint64_t mask, uint64_t fd, uint64_t ticks) {
    if (!mask || (mask & ~(uint64_t)(POLL_TCP | POLL_WINDOW | POLL_PIPE)) ||
        ticks > SYS_SLEEP_MAX) return -ECHOS_EINVAL;
    struct file_descriptor *file = NULL;
    if (mask & POLL_PIPE) {
        file = fd_lookup(process_fd_table(p), fd);
        if (!file || file->kind != FD_PIPE_READ) return -ECHOS_EBADF;
    }
    if ((mask & POLL_TCP) && stream_owner != p) return -ECHOS_EBADF;
    uint64_t end = timer_ticks() + ticks;
    if (mask == POLL_WINDOW) return gfxipc_msg_wait(p, end);
    for (;;) {
        int ready = 0;
        if (mask & POLL_TCP) {
            net_poll();
            if (stream.rx_length || stream.reset || stream.fin) ready |= POLL_TCP;
        }
        if (file && pipe_read_ready(file->pipe)) ready |= POLL_PIPE;
        if ((mask & POLL_WINDOW) && gfxipc_msg_pending(p)) ready |= POLL_WINDOW;
        if (ready || timer_ticks() >= end) return ready;
        thread_sleep_ticks(1);
    }
}

int hardware_random(uint64_t *words, unsigned count) {
    uint32_t features, leaf=1;
    __asm__ volatile("cpuid" : "=c"(features), "+a"(leaf) : : "rbx", "rdx");
    if (!(features & (1u << 30))) return -ECHOS_ENODEV;
    for (unsigned i = 0; i < count; i++) {
        unsigned char ok = 0;
        for (int j = 0; j < 10 && !ok; j++)
            __asm__ volatile("rdrand %0; setc %1" : "=r"(words[i]), "=qm"(ok) :: "cc");
        if (!ok) return -ECHOS_EIO;
    }
    return 0;
}

static int64_t random_bytes(uint64_t space, uint64_t address, uint64_t size) {
    uint64_t words[8];
    if (!size || size > sizeof(words)) return -ECHOS_EINVAL;
    int error = hardware_random(words, (size + 7) / 8);
    if (error) return error;
    return copy_to_user(space, address, words, size) ? (int64_t)size : -ECHOS_EFAULT;
}

static unsigned cmos(unsigned reg) {
    outb(0x70, reg);
    return inb(0x71);
}

/* PC RTC in UTC. Reject inconsistent snapshots and invalid dates. */
static int64_t rtc_seconds(void) {
    const unsigned regs[] = {0, 2, 4, 7, 8, 9};
    const unsigned days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    unsigned mode = cmos(11), t[6];
    if (cmos(10) & 128) return -ECHOS_EAGAIN;
    for (int i = 0; i < 6; i++) t[i] = cmos(regs[i]);
    if ((cmos(10) & 128) || t[0] != cmos(0)) return -ECHOS_EAGAIN;
    bool pm = t[2] & 128;
    t[2] &= 127;
    if (!(mode & 4)) for (int i = 0; i < 6; i++) t[i] = t[i]/16*10 + t[i]%16;
    if (!(mode & 2)) t[2] = t[2]%12 + (pm ? 12 : 0);
    if (t[0] > 59 || t[1] > 59 || t[2] > 23 || !t[4] || t[4] > 12 ||
        !t[3] || t[3] > days[t[4]-1] + (t[4] == 2 && !(t[5]%4)) ||
        t[5] > 99) return -ECHOS_EIO;
    unsigned d = 10957 + t[5]*365 + (t[5]+3)/4 + t[3]-1;
    for (unsigned m = 1; m < t[4]; m++)
        d += days[m-1] + (m == 2 && !(t[5]%4));
    return (int64_t)d*86400 + t[2]*3600 + t[1]*60 + t[0];
}

/* Linux linker mappings. Fixed overlays are restricted to an existing
 * private range. They cannot replace the image, stack or Aurora frames. */
static int64_t linux_mmap(struct process *p, struct interrupt_frame *f) {
    const uint64_t denywrite = 0x800, stack = 0x20000;
    uint64_t len = f->rsi, addr = f->rdi, prot = f->rdx, flags = f->r10;
    bool anon = flags & ECHOS_MAP_ANONYMOUS;
    bool fixed = flags & ECHOS_MAP_FIXED;
    if (!len || len > 256 * 1024 * 1024 || (prot & ~7ULL) ||
        (prot && !(prot & ECHOS_PROT_READ)) || (prot & 6) == 6 ||
        !(flags & ECHOS_MAP_PRIVATE) ||
        (flags & ~(ECHOS_MAP_SUPPORTED | ECHOS_MAP_FIXED | denywrite | stack)))
        return -ECHOS_EINVAL;

    uint64_t size = (len + PAGE - 1) & ~(PAGE - 1);
    struct vma_space *areas = process_vma_space(p);
    uint64_t space = process_space(p);
    if (fixed) {
        struct vma_entry *area = vma_space_find(areas, addr);
        if (!area || !(area->flags & VMA_LAZY) || (addr & (PAGE - 1)) ||
            size > area->end - addr) return -ECHOS_EINVAL;
    } else if ((addr & (PAGE - 1)) || addr < VMA_BASE || addr >= VMA_LIMIT ||
               vma_space_find_gap(areas, addr, size) != addr) {
        addr = 0; /* Linux non-fixed hints are advisory. */
    }
    if (anon) {
        struct vma_entry *area;
        if (fixed) {
            area = vma_space_protect(areas, addr, size, vmm_prot(prot));
            if (!area) return -ECHOS_ENOMEM;
            for (uint64_t i = 0; i < size; i += PAGE)
                vmm_space_unmap_page(space, addr + i);
        } else {
            int64_t status = process_map_anon(p, addr, size, vmm_prot(prot), &addr);
            if (status) return status;
            area = vma_space_find(areas, addr);
        }
        if (!prot) area->flags |= VMA_RESERVED;
        return addr;
    }

    /* Read once through the VFS into a private, zeroed, non-executable
     * mapping. This avoids re-walking the FAT chain for every page and
     * gives close/unlink no influence over the snapshot. The ELF loader
     * initially reserves the full image, including its zero-filled BSS. */
    struct file_descriptor *fd = fd_lookup(process_fd_table(p), f->r8);
    if (!fd || fd->kind != FD_FILE || !fd_readable(fd)) return -ECHOS_EBADF;
    uint64_t offset = f->r9;
    if (!prot || (offset & (PAGE - 1)) ||
        offset >= fd->node.size) return -ECHOS_EINVAL;
    uint64_t bytes = fd->node.size - offset;
    if (!(flags & denywrite) && (len - 1) / PAGE > (bytes - 1) / PAGE)
        return -ECHOS_EINVAL;
    if (bytes > size) bytes = size;
    if (fixed && !vmm_space_user_range(space, addr, size)) return -ECHOS_EINVAL;

    uint64_t saved_hint = process_mmap_hint(p);
    uint64_t staging;
    int64_t error = process_map_anon(p, fixed ? 0 : addr, size,
                                     VMM_WRITABLE | VMM_NO_EXECUTE, &staging);
    if (error) return error;
    error = -ECHOS_ENOMEM;
    for (uint64_t i = 0; i < size; i += PAGE)
        if (!process_handle_fault(p, 0x6, staging + i)) goto discard;
    size_t got;
    if (!vfs_read(&fd->node, offset, (void *)(uintptr_t)staging, bytes, &got) ||
        got != bytes) {
        error = -ECHOS_EIO;
        goto discard;
    }
    if (process_protect(p, staging, size, vmm_prot(prot))) goto discard;
    if (!fixed) return staging;

    /* All I/O, allocation and capacity checks precede the first swap.
     * Unmapping the staging range then releases the old frames. */
    if (!vma_space_protect(areas, addr, size, vmm_prot(prot))) goto discard;
    for (uint64_t i = 0; i < size; i += PAGE)
        vmm_space_swap_pages(space, addr + i, staging + i);
    error = addr;
discard:
    process_unmap(p, staging, size);
    process_set_mmap_hint(p, saved_hint);
    return error;
}

static int64_t linux_protect(struct process *p, uint64_t addr, uint64_t len,
                             uint64_t prot) {
    if ((prot & 6) == 6) return -ECHOS_EINVAL;
    /* The interpreter seals GNU_RELRO pages of the original executable
     * and ld.so. Never grant new permissions on either ELF image. */
    if (addr >= ELF_LOAD_MIN && addr < ELF_LOAD_MAX &&
        !(addr & (PAGE - 1)) && len && len <= ELF_LOAD_MAX - addr &&
        prot == ECHOS_PROT_READ) {
        uint64_t space = process_space(p);
        if (!vmm_space_user_range(space, addr, len)) return -ECHOS_EINVAL;
        return vmm_space_protect_range(space, addr, len, VMM_NO_EXECUTE)
                   ? 0 : -ECHOS_ENOMEM;
    }
    return sys_mprotect(p, addr, len, prot);
}

static int64_t linux_pread(struct process *process, struct interrupt_frame *f) {
    struct file_descriptor *fd = fd_lookup(process_fd_table(process), f->rdi);
    if (!fd || fd->kind != FD_FILE || !fd_readable(fd)) return -ECHOS_EBADF;
    if ((int64_t)f->r10 < 0 || f->rdx > SYS_READ_MAX) return -ECHOS_EINVAL;
    if (!f->rdx || f->r10 >= fd->node.size) return 0;
    struct file_descriptor cursor = *fd;
    cursor.offset = f->r10;
    uint8_t *data = process_io_buffer(process);
    int64_t bytes = fd_read(&cursor, data, f->rdx);
    if (bytes > 0 && !copy_to_user(process_space(process), f->rsi, data, bytes))
        return -ECHOS_EFAULT;
    return bytes;
}

/* x86-64 Linux stat layout. The FAT first cluster distinguishes nonempty
 * libraries even when their size or filename happens to match. */
static int64_t linux_stat(struct process *p, struct interrupt_frame *f) {
    struct file_descriptor *fd = fd_lookup(process_fd_table(p), f->rdi);
    if (!fd) return -ECHOS_EBADF;
    bool file = fd->kind == FD_FILE;
    uint64_t size = file ? fd->node.size : 0;
    bool fifo = fd->kind == FD_PIPE_READ || fd->kind == FD_PIPE_WRITE;
    uint64_t mode = file ? 0100644 : fifo ? 0010600 : 0020666;
    if (fd->kind == FD_DIRECTORY) mode = 0040755;
    uint64_t stat[18] = {file ? 1 : 2, file ? fd->node.cookie : f->rdi + 1,
                         1, mode, 0, 0,
                         size, PAGE, (size + 511) / 512};
    return copy_to_user(process_space(p), f->rsi, stat, sizeof(stat))
               ? 0 : -ECHOS_EFAULT;
}

static int64_t linux_writev(struct process *p, struct interrupt_frame *f) {
    if (f->rdx > 1024) return -ECHOS_EINVAL;
    int64_t total = 0;
    uint64_t space = process_space(p);
    for (uint64_t i = 0; i < f->rdx; i++) {
        struct { uint64_t base, length; } vec;
        if (!copy_from_user(space, f->rsi + i * sizeof(vec), &vec, sizeof(vec)))
            return total ? total : -ECHOS_EFAULT;
        uint64_t len = vec.length > SYS_WRITE_MAX ? SYS_WRITE_MAX : vec.length;
        int64_t wrote = sys_write(space, p, f->rdi, vec.base, len);
        if (wrote < 0) return total ? total : wrote;
        total += wrote;
        if ((uint64_t)wrote != vec.length) break;
    }
    return total;
}

static int64_t linux_readlink(struct process *p, struct interrupt_frame *f) {
    char path[SYS_PATH_MAX];
    const char target[] = "/proc/self/exe";
    int64_t n = copy_user_string(process_space(p), f->rdi, path, sizeof(path));
    if (n < 0) return n;
    if (!f->rdx) return -ECHOS_EINVAL;
    for (unsigned i = 0; i < sizeof(target); i++)
        if (path[i] != target[i]) return -ECHOS_ENOENT;
    const char *exe = process_exec_path(p);
    uint64_t len = 0;
    while (len < f->rdx && exe[len]) len++;
    return copy_to_user(process_space(p), f->rsi, exe, len)
               ? (int64_t)len : -ECHOS_EFAULT;
}

/* A connected Unix socket can send one buffer without ancillary data. */
static int64_t linux_sendmsg(struct process *p, struct interrupt_frame *f) {
    struct file_descriptor *fd = fd_lookup(process_fd_table(p), f->rdi);
    if (!fd || fd->kind != FD_PACKET) return -ECHOS_EBADF;
    if (f->rdx & ~0x4000ULL) return -ECHOS_ENOSYS; /* MSG_NOSIGNAL */
    struct { uint64_t name, namelen, iov, count, control, capacity, flags; } msg;
    struct { uint64_t base, size; } vec;
    uint64_t space = process_space(p);
    if (!copy_from_user(space, f->rsi, &msg, sizeof(msg))) return -ECHOS_EFAULT;
    if (msg.name || msg.capacity || msg.count != 1) return -ECHOS_ENOSYS;
    if (!copy_from_user(space, msg.iov, &vec, sizeof(vec))) return -ECHOS_EFAULT;
    if (vec.size > SYS_WRITE_MAX) return -ECHOS_EINVAL;
    return sys_write(space, p, f->rdi, vec.base, vec.size);
}

/* Linux x86-64 recvmsg for a single connected packet and one iovec. */
static int64_t linux_recvmsg(struct process *p, struct interrupt_frame *f) {
    struct file_descriptor *fd = fd_lookup(process_fd_table(p), f->rdi);
    if (!fd || fd->kind != FD_PACKET) return -ECHOS_EBADF;
    if (f->rdx) return -ECHOS_ENOSYS;
    struct {
        uint64_t name, namelen, iov, count, control, capacity, flags;
    } msg;
    struct { uint64_t base, size; } vec;
    struct {
        uint64_t length;
        uint32_t level, type, pid, uid, gid, padding;
    } cred = {28, 1, 2, 0, GNU_USER_ID, GNU_USER_ID, 0};
    uint64_t space = process_space(p);
    if (!copy_from_user(space, f->rsi, &msg, sizeof(msg))) return -ECHOS_EFAULT;
    if (msg.count != 1 || msg.name) return -ECHOS_ENOSYS;
    if (!copy_from_user(space, msg.iov, &vec, sizeof(vec))) return -ECHOS_EFAULT;
    if (!vec.size || vec.size > SYS_IO_MAX) return -ECHOS_EINVAL;
    if (!user_prepare_write(space, vec.base, vec.size) ||
        !user_prepare_write(space, f->rsi, sizeof(msg))) return -ECHOS_EFAULT;
    bool pass = fd_packet_credentials(fd, -1);
    bool deliver = pass && msg.capacity >= cred.length;
    uint64_t length = msg.capacity < sizeof(cred) ? cred.length : sizeof(cred);
    if (deliver && !user_prepare_write(space, msg.control, length)) return -ECHOS_EFAULT;
    uint8_t *data = process_io_buffer(p);
    /* Stream reads must leave bytes beyond the caller's buffer queued. */
    size_t limit = fd_packet_is_stream(fd) ? vec.size : SYS_IO_MAX;
    int64_t got = fd_packet_receive(fd, data, limit, &cred.pid);
    if (got <= 0) return got;
    msg.flags = pass && !deliver ? 8 : 0; /* MSG_CTRUNC */
    if ((uint64_t)got > vec.size) {
        got = vec.size;
        msg.flags |= 32; /* MSG_TRUNC */
    }
    msg.capacity = deliver ? length : 0;
    msg.namelen = 0;
    if (deliver && !copy_to_user(space, msg.control, &cred, length)) return -ECHOS_EFAULT;
    if (!copy_to_user(space, vec.base, data, got) ||
        !copy_to_user(space, f->rsi, &msg, sizeof(msg))) return -ECHOS_EFAULT;
    return got;
}

static int64_t linux_poll(struct process *p, struct interrupt_frame *f) {
    struct poll_item { int32_t fd; uint16_t events, returned; };
    struct poll_item items[ECHOS_FD_MAX];
    if (f->rsi > ECHOS_FD_MAX) return -ECHOS_EINVAL;
    uint64_t space = process_space(p), bytes = f->rsi * sizeof(*items);
    uint64_t hz = timer_frequency(), timeout = ~0ULL;
    if (f->rax == 271) {
        if (f->r10) return -ECHOS_ENOSYS; /* signal masks */
        if (f->rdx) {
            struct { int64_t sec, nsec; } ts;
            if (!copy_from_user(space, f->rdx, &ts, sizeof(ts))) return -ECHOS_EFAULT;
            if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= 1000000000) return -ECHOS_EINVAL;
            if ((uint64_t)ts.sec < ~0ULL / hz)
                timeout = ts.sec * hz + (ts.nsec * hz + 999999999) / 1000000000;
        }
    } else if ((int32_t)f->rdx >= 0) {
        timeout = ((uint32_t)f->rdx * hz + 999) / 1000;
    }
    if (bytes && !copy_from_user(space, f->rdi, items, bytes)) return -ECHOS_EFAULT;
    uint64_t start = timer_ticks();
    for (;;) {
        int ready = 0;
        for (unsigned i = 0; i < f->rsi; i++) {
            struct poll_item *item = &items[i];
            item->returned = 0;
            if (item->fd < 0) continue;
            struct file_descriptor *fd = fd_lookup(process_fd_table(p), item->fd);
            uint16_t mask = fd_ready_events(fd);
            item->returned = mask & (item->events | 0x38);
            if (item->returned) ready++;
        }
        if (ready || timer_ticks() - start >= timeout) {
            if (bytes && !copy_to_user(space, f->rdi, items, bytes)) return -ECHOS_EFAULT;
            return ready;
        }
        if (process_group_exiting(p) || signal_interrupts_syscall(p)) return -ECHOS_EINTR;
        thread_sleep_ticks(1);
    }
}

static int64_t linux_special(struct process *p, struct interrupt_frame *f) {
    uint64_t space = process_space(p);
    switch (f->rax) {
        case 2: case 257: { /* open / openat */
            bool at = f->rax == 257;
            if (at && (int32_t)f->rdi != -100) return -ECHOS_ENOSYS;
            uint64_t flags = at ? f->rdx : f->rsi;
            int64_t fd = sys_open(space, p, at ? f->rsi : f->rdi,
                                  flags & ~(uint64_t)FD_CLOEXEC);
            if (fd >= 0 && (flags & FD_CLOEXEC))
                fd_lookup(process_fd_table(p), fd)->flags |= FD_CLOEXEC;
            return fd;
        }
        case 5: return linux_stat(p, f);
        case 9: return linux_mmap(p, f);
        case 10: return linux_protect(p, f->rdi, f->rsi, f->rdx);
        case 12: return process_brk(p, f->rdi);
        case 17: return linux_pread(p, f);
        case 20: return linux_writev(p, f);
        case 56: { /* glibc pthread_create via legacy x86-64 clone */
            const uint64_t pthread_flags = 0x3d0f00;
            if (f->rdi != pthread_flags) return -ECHOS_ENOSYS;
            if (!f->rsi || f->rsi >= USER_SPACE_LIMIT ||
                f->r8 >= USER_SPACE_LIMIT || (f->rsi & 15) ||
                (f->rdx & 3) || (f->r10 & 3)) return -ECHOS_EINVAL;
            if (!user_prepare_write(space, f->rdx, 4) ||
                !user_prepare_write(space, f->r10, 4) ||
                !user_prepare_read(space, f->rsi, 16)) return -ECHOS_EFAULT;
            struct user_regs regs = saved_regs(f);
            regs.rax = 0;
            regs.rsp = f->rsi;
            return process_clone_worker(p, &regs, f->r8,
                                        (uint32_t *)(uintptr_t)f->rdx, f->r10);
        }
        case 7: case 271: return linux_poll(p, f);
        case 46: return linux_sendmsg(p, f);
        case 47: return linux_recvmsg(p, f);
        case 54: { /* setsockopt(SOL_SOCKET, SO_PASSCRED) */
            struct file_descriptor *fd = fd_lookup(process_fd_table(p), f->rdi);
            if (!fd || fd->kind != FD_PACKET) return -ECHOS_EBADF;
            if (f->rsi != 1 || f->rdx != 16 || f->r8 != 4) return -ECHOS_ENOSYS;
            int option;
            if (!copy_from_user(space, f->r10, &option, sizeof(option))) return -ECHOS_EFAULT;
            fd_packet_credentials(fd, option != 0);
            return 0;
        }
        case 53: { /* socketpair(AF_UNIX, SOCK_STREAM or SOCK_SEQPACKET) */
            uint64_t type = f->rsi & ~((uint64_t)FD_NONBLOCK | FD_CLOEXEC);
            if (f->rdi != 1 || f->rdx || (type != 1 && type != 5))
                return -ECHOS_ENOSYS;
            int pair[2];
            int error = fd_socketpair(process_fd_table(p), pair, f->rsi, type == 1);
            if (error) return error;
            if (copy_to_user(space, f->r10, pair, sizeof(pair))) return 0;
            fd_close(process_fd_table(p), pair[0]);
            fd_close(process_fd_table(p), pair[1]);
            return -ECHOS_EFAULT;
        }
        case 72: { /* fcntl descriptor flags */
            struct file_descriptor *fd = fd_lookup(process_fd_table(p), f->rdi);
            if (!fd) return -ECHOS_EBADF;
            if (fd->kind == FD_PIPE_READ || fd->kind == FD_PIPE_WRITE) {
                if (f->rsi == 3)
                    return (fd->flags & FD_NONBLOCK) | (fd->kind == FD_PIPE_WRITE ? O_WRONLY : O_RDONLY);
                if (f->rsi == 4) {
                    if (f->rdx & ~(uint64_t)(FD_NONBLOCK | O_ACCMODE)) return -ECHOS_EINVAL;
                    fd->flags = (fd->flags & ~FD_NONBLOCK) | (f->rdx & FD_NONBLOCK);
                    return 0;
                }
            }
            if (fd->kind == FD_PACKET && (f->rsi == 3 || f->rsi == 4))
                return fd_packet_flags(fd, f->rsi == 4, f->rdx);
            if (f->rsi == 1) return (fd->flags & FD_CLOEXEC) != 0;
            if (f->rsi != 2 || f->rdx > 1) return -ECHOS_ENOSYS;
            fd->flags = (fd->flags & ~FD_CLOEXEC) | (f->rdx ? FD_CLOEXEC : 0);
            return 0;
        }
        case 22: return sys_pipe(space, p, f->rdi, 0);
        case 293:
            if (f->rsi & ~(uint64_t)(FD_CLOEXEC | FD_NONBLOCK)) return -ECHOS_EINVAL;
            return sys_pipe(space, p, f->rdi, f->rsi);
        case 89: return linux_readlink(p, f);
        case 102: case 104: case 107: case 108: return GNU_USER_ID;
        case 186: return process_tid(p);
        case 218:
            thread_current()->clear_tid = f->rdi;
            return process_tid(p);
        case 158: { /* arch_prctl */
            struct thread *thread = thread_current();
            if (f->rdi == 0x1002) {
                if (f->rsi >= USER_SPACE_LIMIT) return -ECHOS_EPERM;
                thread->fs_base = f->rsi;
                gdt_set_fs_base(f->rsi);
                return 0;
            }
            if (f->rdi == 0x1003)
                return copy_to_user(space, f->rsi, &thread->fs_base, 8)
                           ? 0 : -ECHOS_EFAULT;
            return -ECHOS_EINVAL;
        }
        case 202: { /* process-local futexes, no timeouts or PI */
            if (f->rdi & 3) return -ECHOS_EINVAL;
            uint32_t word;
            if (!copy_from_user(space, f->rdi, &word, sizeof(word)))
                return -ECHOS_EFAULT;
            uint64_t op = f->rsi & ~128ULL;
            if (op == 1) return process_futex_wake(p, f->rdi, f->rdx);
            if (op != 0 && op != 9 && op != (9 | 256)) return -ECHOS_ENOSYS;
            if (word != (uint32_t)f->rdx) return -ECHOS_EAGAIN;
            if (f->r10 || (op && (uint32_t)f->r9 != 0xffffffffu) ||
                !process_has_workers(p)) return -ECHOS_ENOSYS;
            struct thread *self = thread_current();
            self->futex_addr = f->rdi;
            scheduler_block((uint64_t)(uintptr_t)&self->futex_addr);
            self->futex_addr = 0;
            return 0;
        }
        case 302: { /* prlimit64 on the calling process */
            if (f->rdi || f->rdx) return -ECHOS_ENOSYS;
            uint64_t value;
            switch (f->rsi) {
                case 3: value = process_stack_size(p); break;
                case 7: value = ECHOS_FD_MAX; break;
                case 9: value = VMA_LIMIT - VMA_BASE; break;
                default: return -ECHOS_ENOSYS;
            }
            uint64_t limits[] = {value, value};
            return copy_to_user(space, f->r10, limits, sizeof(limits))
                       ? 0 : -ECHOS_EFAULT;
        }
        case 318: /* getrandom may return a short read */
            if (f->rdx & ~3ULL) return -ECHOS_EINVAL;
            return f->rsi ? random_bytes(space, f->rdi, f->rsi > 64 ? 64 : f->rsi) : 0;
        default: return -ECHOS_ENOSYS;
    }
}

/* Linux x86-64 SYSCALL numbers. Translate only compatible argument
 * layouts. Unknown calls must never fall through to the native table. */
static int linux_number(struct interrupt_frame *frame) {
    switch (frame->rax) {
        case 0: return SYS_READ;
        case 1: return SYS_WRITE;
        case 3: return SYS_CLOSE;
        case 11: return SYS_MUNMAP;
        case 24: return SYS_YIELD;
        case 35: return SYS_NANOSLEEP;
        case 39: return SYS_GETPID;
        case 60: case 231: return SYS_EXIT;
        case 110: return SYS_GETPPID;
        case 228:
            if (frame->rdi != 1) return -1;
            frame->rdi = ECHOS_CLOCK_MONOTONIC;
            return SYS_CLOCKGETTIME;
        default: return -1;
    }
}

void syscall_dispatch(struct interrupt_frame *frame) {
    /*
     * Both syscall paths use a ring 3 interrupt frame. A frame claiming CPL 0
     * means the kernel called itself through the user ABI, which would skip
     * every check below, so refuse to guess what was intended.
     */
    if ((frame->cs & 3) == 0) {
        panic("syscall entered from kernel mode");
    }

    struct thread *self = thread_current();
    if (self == NULL || self->space == 0) {
        panic("syscall from a thread without an address space");
    }
    /*
     * The pointer checks validate against `self->space` and the copies then
     * happen through whatever CR3 holds. Those must be the same space, or a
     * validated pointer could name a different frame by the time it is read.
     */
    if (self->space != vmm_current_space()) {
        panic("syscall: the thread's space is not the loaded CR3");
    }

    struct process *process = process_current();
    if (process == NULL) {
        panic("syscall from a thread that is not a process");
    }

    uint64_t space = self->space;
    const char *name = process_name(process);
    int64_t result = -ECHOS_ENOSYS;

    syscalls++;

    uint64_t number = frame->rax;
    if (process_has_workers(process)) {
        /* Native exec/fork and blocking device paths assume exclusive
         * ownership of the process and its bounce buffer. */
        bool refused = frame->error != 1 && number != SYS_EXIT;
        if (frame->error == 1 && (number == 0 || number == 1 || number == 20)) {
            struct file_descriptor *fd = fd_lookup(process_fd_table(process), frame->rdi);
            if (fd && fd->kind != FD_FILE && fd->kind != FD_CONSOLE_OUT &&
                fd->kind != FD_PIPE_WRITE && fd->kind != FD_PIPE_READ && fd->kind != FD_PACKET) refused = true;
        }
        if (refused) {
            frame->rax = -ECHOS_ENOSYS;
            signal_deliver_pending(frame);
            return;
        }
        if (frame->error == 1 && number == 60 && self != process_thread(process)) {
            thread_exit();
            return;
        }
    }
    if (frame->error == 1) {
        int translated = linux_number(frame);
        if (translated < 0) {
            frame->rax = linux_special(process, frame);
            signal_deliver_pending(frame);
            return;
        }
        number = (uint64_t)translated;
    }
    switch (number) {
        case SYS_EXIT:
            syscall_exits++;
            /*
             * The elapsed tick count is what shows the process really lived in
             * ring 3 across several timer ticks rather than finishing inside
             * one time slice.
             */
            process_exit(process, frame->rdi);
            kprintf("User exit   : thread \"%s\" exited with code %llu after "
                    "%llu ticks\n",
                    name, frame->rdi, process_elapsed_ticks(process));
            /*
             * Never returns: the thread is dead and its frame is abandoned on
             * a stack that is freed once another thread reaps it. The address
             * space goes with process_release(), from the reap path.
             */
            thread_exit();
            return;

        case SYS_WRITE:
            result = sys_write(space, process, frame->rdi, frame->rsi,
                               frame->rdx);
            if (result < 0) {
                syscall_rejects++;
                kprintf("Syscall     : thread \"%s\" write: fd %llu, buffer %p, "
                        "%llu bytes refused (%lld)\n",
                        name, frame->rdi, (void *)(uintptr_t)frame->rsi,
                        frame->rdx, (long long)result);
            } else {
                syscall_writes++;
            }
            break;

        case SYS_READ:
            result = sys_read(space, process, frame->rdi, frame->rsi,
                              frame->rdx);
            if (result < 0) {
                syscall_rejects++;
                kprintf("Syscall     : thread \"%s\" read: fd %llu, buffer %p, "
                        "%llu bytes refused (%lld)\n",
                        name, frame->rdi, (void *)(uintptr_t)frame->rsi,
                        frame->rdx, (long long)result);
            } else {
                syscall_reads++;
            }
            break;

        case SYS_OPEN:
            result = sys_open(space, process, frame->rdi, frame->rsi);
            if (result < 0) {
                syscall_rejects++;
                kprintf("Syscall     : thread \"%s\" open: path %p, flags %llu "
                        "refused (%lld)\n",
                        name, (void *)(uintptr_t)frame->rdi, frame->rsi,
                        (long long)result);
            } else {
                syscall_opens++;
            }
            break;

        case SYS_CLOSE:
            result = sys_close(process, frame->rdi);
            if (result < 0) {
                syscall_rejects++;
                kprintf("Syscall     : thread \"%s\" close: fd %llu refused "
                        "(%lld)\n",
                        name, frame->rdi, (long long)result);
            } else {
                syscall_closes++;
            }
            break;

        case SYS_GETTICKS:
            syscall_getticks++;
            result = (int64_t)timer_ticks();
            break;

        case SYS_GETPID:
            syscall_getpid++;
            result = (int64_t)process_pid(process);
            break;

        case SYS_FORK:
            result = sys_fork(process, frame);
            break;

        case SYS_EXEC:
            result = sys_exec(space, process, frame->rdi, frame->rsi);
            break;

        case SYS_WAIT:
            result = sys_wait(space, process, (int64_t)frame->rdi, frame->rsi,
                              frame->rdx);
            if (result < 0) {
                syscall_rejects++;
            }
            break;

        case SYS_SLEEP: {
            uint64_t ticks = frame->rdi;
            if (ticks > SYS_SLEEP_MAX) {
                result = -ECHOS_EINVAL;
                syscall_rejects++;
                break;
            }
            syscall_sleeps++;
            result = 0;
            if (ticks != 0) {
                process_mark_blocked(process);
                thread_sleep_ticks(ticks);
                process_mark_running(process);
                if (signal_interrupts_syscall(process)) {
                    result = -ECHOS_EINTR;
                }
            }
            break;
        }

        case SYS_YIELD:
            thread_yield();
            result = 0;
            break;

        case SYS_PIPE:
            result = sys_pipe(space, process, frame->rdi, 0);
            if (result < 0) {
                syscall_rejects++;
            }
            break;

        case SYS_GETINFO:
            result = sys_getinfo(space, frame->rdi, frame->rsi);
            if (result < 0) {
                syscall_rejects++;
            }
            break;

        case SYS_GETPPID:
            result = (int64_t)process_ppid(process);
            break;

        case SYS_OPENDIR:
            result = sys_opendir(space, process, frame->rdi);
            if (result < 0) {
                syscall_rejects++;
            }
            break;

        case SYS_READDIR:
            result = sys_readdir(space, process, frame->rdi, frame->rsi);
            if (result < 0) {
                syscall_rejects++;
            }
            break;

        case SYS_MEMINFO:
            result = sys_meminfo(space, frame->rdi);
            if (result < 0) {
                syscall_rejects++;
            }
            break;

        case SYS_CLEAR:
            console_clear();
            result = 0;
            break;

        case SYS_MMAP:
            result = sys_mmap(process, frame->rdi, frame->rsi, frame->rdx,
                              frame->r10);
            break;

        case SYS_MUNMAP:
            result = sys_munmap(process, frame->rdi, frame->rsi);
            break;

        case SYS_MPROTECT:
            result = sys_mprotect(process, frame->rdi, frame->rsi, frame->rdx);
            break;

        case SYS_MEMSTATS:
            result = sys_memstats(space, frame->rdi);
            break;

        case SYS_UNAME:
            result = sys_uname(space, frame->rdi);
            break;

        case SYS_CLOCKGETTIME:
            result = sys_clock_gettime(space, frame->rdi, frame->rsi);
            break;

        case SYS_NANOSLEEP:
            result = sys_nanosleep(space, process, frame->rdi);
            break;

        case SYS_GETPGRP:
            result = sys_getpgrp(process);
            break;

        case SYS_SETPGID:
            result = sys_setpgid(process, frame->rdi, frame->rsi);
            break;

        case SYS_GETPRIO:
            result = sys_getprio(process);
            break;

        case SYS_SETPRIO:
            result = sys_setprio(process, frame->rdi);
            break;

        case SYS_SCHEDSTAT:
            result = sys_schedstat(space, process, frame->rdi);
            break;

        case SYS_FSTAT:
            result = sys_fstat(space, process, frame->rdi, frame->rsi);
            break;

        case SYS_STAT:
            result = sys_stat(space, frame->rdi, frame->rsi);
            break;

        case SYS_DUP2:
            result = fd_dup2(process_fd_table(process), (int64_t)frame->rdi,
                             (int64_t)frame->rsi);
            if (result < 0) {
                syscall_rejects++;
            }
            break;

        case SYS_MKDIR:
            result = sys_mkdir(space, frame->rdi);
            if (result < 0) {
                syscall_rejects++;
            }
            break;

        case SYS_UNLINK:
            result = sys_unlink(space, frame->rdi);
            if (result < 0) {
                syscall_rejects++;
            }
            break;

        case SYS_RMDIR:
            result = sys_rmdir(space, frame->rdi);
            if (result < 0) {
                syscall_rejects++;
            }
            break;

        case SYS_RENAME:
            result = sys_rename(space, frame->rdi, frame->rsi);
            if (result < 0) {
                syscall_rejects++;
            }
            break;

        case SYS_SYNC:
            result = vfs_sync_all();
            break;

        /* ---- Milestone 18: signals, sessions and the terminal ---------- */

        case SYS_KILL:
            result = sys_kill(process, frame->rdi, frame->rsi);
            if (result < 0) {
                syscall_rejects++;
            }
            break;

        case SYS_SIGACTION:
            result = sys_sigaction(space, process, frame->rdi, frame->rsi,
                                   frame->rdx);
            if (result < 0) {
                syscall_rejects++;
            }
            break;

        case SYS_SIGPROCMASK:
            result = sys_sigprocmask(space, process, frame->rdi, frame->rsi,
                                     frame->rdx);
            if (result < 0) {
                syscall_rejects++;
            }
            break;

        case SYS_SIGPENDING:
            result = sys_sigpending(space, process, frame->rdi);
            if (result < 0) {
                syscall_rejects++;
            }
            break;

        case SYS_SIGSUSPEND:
            result = sys_sigsuspend(space, process, frame->rdi);
            break;

        case SYS_SIGRETURN:
            /*
             * On success the frame has been rewritten to the restored user
             * context, including rax; writing `result` into rax afterwards
             * would destroy it, which is why this case returns directly.
             */
            result = signal_return(process, frame);
            if (result == 0) {
                return;
            }
            syscall_rejects++;
            break;

        case SYS_SETSID:
            result = process_setsid(process);
            if (result < 0) {
                syscall_rejects++;
            }
            break;

        case SYS_GETSID:
            result = process_getsid(process, (int64_t)frame->rdi);
            if (result < 0) {
                syscall_rejects++;
            }
            break;

        case SYS_TCGETATTR:
            result = sys_tcgetattr(space, frame->rdi, frame->rsi);
            if (result < 0) {
                syscall_rejects++;
            }
            break;

        case SYS_TCSETATTR:
            result = sys_tcsetattr(space, frame->rdi, frame->rsi, frame->rdx);
            if (result < 0) {
                syscall_rejects++;
            }
            break;

        case SYS_TCGETPGRP:
            result = sys_tcgetpgrp(frame->rdi);
            if (result < 0) {
                syscall_rejects++;
            }
            break;

        case SYS_TCSETPGRP:
            result = sys_tcsetpgrp(process, frame->rdi, frame->rsi);
            if (result < 0) {
                syscall_rejects++;
            }
            break;

        case SYS_NETINFO: {
            if (!user_range(space, frame->rdi, sizeof(struct echos_netinfo))) {
                result = -ECHOS_EFAULT;
                break;
            }
            struct echos_netinfo info;
            for (uint64_t i = 0; i < sizeof(info); i++) {
                ((uint8_t *)&info)[i] = 0;
            }
            const struct net_config *cfg = net_get_config();
            const struct net_stats *st = net_get_stats();
            info.ip = cfg->ip;
            info.netmask = cfg->netmask;
            info.gateway = cfg->gateway;
            info.dns = cfg->dns;
            for (int i = 0; i < ECHOS_NET_MAC_LEN; i++) info.mac[i] = cfg->mac[i];
            info.configured = cfg->configured ? 1 : 0;
            info.link_up = net_link_up() ? 1 : 0;
            info.device_up = nic != NULL;
            info.driver = nic ? nic->kind : ECHOS_NIC_NONE;
            info.rx_packets = st->rx_packets;
            info.tx_packets = st->tx_packets;
            info.tx_dropped = st->tx_dropped;
            info.arp_requests = st->arp_requests_sent;
            info.arp_cache_hits = st->arp_cache_hits;
            info.icmp_replies_received = st->icmp_echo_received;
            info.udp_received = st->udp_received;
            info.tcp_segments = st->tcp_segments;
            info.checksum_errors = st->checksum_errors;
            info.dhcp_offers = st->dhcp_offers;
            info.dhcp_acks = st->dhcp_acks;
            info.dns_answers = st->dns_answers;
            result = copy_to_user(space, frame->rdi, &info, sizeof(info))
                         ? 0
                         : -ECHOS_EFAULT;
            break;
        }

        case SYS_NETPING: {
            uint32_t target = (uint32_t)frame->rdi;
            uint64_t count = frame->rsi;
            if (count == 0 || count > 10) {
                result = -ECHOS_EINVAL;
                break;
            }
            if (!user_range(space, frame->rdx, sizeof(struct echos_netping))) {
                result = -ECHOS_EFAULT;
                break;
            }
            if (!net_ready()) {
                result = -ECHOS_ENODEV;
                break;
            }

            struct net_ping_result outcome;
            begin_net_wait();
            (void)net_ping(target, (uint16_t)count, 50, &outcome);
            end_net_wait();

            uint32_t hz = timer_frequency() ? timer_frequency() : 100;
            struct echos_netping report;
            report.sent = outcome.sent;
            report.replies = outcome.replies;
            report.min_ms = (outcome.min_ticks * 1000u) / hz;
            report.max_ms = (outcome.max_ticks * 1000u) / hz;
            report.avg_ms = outcome.replies
                                ? (outcome.total_ticks * 1000u) / (outcome.replies * hz)
                                : 0;
            report.padding = 0;
            result = copy_to_user(space, frame->rdx, &report, sizeof(report))
                         ? (int64_t)report.replies
                         : -ECHOS_EFAULT;
            break;
        }

        case SYS_RANDOM:
            result = random_bytes(space, frame->rdi, frame->rsi);
            break;
        case SYS_RTC:
            result = rtc_seconds();
            break;
        case SYS_TCP:
            result = stream_io(process, frame->rdi, frame->rsi, frame->rdx);
            break;
        case SYS_POLL:
            result = poll_events(process, frame->rdi, frame->rsi, frame->rdx);
            break;
        case SYS_HTTPGET: {
            /* The network stack has one TCP endpoint. Keep the buffers off
             * the kernel stack and guard them across timer preemption. */
            static struct net_tcp_conn conn;
            static char response[ECHOS_HTTP_LIMIT];
            struct echos_http_request req;
            if (http_busy || stream_owner) { result = -ECHOS_EAGAIN; break; }
            if (!net_ready()) { result = -ECHOS_ENODEV; break; }
            if (!copy_from_user(space, frame->rdi, &req, sizeof(req)) ||
                !user_range(space, frame->rsi, sizeof(response))) {
                result = -ECHOS_EFAULT;
                break;
            }
            req.host[sizeof(req.host)-1] = req.path[sizeof(req.path)-1] = 0;
            const char *parts[] = {"GET ", req.path, " HTTP/1.0\r\nHost: ",
                                   req.host, "\r\nConnection: close\r\n\r\n"};
            char request[896];
            int len = 0;
            bool valid = req.ip && req.host[0] && req.path[0] == '/';
            for (int i = 0; i < 5; i++) {
                for (const char *p = parts[i]; *p; p++) {
                    if ((i & 1) && (*p < 33 || *p > 126)) valid = false;
                    request[len++] = *p;
                }
            }
            if (!valid) { result = -ECHOS_EINVAL; break; }
            http_busy = true;
            begin_net_wait();
            int total = 0;
            if (net_tcp_connect(&conn, req.ip, 80, 100)) {
                if (net_tcp_send(&conn, request, len, 100) == len) {
                    uint64_t deadline = timer_ticks() + 500;
                    while (total < ECHOS_HTTP_LIMIT && timer_ticks() < deadline) {
                        int got = net_tcp_recv(&conn, response + total,
                                               ECHOS_HTTP_LIMIT - total, 150);
                        if (got <= 0) break;
                        total += got;
                    }
                }
                net_tcp_close(&conn, 20);
            }
            end_net_wait();
            result = !total ? -ECHOS_EAGAIN :
                copy_to_user(space, frame->rsi, response, total) ? total : -ECHOS_EFAULT;
            http_busy = false;
            break;
        }

        case SYS_NETDNS: {
            if (!user_range(space, frame->rsi, sizeof(uint32_t))) {
                result = -ECHOS_EFAULT;
                break;
            }
            char name[ECHOS_NETDNS_NAME_MAX];
            uint64_t length = 0;
            bool terminated = false;
            while (length < sizeof(name)) {
                char c;
                if (!copy_from_user(space, frame->rdi + length, &c, 1)) {
                    result = -ECHOS_EFAULT;
                    break;
                }
                name[length++] = c;
                if (c == '\0') {
                    terminated = true;
                    break;
                }
            }
            if (!terminated || length < 2) {
                result = -ECHOS_ENAMETOOLONG;
                break;
            }
            if (!net_ready() || net_get_config()->dns == 0) {
                result = -ECHOS_ENODEV;
                break;
            }

            uint32_t resolved = 0;
            begin_net_wait();
            bool found = net_dns_lookup(name, &resolved, 100);
            end_net_wait();

            if (!found) {
                result = -ECHOS_EAGAIN;
                break;
            }
            result = copy_to_user(space, frame->rsi, &resolved, sizeof(resolved))
                         ? 0
                         : -ECHOS_EFAULT;
            break;
        }

        case SYS_NETUDP: {
            uint64_t port = frame->rdi;
            uint64_t length = frame->rdx;
            if (port == 0 || port > 65535 || length == 0 ||
                length > ECHOS_NETUDP_MAX) {
                result = -ECHOS_EINVAL;
                break;
            }
            if (!user_range(space, frame->rsi, length)) {
                result = -ECHOS_EFAULT;
                break;
            }
            if (!net_ready()) {
                result = -ECHOS_ENODEV;
                break;
            }
            uint32_t gateway = net_get_config()->gateway;
            if (gateway == 0) {
                result = -ECHOS_ENODEV;
                break;
            }

            uint8_t request[ECHOS_NETUDP_MAX];
            uint8_t reply[ECHOS_NETUDP_MAX];
            if (!copy_from_user(space, frame->rsi, request, length)) {
                result = -ECHOS_EFAULT;
                break;
            }

            uint64_t reply_length = 0;
            begin_net_wait();
            bool exchanged = net_udp_exchange(gateway, (uint16_t)port, 47001,
                                              request, length, reply,
                                              sizeof(reply), &reply_length, 100);
            end_net_wait();

            if (!exchanged) {
                result = -ECHOS_EAGAIN;
                break;
            }
            if (reply_length > length) reply_length = length;
            result = copy_to_user(space, frame->rsi, reply, reply_length)
                         ? (int64_t)reply_length
                         : -ECHOS_EFAULT;
            break;
        }

        case SYS_PCILIST:
            pci_print_devices();
            result = 0;
            break;

        /* ---- Milestone 20: user-space graphics ------------------------ */

        case SYS_SCREENINFO: {
            if (!user_range(space, frame->rdi, sizeof(struct echos_screeninfo))) {
                result = -ECHOS_EFAULT;
                break;
            }
            struct echos_screeninfo info;
            if (!gfxipc_screen_info(&info)) {
                result = -ECHOS_ENODEV;
                break;
            }
            result = copy_to_user(space, frame->rdi, &info, sizeof(info))
                         ? 0
                         : -ECHOS_EFAULT;
            break;
        }

        case SYS_SCREENMAP:
            /* Refused for any process but the graphics server. */
            result = gfxipc_screen_map(process);
            if (result < 0) {
                syscall_rejects++;
            }
            break;

        case SYS_INPUTPOLL: {
            if (!user_range(space, frame->rdi, sizeof(struct echos_input_event))) {
                result = -ECHOS_EFAULT;
                break;
            }
            struct echos_input_event event;
            int64_t polled = gfxipc_input_poll(&event);
            if (polled != 1) {
                /* 0: no event this time; anything else is -errno. */
                result = polled;
                break;
            }
            result = copy_to_user(space, frame->rdi, &event, sizeof(event))
                         ? 1
                         : -ECHOS_EFAULT;
            break;
        }

        case SYS_INPUTWAIT: {
            if (!user_range(space, frame->rdi, sizeof(struct echos_input_event))) {
                result = -ECHOS_EFAULT;
                break;
            }
            uint64_t timeout = frame->rsi;
            if (timeout > SYS_SLEEP_MAX) {
                result = -ECHOS_EINVAL;
                syscall_rejects++;
                break;
            }
            struct echos_input_event event;
            int64_t waited = gfxipc_input_wait(&event, timeout);
            if (waited != 1) {
                /* 0: the deadline passed or a message is queued for this
                 * process; negative is -errno (a signal ended the wait). */
                result = waited;
                break;
            }
            result = copy_to_user(space, frame->rdi, &event, sizeof(event))
                         ? 1
                         : -ECHOS_EFAULT;
            break;
        }

        case SYS_GPUAVAILABLE:
            result = gfxipc_gpu_available() ? 1 : 0;
            break;

        case SYS_GPUPRESENT: {
            uint32_t gx = (uint32_t)frame->rdi;
            uint32_t gy = (uint32_t)frame->rsi;
            uint32_t gw = (uint32_t)frame->rdx;
            uint32_t gh = (uint32_t)frame->r10;
            if (gw == 0 && gh == 0) {
                result = gfxipc_gpu_present();
            } else {
                result = gfxipc_gpu_present_region(gx, gy, gw, gh);
            }
            break;
        }

        case SYS_SHMCREATE: {
            uint64_t length = frame->rsi;
            char name[ECHOS_SHM_NAME_MAX];
            uint64_t copied = 0;
            bool terminated = false;
            while (copied < sizeof(name)) {
                char c;
                if (!copy_from_user(space, frame->rdi + copied, &c, 1)) {
                    break;
                }
                name[copied++] = c;
                if (c == '\0') {
                    terminated = true;
                    break;
                }
            }
            if (!terminated) {
                result = -ECHOS_ENAMETOOLONG;
                break;
            }
            result = gfxipc_shm_create(process, name, length);
            if (result < 0) {
                syscall_rejects++;
            }
            break;
        }

        case SYS_SHM_ATTACH: {
            if (!user_range(space, frame->rsi, sizeof(uint64_t))) {
                result = -ECHOS_EFAULT;
                break;
            }
            uint64_t address = 0;
            result = gfxipc_shm_attach(process, (uint32_t)frame->rdi, &address);
            if (result < 0) {
                syscall_rejects++;
                break;
            }
            result = copy_to_user(space, frame->rsi, &address, sizeof(address))
                         ? 0
                         : -ECHOS_EFAULT;
            break;
        }

        case SYS_MSGSEND: {
            uint64_t pid = frame->rdi;
            uint64_t length = frame->rdx;
            if (pid == 0 || pid > 0xFFFFFFFFULL || length == 0 ||
                length > ECHOS_MSG_DATA) {
                result = -ECHOS_EINVAL;
                break;
            }
            if (!user_range(space, frame->rsi, length)) {
                result = -ECHOS_EFAULT;
                break;
            }
            uint8_t payload[ECHOS_MSG_DATA];
            if (!copy_from_user(space, frame->rsi, payload, length)) {
                result = -ECHOS_EFAULT;
                break;
            }
            result = gfxipc_msg_send(process, (uint32_t)pid, payload, length);
            if (result < 0) {
                syscall_rejects++;
            }
            break;
        }

        case SYS_MSGRECV: {
            if (!user_range(space, frame->rdi, sizeof(struct echos_msg))) {
                result = -ECHOS_EFAULT;
                break;
            }
            struct echos_msg message;
            int64_t received = gfxipc_msg_recv(process, &message);
            if (received != 1) {
                result = received;
                break;
            }
            result = copy_to_user(space, frame->rdi, &message, sizeof(message))
                         ? 1
                         : -ECHOS_EFAULT;
            break;
        }

        case SYS_GFXSERVER:
            result = (int64_t)gfxipc_server();
            break;

        default:
            syscall_rejects++;
            kprintf("Syscall     : thread \"%s\" called unknown syscall %llu\n",
                    name, frame->rax);
            result = -ECHOS_ENOSYS;
            break;
    }

    frame->rax = (uint64_t)result;

    /*
     * The syscall boundary is where a pending signal is taken. It happens after
     * rax is written because the saved context must contain the result the
     * interrupted call produced; a handler that returns finds it there.
     * signal_deliver_pending() may stop this process (it returns when
     * continued) or kill it (it never returns).
     */
    signal_deliver_pending(frame);
}

/* ------------------------------------------------------------------------- */
/* Counters                                                                  */
/* ------------------------------------------------------------------------- */

uint64_t syscall_count(void) {
    return syscalls;
}

uint64_t syscall_write_count(void) {
    return syscall_writes;
}

uint64_t syscall_read_count(void) {
    return syscall_reads;
}

uint64_t syscall_open_count(void) {
    return syscall_opens;
}

uint64_t syscall_close_count(void) {
    return syscall_closes;
}

uint64_t syscall_exit_count(void) {
    return syscall_exits;
}

uint64_t syscall_getpid_count(void) {
    return syscall_getpid;
}

uint64_t syscall_getticks_count(void) {
    return syscall_getticks;
}

uint64_t syscall_reject_count(void) {
    return syscall_rejects;
}
