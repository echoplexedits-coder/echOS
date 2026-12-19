/*
 * EchOS — per-process file descriptor table.
 *
 * Small, static and deliberately boring: a fixed array of slots in the process
 * slot, a lowest-free-slot allocator, and a read path that forwards to the
 * VFS, to a pipe, or to the console input queue.
 *
 * Ownership is explicit. A file descriptor owns a VFS node (immutable, so
 * copying it is free); a pipe descriptor owns one reference to a pipe end,
 * which fork() duplicates and close() drops exactly once. The process reap
 * path calls fd_table_reset(), so a process that exits, faults or fails to
 * start cannot leak a descriptor or a pipe reference.
 */

#include <echos/fd.h>
#include <echos/vfs.h>
#include <echos/abi.h>
#include <echos/pipe.h>
#include <echos/console_input.h>
#include <echos/process.h>
#include <echos/heap.h>
#include <echos/scheduler.h>
#include <echos/signal.h>
#include <echos/irq.h>
#include <echos/kprintf.h>
#include <echos/types.h>
#include <echos/abi.h>

/*
 * Files open across every process. It exists so the boot test can prove that a
 * process which exited, faulted or was refused mid-load never leaves a
 * descriptor behind: the number must return to zero after every run.
 */
static uint64_t open_files;
/* A pair owns two receive queues. References include dup, fork and
 * sleeping operations. The caller holds interrupts disabled. */
#define PACKET_DEPTH 4
struct packet_end {
    unsigned refs, head, count;
    uint32_t status;
    bool passcred, stream;
    unsigned offset;
    struct packet_end *peer;
    struct packet_pair *pair;
    struct {
        uint32_t length, pid;
        unsigned char bytes[SYS_IO_MAX];
    } packets[PACKET_DEPTH];
};

struct packet_pair {
    struct packet_end ends[2];
};

static void packet_drop(struct packet_end *end) {
    if (--end->refs) return;
    scheduler_wake_all((uintptr_t)end);
    scheduler_wake_all((uintptr_t)end->peer);
    if (!end->peer->refs) kfree(end->pair);
}

static int64_t packet_io(struct packet_end *end, void *buffer, size_t length,
                         bool send, uint32_t *sender) {
    struct packet_end *queue = send ? end->peer : end;
    unsigned char *data = buffer;
    if (length > SYS_IO_MAX) return -ECHOS_EINVAL;
    if (!length && end->stream) return 0;
    while (send ? queue->count == PACKET_DEPTH : queue->count == 0) {
        if (!end->peer->refs) return send ? -ECHOS_EPIPE : 0;
        if ((end->status & FD_NONBLOCK) || process_has_workers(process_current()))
            return -ECHOS_EAGAIN;
        if (signal_interrupts_syscall(process_current())) return -ECHOS_EINTR;
        scheduler_block((uintptr_t)queue);
    }
    if (send && !queue->refs) return -ECHOS_EPIPE;
    unsigned index = queue->head;
    if (send) {
        index = (index + queue->count++) % PACKET_DEPTH;
        queue->packets[index].length = length;
        queue->packets[index].pid = process_pid(process_current());
        for (size_t i = 0; i < length; i++) queue->packets[index].bytes[i] = data[i];
    } else {
        if (sender) *sender = queue->packets[index].pid;
        size_t available = queue->packets[index].length - queue->offset;
        if (length > available) length = available;
        for (size_t i = 0; i < length; i++) data[i] = queue->packets[index].bytes[queue->offset + i];
        queue->offset += length;
        if (!queue->stream || queue->offset == queue->packets[index].length) {
            queue->head = (index + 1) % PACKET_DEPTH;
            queue->count--;
            queue->offset = 0;
        }
    }
    scheduler_wake_all((uintptr_t)queue);
    return length;
}

bool fd_packet_credentials(struct file_descriptor *fd, int setting) {
    if (setting >= 0) fd->packet->passcred = setting != 0;
    return fd->packet->passcred;
}

int64_t fd_packet_receive(struct file_descriptor *fd, void *buffer,
                          size_t length, uint32_t *sender) {
    return packet_io(fd->packet, buffer, length, false, sender);
}

bool fd_packet_is_stream(const struct file_descriptor *fd) {
    return fd->packet->stream;
}

