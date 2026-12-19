/* EchOS — per-process file descriptors */
#ifndef ECHOS_FD_H
#define ECHOS_FD_H

#include <echos/types.h>
#include <echos/vfs.h>
#include <echos/abi.h>

/*
 * A descriptor table belongs to a process, not to a thread: it lives in the
 * process slot, is created with the process and is emptied when the process is
 * released. Nothing is shared between processes, so one process cannot name,
 * read or close another process's descriptors -- the table is only ever
 * reached through the running thread's process.
 *
 * fork() copies the table: file descriptors keep independent offsets, pipe
 * ends gain one reference each, and the child's table is a complete copy.
 *
 * The three standard descriptors exist from the start:
 *   0 stdin   console input: line buffered, blocks when no line is waiting
 *   1 stdout  the kernel console (COM1 + framebuffer)
 *   2 stderr  the same console
 * Files opened with fd_open() are read-only, because the filesystem is.
 */

enum fd_kind {
    FD_UNUSED = 0,
    FD_CONSOLE_IN,
    FD_CONSOLE_OUT,
    FD_FILE,
    FD_PIPE_READ,
    FD_PIPE_WRITE,
    FD_PACKET,
    FD_DIRECTORY,
};

struct pipe;

#define FD_NONBLOCK 0x800u
#define FD_CLOEXEC 0x80000u /* Linux O_CLOEXEC */

struct file_descriptor {
    enum fd_kind kind;
    struct vfs_node node;  /* FD_FILE / FD_DIRECTORY */
    uint64_t offset;       /* read/write position, for files */
    uint64_t dir_index;    /* next entry, for directories */
    uint32_t flags;        /* O_* flags for FD_FILE */
    struct packet_end *packet;
    struct pipe *pipe;     /* FD_PIPE_READ / FD_PIPE_WRITE */
};

struct fd_table {
    struct file_descriptor entries[ECHOS_FD_MAX];
    uint64_t open_count;
};

/* Fill in the three standard descriptors. */
void fd_table_init(struct fd_table *table);

/* Close everything the table holds and restore the standard descriptors. */
void fd_table_reset(struct fd_table *table);

/* Copy `source` into `destination`, taking a pipe reference per pipe end. */
void fd_table_clone(const struct fd_table *source, struct fd_table *destination);

/*
 * Install `node` at the lowest free descriptor; returns the fd or -errno.
 * `flags` is the open() flag set, kept on the descriptor so every later
 * read or write is checked against what the caller asked for (O_RDONLY,
 * O_WRONLY, O_RDWR, O_APPEND).
 */
int fd_open(struct fd_table *table, const struct vfs_node *node,
            uint32_t flags);

/* Install a directory node, readable through fd_readdir(). */
int fd_opendir(struct fd_table *table, const struct vfs_node *node);

/* Create a pipe and install its two ends; fds[0] reads, fds[1] writes. */
bool fd_packet_credentials(struct file_descriptor *fd, int setting);
int64_t fd_packet_receive(struct file_descriptor *fd, void *buffer,
                          size_t length, uint32_t *sender);
bool fd_packet_is_stream(const struct file_descriptor *fd);
int fd_socketpair(struct fd_table *table, int *fds, uint32_t flags, bool stream);
uint16_t fd_ready_events(const struct file_descriptor *fd);
int fd_packet_flags(struct file_descriptor *fd, bool set, uint32_t flags);
int fd_pipe(struct fd_table *table, int *fds);

/* The descriptor at `fd`, or NULL when the slot is unused or out of range. */
struct file_descriptor *fd_lookup(struct fd_table *table, int64_t fd);

/* Release `fd`; returns 0 or -errno. */
int fd_close(struct fd_table *table, int64_t fd);

/*
 * Make `newfd` a copy of `oldfd` (POSIX dup2 semantics): the old destination
 * is closed silently, shared pipe ends gain a reference, and using the same
 * number twice is a successful no-op. Returns `newfd` or -errno.
 */
int fd_dup2(struct fd_table *table, int64_t oldfd, int64_t newfd);

/*
 * Read from a file descriptor into a kernel buffer. Callers validate the user
 * pointer and copy the result out; this layer talks to the VFS, the pipe
 * buffer, or the console input queue. Returns bytes read (0 at end of file) or
 * -errno. Console and pipe reads may block the calling thread.
 */
int64_t fd_read(struct file_descriptor *descriptor, void *buffer,
                uint64_t length);

/*
 * Write to a descriptor. Console writes stop at a NUL in the buffer and return
 * the number of characters printed; pipe writes are binary safe and may block;
 * file writes go through the VFS at the descriptor's offset (or at the file's
 * current size when the descriptor was opened O_APPEND) and update the
 * descriptor's copy of the size.
 */
int64_t fd_write(struct file_descriptor *descriptor, const void *buffer,
                 uint64_t length);

/* One directory entry from an FD_DIRECTORY descriptor; false at the end. */
bool fd_readdir(struct file_descriptor *descriptor, struct vfs_dirent *entry);

/* True when `descriptor` can be read from at all. */
bool fd_readable(const struct file_descriptor *descriptor);

/* True when `descriptor` may be written to (console, pipe write ends and
 * files opened for writing). */
bool fd_writable(const struct file_descriptor *descriptor);

/* Descriptors in use, for the leak report. */
uint64_t fd_open_count(const struct fd_table *table);

/* Files open across all processes; zero whenever nothing is running. */
uint64_t fd_total_open_files(void);

#endif /* ECHOS_FD_H */
