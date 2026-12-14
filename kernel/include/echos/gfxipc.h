/* EchOS — kernel support for the user-space graphics architecture */
#ifndef ECHOS_GFXIPC_H
#define ECHOS_GFXIPC_H

#include <echos/types.h>
#include <echos/abi.h>

struct process;
struct echos_msg;
struct echos_input_event;

/*
 * Milestone 20 keeps the kernel out of the desktop. What is left here is the
 * minimum a user-space graphics server cannot do for itself:
 *
 *   - shared memory objects, so a client can hand the server the pixels it
 *     draws without the kernel ever copying a framebuffer through a syscall;
 *   - bounded message queues between processes, so the server and its clients
 *     can talk without the kernel knowing what a window is;
 *   - the one mapping of the framebuffer, given to the graphics server and
 *     to nobody else, so an ordinary program cannot paint over the screen;
 *   - the PS/2 event queue, drained by the server instead of a kernel loop.
 *
 * Nothing in this file composes, routes input or draws a window.
 */

#define GFX_SHM_MAX       32u   /* live shared memory objects                  */
#define GFX_SHM_PAGES_MAX 1024u /* 4 MiB per object                           */
#define GFX_ATTACH_MAX    32u   /* objects one process may map at once         */
#define GFX_QUEUE_SLOTS   16u   /* messages a process may have pending         */

/* The framebuffer is mapped far below the mmap window, at a fixed address
 * (the same number user space sees, from the shared ABI header). */
#define GFX_SCREEN_BASE ECHOS_SCREEN_BASE

/*
 * Record the Limine framebuffer this kernel was given. Only a 32-bit direct
 * colour buffer can be shared with user space; anything else is left to the
 * kernel text console, which keeps working as the recovery path.
 */
void gfxipc_screen_record(uint32_t width, uint32_t height, uint32_t stride,
                          uint32_t bpp, uint64_t physical, uint64_t size);
bool gfxipc_screen_valid(void);
bool gfxipc_screen_info(struct echos_screeninfo *out);

/* GPU backend helpers (kernel-side). */
bool gfxipc_gpu_available(void);
int64_t gfxipc_gpu_present(void);
int64_t gfxipc_gpu_present_region(uint32_t x, uint32_t y, uint32_t w,
                                  uint32_t h);
uint64_t gfxipc_screen_physical(void);
uint64_t gfxipc_screen_size_bytes(void);

/*
 * Map the framebuffer into `process`. Only the current graphics server may
 * hold it: the kernel remembers the pid it started as the server, and a second
 * process asking for the screen is refused with -EBUSY. Mapping it detaches
 * the kernel text console, so the screen has exactly one writer.
 */
int64_t gfxipc_screen_map(struct process *process);
uint32_t gfxipc_screen_owner(void);

/* The pid of the graphics server the kernel started, or 0. */
void gfxipc_set_server(uint32_t pid);
uint32_t gfxipc_server(void);
bool gfxipc_is_server(const struct process *process);

/* ---- shared memory ------------------------------------------------------ */

/* Create an object of `size` bytes, rounding up to pages. Returns its id (>0)
 * or a negative -errno. `owner` may be NULL for a kernel object (self-test). */
int64_t gfxipc_shm_create(struct process *owner, const char *name,
                          uint64_t size);

/* Map object `id` into `process` and return its base address in *address.
 * Refuses an unknown id (-ENOENT), a size that does not fit (-ENOMEM) or more
 * than GFX_ATTACH_MAX mappings per process (-EAGAIN). */
int64_t gfxipc_shm_attach(struct process *process, uint32_t id,
                          uint64_t *address);

/* Free a kernel object that has no attachments (self-test and cleanup). */
int64_t gfxipc_shm_destroy(uint32_t id);

/* Drop the attach bookkeeping for a shared range the process unmapped
 * itself, releasing the object once its last attachment is gone. */
void gfxipc_shm_release(struct process *process, uint64_t address,
                        uint64_t length);

/* ---- messages ----------------------------------------------------------- */

/* Copy `length` bytes into the queue of live process `pid`; the receiving side
 * learns the sender's pid from the kernel, never from the payload. */
int64_t gfxipc_msg_send(struct process *from, uint32_t pid, const void *data,
                        uint64_t length);

/* Pop one message for `process` into `out`. Returns 1, 0 when the queue is
 * empty, or -errno. */
int64_t gfxipc_msg_recv(struct process *process, struct echos_msg *out);

/* True when `process` has at least one message queued. */
bool gfxipc_msg_pending(struct process *process);
/* Non-consuming wait for this process's queue, until an absolute PIT tick. */
int64_t gfxipc_msg_wait(struct process *process, uint64_t deadline);

/* Kernel notification: tell the graphics server that `pid` exited. */
void gfxipc_notify_exit(uint32_t pid);

/* ---- input -------------------------------------------------------------- */

/* Pop one PS/2 event for the graphics server: 1, 0 when nothing is pending. */
int64_t gfxipc_input_poll(struct echos_input_event *out);

/*
 * Pop one event, or block until one is queued. `timeout_ticks` bounds the wait
 * (0 waits indefinitely). Returns 1 with `out` filled, 0 when the deadline
 * passed or a message is waiting for the caller, or -errno.
 */
int64_t gfxipc_input_wait(struct echos_input_event *out, uint64_t timeout_ticks);

/*
 * Wake every thread waiting in gfxipc_input_wait(). The PS/2 driver calls this
 * the instant it queues an event, and message delivery calls it for its
 * recipient, so the graphics server sleeps instead of polling.
 */
void gfxipc_input_notify(void);

/* ---- lifecycle ---------------------------------------------------------- */

/*
 * Release everything `process` owns: unmap its shared objects (dropping the
 * frames once the last attachment goes), forget its queue and, when it is the
 * screen owner, hand the screen back so a restarted server can take it.
 */
void gfxipc_process_exit(struct process *process);

/* ---- diagnostics -------------------------------------------------------- */

uint64_t gfxipc_shm_live(void);
uint64_t gfxipc_shm_pages_live(void);
uint64_t gfxipc_messages_sent(void);
uint64_t gfxipc_messages_dropped(void);

/* Boot-time self-test: frame allocation, rounding, id reuse, queue bounds and
 * the screen-format check. Mapping into a real process is covered by the
 * graphics session test, which is the only place a process exists. */
bool gfxipc_self_test(void);

#endif /* ECHOS_GFXIPC_H */