int fd_socketpair(struct fd_table *table, int *fds, uint32_t flags, bool stream) {
    unsigned count = 0;
    for (int i = 0; i < ECHOS_FD_MAX && count < 2; i++)
        if (table->entries[i].kind == FD_UNUSED) fds[count++] = i;
    if (count < 2) return -ECHOS_ENOMEM;
    struct packet_pair *pair = kcalloc(1, sizeof(*pair));
    if (!pair) return -ECHOS_ENOMEM;
    for (unsigned i = 0; i < 2; i++) {
        struct packet_end *end = &pair->ends[i];
        end->refs = 1;
        end->stream = stream;
        end->pair = pair;
        end->peer = &pair->ends[1 - i];
        end->status = O_RDWR | (flags & FD_NONBLOCK);
        table->entries[fds[i]] = (struct file_descriptor){
            .kind = FD_PACKET, .packet = end, .flags = flags & FD_CLOEXEC
        };
    }
    table->open_count += 2;
    return 0;
}

/* Linux POLLIN, POLLOUT, POLLERR, POLLHUP and POLLNVAL. */
uint16_t fd_ready_events(const struct file_descriptor *fd) {
    if (!fd) return 32;
    switch (fd->kind) {
        case FD_PIPE_READ:
            return (pipe_pending(fd->pipe) ? 1 : 0) | (pipe_has_writers(fd->pipe) ? 0 : 16);
        case FD_PIPE_WRITE:
            return !pipe_has_readers(fd->pipe) ? 8 :
                   pipe_pending(fd->pipe) < PIPE_CAPACITY ? 4 : 0;
        case FD_PACKET:
            return (fd->packet->count ? 1 : 0) |
                   (!fd->packet->peer->refs ? 16 :
                    fd->packet->peer->count < PACKET_DEPTH ? 4 : 0);
        case FD_FILE: return 5;
        case FD_CONSOLE_OUT: return 4;
        default: return 32;
    }
}

int fd_packet_flags(struct file_descriptor *fd, bool set, uint32_t flags) {
    if (!set) return fd->packet->status;
    if (flags & ~(FD_NONBLOCK | O_ACCMODE)) return -ECHOS_EINVAL;
    fd->packet->status = O_RDWR | (flags & FD_NONBLOCK);
    return 0;
}



void fd_table_init(struct fd_table *table) {
    if (table == NULL) {
        return;
    }
    for (uint64_t i = 0; i < ECHOS_FD_MAX; i++) {
        table->entries[i].kind = FD_UNUSED;
        table->entries[i].flags = 0;
        table->entries[i].offset = 0;
        table->entries[i].dir_index = 0;
        table->entries[i].pipe = NULL;
    }
    table->entries[ECHOS_FD_STDIN].kind = FD_CONSOLE_IN;
    table->entries[ECHOS_FD_STDOUT].kind = FD_CONSOLE_OUT;
    table->entries[ECHOS_FD_STDERR].kind = FD_CONSOLE_OUT;
    table->open_count = 3;
}

/*
 * Take the reference an entry that was just installed now owns. Every path
 * that puts a descriptor into a slot -- open, clone, dup2 -- calls this exactly
 * once, and every path that empties a slot calls fd_release_entry() exactly
 * once, which is the whole accounting rule of this file.
 */
static void fd_acquire_entry(struct file_descriptor *descriptor) {
    switch (descriptor->kind) {
        case FD_PACKET:
            descriptor->packet->refs++; break;
        case FD_FILE:
            open_files++;
            break;
        case FD_PIPE_READ:
            pipe_add_reader(descriptor->pipe);
            break;
        case FD_PIPE_WRITE:
            pipe_add_writer(descriptor->pipe);
            break;
        default:
            break;
    }
}

static void fd_release_entry(struct file_descriptor *descriptor) {
    switch (descriptor->kind) {
        case FD_PACKET:
            packet_drop(descriptor->packet); break;
        case FD_FILE:
            if (open_files != 0) {
                open_files--;
            }
            break;
        case FD_PIPE_READ:
            pipe_drop_reader(descriptor->pipe);
            break;
        case FD_PIPE_WRITE:
            pipe_drop_writer(descriptor->pipe);
            break;
        default:
            break;
    }
    descriptor->kind = FD_UNUSED;
    descriptor->offset = 0;
    descriptor->dir_index = 0;
    descriptor->pipe = NULL;
}

void fd_table_reset(struct fd_table *table) {
    if (table == NULL) {
        return;
    }
    for (uint64_t i = 0; i < ECHOS_FD_MAX; i++) {
        if (table->entries[i].kind != FD_UNUSED) {
            fd_release_entry(&table->entries[i]);
        }
    }
    fd_table_init(table);
}

void fd_table_clone(const struct fd_table *source,
                    struct fd_table *destination) {
    if (source == NULL || destination == NULL) {
        return;
    }
    for (uint64_t i = 0; i < ECHOS_FD_MAX; i++) {
        destination->entries[i] = source->entries[i];
        fd_acquire_entry(&destination->entries[i]);
    }
    destination->open_count = source->open_count;
}

uint64_t fd_total_open_files(void) {
    return open_files;
}

/* Lowest free slot, or -1. */
static int fd_alloc(struct fd_table *table) {
    for (uint64_t i = 0; i < ECHOS_FD_MAX; i++) {
        if (table->entries[i].kind == FD_UNUSED) {
            return (int)i;
        }
    }
    return -1;
}

int fd_open(struct fd_table *table, const struct vfs_node *node,
            uint32_t flags) {
    if (table == NULL || node == NULL) {
        return -ECHOS_EINVAL;
    }
    if (node->type != VFS_NODE_FILE) {
        return -ECHOS_EISDIR;
    }

    int slot = fd_alloc(table);
    if (slot < 0) {
        return -ECHOS_ENOMEM; /* descriptor table full */
    }
    struct file_descriptor *descriptor = &table->entries[slot];
    descriptor->kind = FD_FILE;
    descriptor->node = *node;
    descriptor->offset = 0;
    descriptor->dir_index = 0;
    descriptor->flags = flags;
    descriptor->pipe = NULL;
    table->open_count++;
    open_files++;
    return slot;
}

int fd_opendir(struct fd_table *table, const struct vfs_node *node) {
    if (table == NULL || node == NULL) {
        return -ECHOS_EINVAL;
    }
    if (node->type != VFS_NODE_DIRECTORY) {
        return -ECHOS_ENOTDIR;
    }

    int slot = fd_alloc(table);
    if (slot < 0) {
        return -ECHOS_ENOMEM;
    }
    struct file_descriptor *descriptor = &table->entries[slot];
    descriptor->kind = FD_DIRECTORY;
    descriptor->node = *node;
    descriptor->offset = 0;
    descriptor->dir_index = 0;
    descriptor->flags = 0;
    descriptor->pipe = NULL;
    table->open_count++;
    return slot;
}

int fd_pipe(struct fd_table *table, int *fds) {
    if (table == NULL || fds == NULL) {
        return -ECHOS_EINVAL;
    }

    int read_slot = fd_alloc(table);
    if (read_slot < 0) {
        return -ECHOS_ENOMEM;
    }
    int write_slot = -1;
    for (uint64_t i = 0; i < ECHOS_FD_MAX; i++) {
        if (table->entries[i].kind == FD_UNUSED && (int)i != read_slot) {
            write_slot = (int)i;
            break;
        }
    }
    if (write_slot < 0) {
        return -ECHOS_ENOMEM;
    }

    struct pipe *pipe = pipe_alloc();
    if (pipe == NULL) {
        return -ECHOS_ENOMEM;
    }
    pipe_add_reader(pipe);
    pipe_add_writer(pipe);

    struct file_descriptor *read_end = &table->entries[read_slot];
    read_end->kind = FD_PIPE_READ;
    read_end->offset = 0;
    read_end->dir_index = 0;
    read_end->flags = 0;
    read_end->pipe = pipe;

    struct file_descriptor *write_end = &table->entries[write_slot];
    write_end->kind = FD_PIPE_WRITE;
    write_end->offset = 0;
    write_end->dir_index = 0;
    write_end->flags = 0;
    write_end->pipe = pipe;

    table->open_count += 2;
    fds[0] = read_slot;
    fds[1] = write_slot;
    return 0;
}

struct file_descriptor *fd_lookup(struct fd_table *table, int64_t fd) {
    if (table == NULL || fd < 0 || fd >= ECHOS_FD_MAX) {
        return NULL;
    }
    struct file_descriptor *descriptor = &table->entries[fd];
    if (descriptor->kind == FD_UNUSED) {
        return NULL;
    }
    return descriptor;
}

int fd_dup2(struct fd_table *table, int64_t oldfd, int64_t newfd) {
    if (table == NULL || newfd < 0 || newfd >= ECHOS_FD_MAX) {
        return -ECHOS_EBADF;
    }
    struct file_descriptor *source = fd_lookup(table, oldfd);
    if (source == NULL) {
        return -ECHOS_EBADF;
    }
    if (oldfd == newfd) {
        return (int)newfd;
    }

    struct file_descriptor *target = &table->entries[newfd];
    /*
     * Take the new reference before releasing the old destination: the two
     * descriptors may name the same pipe, and dropping the destination first
     * would briefly release a reference the source still relies on. Both
     * descriptors have already been validated above, so nothing can fail after
     * this point and a refused dup2 never closes anything.
     */
    bool was_unused = (target->kind == FD_UNUSED);
    struct file_descriptor replaced = *target;
    *target = *source;
    target->flags &= ~FD_CLOEXEC;
    fd_acquire_entry(target);
    fd_release_entry(&replaced);
    if (was_unused) {
        table->open_count++;
    }
    return (int)newfd;
}

int fd_close(struct fd_table *table, int64_t fd) {
    struct file_descriptor *descriptor = fd_lookup(table, (int64_t)fd);
    if (descriptor == NULL) {
        return -ECHOS_EBADF;
    }
    fd_release_entry(descriptor);
    if (table->open_count != 0) {
        table->open_count--;
    }
    return 0;
}

static void flush_prompt(void);

int64_t fd_read(struct file_descriptor *descriptor, void *buffer,
                uint64_t length) {
    if (descriptor == NULL || buffer == NULL) {
        return -ECHOS_EBADF;
    }
    if (length == 0) {
        return 0; /* a zero-length read is a successful no-op */
    }

    switch (descriptor->kind) {
        case FD_PACKET:
            return packet_io(descriptor->packet, buffer, length, false, NULL);
        case FD_CONSOLE_IN:
            flush_prompt();
            return console_input_read(buffer, length);
        case FD_PIPE_READ:
            if ((descriptor->flags & FD_NONBLOCK) && !pipe_read_ready(descriptor->pipe))
                return -ECHOS_EAGAIN;
            return pipe_read(descriptor->pipe, buffer, length);
        case FD_FILE:
            if ((descriptor->flags & O_ACCMODE) == O_WRONLY) {
                return -ECHOS_EBADF; /* opened for writing only */
            }
            break;
        case FD_DIRECTORY:
            return -ECHOS_EISDIR;
        default:
            return -ECHOS_EBADF;
    }

    size_t bytes_read = 0;
    if (!vfs_read(&descriptor->node, descriptor->offset, buffer,
                  (size_t)length, &bytes_read)) {
        return -ECHOS_EIO;
    }
    descriptor->offset += bytes_read;
    return (int64_t)bytes_read; /* 0 means end of file */
}

/*
 * Console lines are assembled per process and written as one unit.
 *
 * The graphics session has several processes writing to the same console (the
 * server, the desktop shell and each application), and a `printf` is several
 * short writes in user space. Writing each fragment straight through would
 * interleave two processes' characters in the middle of a line, which makes
 * the serial log unreadable and the boot test's line checks meaningless.
 *
 * The buffer is per process and the write is made with interrupts disabled,
 * so a line reaches the serial console whole. The cost is the serial time of
 * one line (about a millisecond at 115200 baud) with the timer held off,
 * which is the trade a text console makes for readable output.
 */
#define ECHOS_OUTPUT_LINE_MAX 192

struct console_line {
    uint32_t pid;
    uint32_t length;
    char text[ECHOS_OUTPUT_LINE_MAX + 1];
};

static struct console_line console_lines[PROCESS_MAX];

static struct console_line *console_line_for(uint32_t pid) {
    struct console_line *line = &console_lines[pid % PROCESS_MAX];
    if (line->pid != pid) {
        line->pid = pid;
        line->length = 0;
    }
    return line;
}

static void console_line_flush(struct console_line *line) {
    if (line->length == 0) {
        return;
    }
    line->text[line->length] = '\0';
    uint64_t flags = irq_save_disable();
    kprintf("%s", line->text);
    irq_restore(flags);
    line->length = 0;
}

/* Interactive prompts usually omit the newline. Publish the current
 * process's partial line before it blocks waiting for keyboard input. */
static void flush_prompt(void) {
    struct process *p = process_current();
    console_line_flush(console_line_for(p ? process_pid(p) : 0));
}

static void console_line_char(uint32_t pid, char c) {
    struct console_line *line = console_line_for(pid);
    if (c == '\n') {
        line->text[line->length++] = '\n';
        console_line_flush(line);
        return;
    }
    if (line->length >= ECHOS_OUTPUT_LINE_MAX - 1) {
        console_line_flush(line);
    }
    line->text[line->length++] = c;
}

int64_t fd_write(struct file_descriptor *descriptor, const void *buffer,
                 uint64_t length) {
    if (descriptor == NULL || buffer == NULL) {
        return -ECHOS_EBADF;
    }
    if (length == 0) {
        return 0;
    }

    switch (descriptor->kind) {
        case FD_PACKET:
            return packet_io(descriptor->packet, (void *)buffer, length, true, NULL);
        case FD_CONSOLE_OUT: {
            /*
             * The console writes text, so the copy stops at the first NUL
             * inside the range and the return value is what actually reached
             * the console -- never a count of bytes that were dropped.
             */
            const char *source = buffer;
            uint64_t written = 0;
            while (written < length && source[written] != '\0') {
                written++;
            }
            uint32_t pid = 0;
            struct process *process = process_current();
            if (process != NULL) {
                pid = process_pid(process);
            }
            /* One line at a time, whole: see console_line_char(). A 4 KiB
             * write never lands on the kernel stack because only the line
             * buffer (192 bytes) is used. */
            for (uint64_t index = 0; index < written; index++) {
                console_line_char(pid, source[index]);
            }
            return (int64_t)written;
        }
        case FD_PIPE_WRITE:
            if ((descriptor->flags & FD_NONBLOCK) && pipe_has_readers(descriptor->pipe) && pipe_pending(descriptor->pipe) == PIPE_CAPACITY)
                return -ECHOS_EAGAIN;
            return pipe_write(descriptor->pipe, buffer, length);
        case FD_FILE: {
            if (descriptor->flags == 0 ||
                (descriptor->flags & O_ACCMODE) == O_RDONLY) {
                return -ECHOS_EBADF; /* opened for reading only */
            }
            /*
             * O_APPEND asks the filesystem for the authoritative end of the
             * file and stores in one operation. The descriptor's cached
             * node.size is never used to pick the position: two descriptors
             * opened before either wrote would both see the same stale size
             * and overwrite each other. A plain write uses the descriptor's
             * own offset, which is what a shell redirect and cp both want.
             */
            if ((descriptor->flags & O_APPEND) != 0) {
                size_t appended = 0;
                uint64_t position = 0;
                int status = vfs_append(&descriptor->node, buffer,
                                        (size_t)length, &appended, &position);
                if (status < 0) {
                    return status;
                }
                descriptor->offset = position + appended;
                return (int64_t)appended;
            }
            uint64_t position = descriptor->offset;
            size_t written = 0;
            int status = vfs_write(&descriptor->node, position, buffer,
                                   (size_t)length, &written);
            if (status < 0) {
                return status;
            }
            descriptor->offset = position + written;
            return (int64_t)written;
        }
        default:
            return -ECHOS_EBADF;
    }
}

bool fd_readdir(struct file_descriptor *descriptor, struct vfs_dirent *entry) {
    if (descriptor == NULL || entry == NULL ||
        descriptor->kind != FD_DIRECTORY) {
        return false;
    }
    if (!vfs_readdir(&descriptor->node, descriptor->dir_index, entry)) {
        return false;
    }
    descriptor->dir_index++;
    return true;
}

bool fd_readable(const struct file_descriptor *descriptor) {
    if (descriptor == NULL) {
        return false;
    }
    if (descriptor->kind == FD_FILE) {
        return (descriptor->flags & O_ACCMODE) != O_WRONLY;
    }
    return descriptor->kind == FD_PACKET || descriptor->kind == FD_CONSOLE_IN ||
           descriptor->kind == FD_PIPE_READ ||
           descriptor->kind == FD_DIRECTORY;
}

bool fd_writable(const struct file_descriptor *descriptor) {
    if (descriptor == NULL) {
        return false;
    }
    if (descriptor->kind == FD_FILE) {
        return (descriptor->flags & O_ACCMODE) != O_RDONLY;
    }
    return descriptor->kind == FD_PACKET || descriptor->kind == FD_CONSOLE_OUT ||
           descriptor->kind == FD_PIPE_WRITE;
}

uint64_t fd_open_count(const struct fd_table *table) {
    return (table != NULL) ? table->open_count : 0;
}
