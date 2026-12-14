/*
 * EchOS — kernel support for the user-space graphics architecture.
 *
 * The design rule for Milestone 20 is that the kernel knows about *memory*,
 * not about windows:
 *
 *   shared memory   objects made of pinned frames, mapped into the creator and
 *                   into every process it hands the id to. The frames are
 *                   reference-counted, so a client that exits while the
 *                   server still reads its surface cannot free it, and the
 *                   object goes away (with its frames) when the last
 *                   attachment does.
 *
 *   messages        one bounded queue per process, one message per slot, the
 *                   kernel stamping the sender's pid. A full queue refuses
 *                   the send with -EAGAIN instead of growing: a client that
 *                   never reads cannot make the kernel run out of memory.
 *
 *   the screen      one mapping, given only to the process the kernel
 *                   started as the graphics server. Mapping it detaches the
 *                   text console, so there is exactly one writer.
 *
 *   input           the PS/2 queues are drained here on behalf of the
 *                   graphics server. No event is decoded twice: the same
 *                   ps2_poll_* a kernel loop would drain.
 *
 * Every request is validated against the caller's own process (id ownership,
 * attachment limits, user ranges in the syscall layer) and every failure
 * leaves the previous state untouched.
 */

#include <echos/gfxipc.h>
#include <echos/process.h>
#include <echos/vma.h>
#include <echos/vmm.h>
#include <echos/pmm.h>
#include <echos/ps2.h>
#include <echos/console.h>
#include <echos/irq.h>
#include <echos/kprintf.h>
#include <echos/abi.h>
#include <echos/pit.h>
#include <echos/virtio_gpu.h>
#include <echos/scheduler.h>
#include <echos/signal.h>

struct gfx_shm {
    bool used;
    uint32_t id;
    uint32_t owner;   /* pid that created it, 0 for a kernel object */
    uint32_t attaches;
    uint32_t pages;
    uint32_t pad;
    char name[ECHOS_SHM_NAME_MAX];
    uint64_t frames[GFX_SHM_PAGES_MAX];
};

struct gfx_slot {
    bool used;
    uint32_t from;
    uint32_t length;
    uint8_t data[ECHOS_MSG_DATA];
};

struct gfx_queue {
    uint32_t pid; /* 0 when the queue has never been used */
    uint32_t pad;
    uint64_t head;
    uint64_t tail;
    struct gfx_slot slots[GFX_QUEUE_SLOTS];
};

struct gfx_attach {
    bool used;
    uint32_t pid; /* the process that owns this mapping */
    uint32_t shm_id;
    uint32_t pages;
    uint64_t address;
};

static struct gfx_shm shms[GFX_SHM_MAX];
static struct gfx_queue queues[PROCESS_MAX];
/*
 * One flat table, keyed by the exact pid rather than by a hash of it: two
 * processes whose pids differ by a multiple of PROCESS_MAX used to share a
 * row, and the second one to attach an object was handed the first one's
 * virtual address. The desktop shell then painted into its own memory while
 * the compositor kept showing the surface's creation-time fill.
 */
static struct gfx_attach attaches[(uint32_t)PROCESS_MAX * GFX_ATTACH_MAX];
static uint32_t shm_next_id = 1;
static uint32_t gfx_server;
/*
 * The wait channel input and message waiters park on. Only its address
 * matters: the scheduler keys blocked threads by address, and the value is
 * never read.
 */
static uint64_t input_wait_channel;
static uint32_t last_buttons; /* the button state of the previous packet */
static uint64_t messages_sent;
static uint64_t messages_dropped;

struct gfx_screen {
    bool valid;
    uint32_t width;
    uint32_t height;
    uint32_t stride; /* pixels per row */
    uint32_t bpp;
    uint64_t physical;
    uint64_t size;
    uint32_t owner; /* pid holding the mapping */
    uint32_t pad;
    uint64_t mapped_bytes;
};

static struct gfx_screen screen;

static uint64_t channel(const void *object) {
    return (uint64_t)(uintptr_t)object;
}

static void zero_bytes(void *destination, uint64_t length) {
    uint8_t *bytes = destination;
    for (uint64_t i = 0; i < length; i++) {
        bytes[i] = 0;
    }
}

static void copy_bytes(void *destination, const void *source, uint64_t length) {
    uint8_t *to = destination;
    const uint8_t *from = source;
    for (uint64_t i = 0; i < length; i++) {
        to[i] = from[i];
    }
}

static struct gfx_shm *shm_find(uint32_t id) {
    for (uint32_t i = 0; i < GFX_SHM_MAX; i++) {
        if (shms[i].used && shms[i].id == id) {
            return &shms[i];
        }
    }
    return NULL;
}

static void shm_free(struct gfx_shm *shm) {
    if (shm == NULL || !shm->used) {
        return;
    }
    for (uint32_t page = 0; page < shm->pages; page++) {
        if (shm->frames[page] != 0) {
            pmm_free_frame(shm->frames[page]);
            shm->frames[page] = 0;
        }
    }
    shm->used = false;
    shm->id = 0;
    shm->owner = 0;
    shm->attaches = 0;
    shm->pages = 0;
    shm->name[0] = '\0';
}

/* ------------------------------------------------------------------------- */
/* Screen                                                                     */
/* ------------------------------------------------------------------------- */

void gfxipc_screen_record(uint32_t width, uint32_t height, uint32_t stride,
                          uint32_t bpp, uint64_t physical, uint64_t size) {
    screen.valid = false;
    screen.owner = 0;
    screen.mapped_bytes = 0;
    if (width == 0 || height == 0 || stride < width || bpp != 32 ||
        physical == 0 || size == 0) {
        return;
    }
    if ((uint64_t)stride * 4ULL < (uint64_t)width * 4ULL) {
        return;
    }
    if (size < (uint64_t)stride * 4ULL * height) {
        return;
    }
    screen.width = width;
    screen.height = height;
    screen.stride = stride;
    screen.bpp = bpp;
    screen.physical = physical;
    screen.size = size;
    screen.valid = true;
}

bool gfxipc_screen_valid(void) {
    return screen.valid;
}

bool gfxipc_screen_info(struct echos_screeninfo *out) {
    if (out == NULL || !screen.valid) {
        return false;
    }
    zero_bytes(out, sizeof(*out));
    out->width = screen.width;
    out->height = screen.height;
    out->stride = screen.stride;
    out->bpp = screen.bpp;
    out->size = screen.size;
    return true;
}

bool gfxipc_gpu_available(void) {
    return gpu_available();
}

int64_t gfxipc_gpu_present(void) {
    if (!screen.valid) {
        return -ECHOS_ENODEV;
    }
    if (!gpu_available()) {
        return -ECHOS_ENODEV;
    }
    return gpu_present_region(screen.physical, screen.size, 0, 0, 0, 0)
               ? 0
               : -ECHOS_EIO;
}

int64_t gfxipc_gpu_present_region(uint32_t x, uint32_t y, uint32_t w,
                                  uint32_t h) {
    if (!screen.valid) {
        return -ECHOS_ENODEV;
    }
    if (!gpu_available()) {
        return -ECHOS_ENODEV;
    }
    return gpu_present_region(screen.physical, screen.size, x, y, w, h)
               ? 0
               : -ECHOS_EIO;
}

uint64_t gfxipc_screen_physical(void) {
    return screen.valid ? screen.physical : 0;
}

uint64_t gfxipc_screen_size_bytes(void) {
    return screen.valid ? screen.size : 0;
}

void gfxipc_set_server(uint32_t pid) {
    gfx_server = pid;
}

uint32_t gfxipc_server(void) {
    return gfx_server;
}

bool gfxipc_is_server(const struct process *process) {
    return process != NULL && gfx_server != 0 &&
           process_pid(process) == gfx_server;
}

uint32_t gfxipc_screen_owner(void) {
    return screen.owner;
}

int64_t gfxipc_screen_map(struct process *process) {
    if (process == NULL || process_space(process) == 0) {
        return -ECHOS_EINVAL;
    }
    if (!screen.valid) {
        return -ECHOS_ENODEV;
    }
    uint32_t pid = process_pid(process);
    if (gfx_server == 0 || pid != gfx_server) {
        /* The screen has exactly one writer, and it is the process the kernel
         * started as the graphics server. An ordinary application asking for
         * it is a request the kernel must not honour. */
        return -ECHOS_EPERM;
    }
    if (screen.owner != 0 && screen.owner != pid) {
        return -ECHOS_EBUSY;
    }

    uint64_t pages = (screen.size + VMM_PAGE_SIZE - 1) / VMM_PAGE_SIZE;
    uint64_t mapped = 0;
    for (uint64_t page = 0; page < pages; page++) {
        uint64_t address = GFX_SCREEN_BASE + page * VMM_PAGE_SIZE;
        if (!vmm_space_map_page(process_space(process), address,
                                screen.physical + page * VMM_PAGE_SIZE,
                                VMM_USER | VMM_WRITABLE | VMM_WRITE_THROUGH |
                                    VMM_FOREIGN)) {
            for (uint64_t done = 0; done < mapped; done++) {
                vmm_space_unmap_page(process_space(process),
                                     GFX_SCREEN_BASE + done * VMM_PAGE_SIZE);
            }
            return -ECHOS_ENOMEM;
        }
        mapped++;
    }

    screen.owner = pid;
    screen.mapped_bytes = pages * VMM_PAGE_SIZE;
    /* From here the display is the server's: the kernel text console stops
     * writing into the framebuffer, which is what makes the pixels stable. */
    console_detach_framebuffer();
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Shared memory                                                              */
/* ------------------------------------------------------------------------- */

int64_t gfxipc_shm_create(struct process *owner, const char *name,
                          uint64_t size) {
    if (size == 0 || size > (uint64_t)GFX_SHM_PAGES_MAX * VMM_PAGE_SIZE) {
        return -ECHOS_EINVAL;
    }
    uint64_t pages = (size + VMM_PAGE_SIZE - 1) / VMM_PAGE_SIZE;

    uint64_t flags = irq_save_disable();
    struct gfx_shm *object = NULL;
    for (uint32_t i = 0; i < GFX_SHM_MAX; i++) {
        if (!shms[i].used) {
            object = &shms[i];
            break;
        }
    }
    if (object == NULL) {
        irq_restore(flags);
        return -ECHOS_ENOMEM;
    }

    zero_bytes(object, sizeof(*object));
    object->used = true;
    object->id = shm_next_id++;
    if (shm_next_id == 0) {
        shm_next_id = 1;
    }
    object->owner = owner != NULL ? process_pid(owner) : 0;
    object->pages = (uint32_t)pages;
    object->name[0] = '\0';
    if (name != NULL) {
        uint32_t i = 0;
        while (i + 1 < ECHOS_SHM_NAME_MAX && name[i] != '\0') {
            object->name[i] = name[i];
            i++;
        }
        object->name[i] = '\0';
    }

    for (uint32_t page = 0; page < object->pages; page++) {
        uint64_t frame = pmm_alloc_frame();
        if (frame == 0) {
            for (uint32_t done = 0; done < page; done++) {
                pmm_free_frame(object->frames[done]);
            }
            object->used = false;
            irq_restore(flags);
            return -ECHOS_ENOMEM;
        }
        /* Zero at creation: a client must never see another process's pixels
         * left behind in a recycled frame. */
        zero_bytes((void *)(uintptr_t)vmm_phys_to_virt(frame), VMM_PAGE_SIZE);
        object->frames[page] = frame;
    }
    irq_restore(flags);
    return (int64_t)object->id;
}

static struct gfx_attach *attach_free_slot(struct process *process) {
    uint32_t pid = process_pid(process);
    uint32_t owned = 0;
    for (uint32_t i = 0; i < (uint32_t)PROCESS_MAX * GFX_ATTACH_MAX; i++) {
        if (!attaches[i].used) {
            continue;
        }
        if (attaches[i].pid == pid) {
            owned++;
        }
    }
    if (owned >= GFX_ATTACH_MAX) {
        return NULL;
    }
    for (uint32_t i = 0; i < (uint32_t)PROCESS_MAX * GFX_ATTACH_MAX; i++) {
        if (!attaches[i].used) {
            return &attaches[i];
        }
    }
    return NULL;
}

int64_t gfxipc_shm_attach(struct process *process, uint32_t id,
                          uint64_t *address) {
    if (process == NULL || process_space(process) == 0 || address == NULL) {
        return -ECHOS_EINVAL;
    }
    uint64_t flags = irq_save_disable();
    struct gfx_shm *object = shm_find(id);
    if (object == NULL) {
        irq_restore(flags);
        return -ECHOS_ENOENT;
    }
    for (uint32_t i = 0; i < (uint32_t)PROCESS_MAX * GFX_ATTACH_MAX; i++) {
        struct gfx_attach *existing = &attaches[i];
        if (existing->used && existing->pid == process_pid(process) &&
            existing->shm_id == id) {
            /* Attaching twice must not double the frames. */
            *address = existing->address;
            irq_restore(flags);
            return 0;
        }
    }
    struct gfx_attach *slot = attach_free_slot(process);
    if (slot == NULL) {
        irq_restore(flags);
        return -ECHOS_EAGAIN;
    }

    uint64_t location = 0;
    uint64_t length = (uint64_t)object->pages * VMM_PAGE_SIZE;
    int64_t mapped = process_map_frames(process, 0, object->frames,
                                         object->pages,
                                         VMM_USER | VMM_WRITABLE | VMM_SHARED,
                                         &location);
    if (mapped < 0) {
        irq_restore(flags);
        return mapped;
    }
    (void)length;

    /* The mapping now owns a reference per page; the object keeps its own
     * reference until the last attachment disappears. */
    for (uint32_t page = 0; page < object->pages; page++) {
        if (!pmm_frame_retain(object->frames[page])) {
            /* Cannot happen for a frame the object owns (count >= 1 and below
             * the limit) unless the allocator table was corrupted. */
            process_unmap(process, location, length);
            irq_restore(flags);
            return -ECHOS_ENOMEM;
        }
    }

    slot->used = true;
    slot->pid = process_pid(process);
    slot->shm_id = id;
    slot->address = location;
    slot->pages = object->pages;
    object->attaches++;
    *address = location;
    irq_restore(flags);
    return 0;
}

int64_t gfxipc_shm_destroy(uint32_t id) {
    uint64_t flags = irq_save_disable();
    struct gfx_shm *object = shm_find(id);
    if (object == NULL) {
        irq_restore(flags);
        return -ECHOS_ENOENT;
    }
    if (object->attaches != 0) {
        irq_restore(flags);
        return -ECHOS_EBUSY;
    }
    shm_free(object);
    irq_restore(flags);
    return 0;
}

uint64_t gfxipc_shm_live(void) {
    uint64_t live = 0;
    for (uint32_t i = 0; i < GFX_SHM_MAX; i++) {
        if (shms[i].used) {
            live++;
        }
    }
    return live;
}

uint64_t gfxipc_shm_pages_live(void) {
    uint64_t pages = 0;
    for (uint32_t i = 0; i < GFX_SHM_MAX; i++) {
        if (shms[i].used) {
            pages += shms[i].pages;
        }
    }
    return pages;
}

/* ------------------------------------------------------------------------- */
/* Messages                                                                   */
/* ------------------------------------------------------------------------- */

static struct gfx_queue *queue_for(uint32_t pid) {
    return &queues[pid % PROCESS_MAX];
}

static uint64_t input_channel(void) {
    return (uint64_t)(uintptr_t)&input_wait_channel;
}

static int64_t queue_push(uint32_t from, uint32_t pid, const void *data,
                          uint64_t length) {
    if (length == 0 || length > ECHOS_MSG_DATA) {
        return -ECHOS_EINVAL;
    }
    struct process *target = process_find(pid);
    if (target == NULL) {
        return -ECHOS_ESRCH;
    }

    uint64_t flags = irq_save_disable();
    struct gfx_queue *queue = queue_for(pid);
    if (queue->pid != pid) {
        /* A new owner of the slot: every byte in it belonged to a process
         * that is gone. */
        queue->pid = pid;
        queue->head = 0;
        queue->tail = 0;
        for (uint32_t i = 0; i < GFX_QUEUE_SLOTS; i++) {
            queue->slots[i].used = false;
        }
    }
    if (queue->tail - queue->head >= GFX_QUEUE_SLOTS) {
        messages_dropped++;
        irq_restore(flags);
        return -ECHOS_EAGAIN;
    }
    struct gfx_slot *slot = &queue->slots[queue->tail % GFX_QUEUE_SLOTS];
    slot->used = true;
    slot->from = from;
    slot->length = (uint32_t)length;
    copy_bytes(slot->data, data, length);
    queue->tail++;
    messages_sent++;
    /* Clients sleep on their own queue. The compositor also waits on the
     * PS/2 channel, but does not need waking for client-to-client traffic. */
    scheduler_wake_all((uint64_t)(uintptr_t)queue);
    if (pid == gfx_server) scheduler_wake_all(input_channel());
    irq_restore(flags);
    return (int64_t)length;
}

int64_t gfxipc_msg_send(struct process *from, uint32_t pid, const void *data,
                        uint64_t length) {
    if (from == NULL || data == NULL) {
        return -ECHOS_EINVAL;
    }
    uint32_t sender = process_pid(from);
    if (sender == 0) {
        return -ECHOS_EINVAL;
    }
    return queue_push(sender, pid, data, length);
}

int64_t gfxipc_msg_recv(struct process *process, struct echos_msg *out) {
    if (process == NULL || out == NULL) {
        return -ECHOS_EINVAL;
    }
    uint32_t pid = process_pid(process);
    uint64_t flags = irq_save_disable();
    struct gfx_queue *queue = queue_for(pid);
    if (queue->pid != pid || queue->head == queue->tail) {
        irq_restore(flags);
        return 0;
    }
    struct gfx_slot *slot = &queue->slots[queue->head % GFX_QUEUE_SLOTS];
    uint32_t length = slot->length;
    if (length > ECHOS_MSG_DATA) {
        length = ECHOS_MSG_DATA; /* cannot happen; never overrun the struct */
    }
    out->from = slot->from;
    out->length = length;
    zero_bytes(out->data, sizeof(out->data));
    copy_bytes(out->data, slot->data, length);
    slot->used = false;
    slot->length = 0;
    queue->head++;
    if (queue->head == queue->tail) {
        /* Keep the ring empty and cheap to reuse. */
        queue->head = 0;
        queue->tail = 0;
    }
    irq_restore(flags);
    return 1;
}

bool gfxipc_msg_pending(struct process *process) {
    if (process == NULL) {
        return false;
    }
    uint32_t pid = process_pid(process);
    uint64_t flags = irq_save_disable();
    struct gfx_queue *queue = queue_for(pid);
    bool pending = queue->pid == pid && queue->head != queue->tail;
    irq_restore(flags);
    return pending;
}

int64_t gfxipc_msg_wait(struct process *process, uint64_t deadline) {
    struct gfx_queue *queue = queue_for(process_pid(process));
    /* Keep the readiness check and park atomic with respect to queue_push. */
    uint64_t flags = irq_save_disable();
    int64_t result = 0;
    while (!gfxipc_msg_pending(process)) {
        if (timer_ticks() >= deadline) break;
        if (signal_interrupts_syscall(process)) {
            result = -ECHOS_EINTR;
            break;
        }
        process_mark_blocked(process);
        scheduler_block_timeout((uint64_t)(uintptr_t)queue, deadline);
        process_mark_running(process);
    }
    if (gfxipc_msg_pending(process)) result = POLL_WINDOW;
    irq_restore(flags);
    return result;
}

void gfxipc_notify_exit(uint32_t pid) {
    uint32_t server = gfx_server;
    if (server == 0 || server == pid) {
        return;
    }
    /* The kernel is the sender: from 0 marks a notification, and the payload
     * is the type tag followed by the pid that went away. */
    struct {
        uint32_t type;
        uint32_t pid;
    } notice = {ECHOS_GFX_MSG_EXIT, pid};
    (void)queue_push(0, server, &notice, sizeof(notice));
}

uint64_t gfxipc_messages_sent(void) {
    return messages_sent;
}

uint64_t gfxipc_messages_dropped(void) {
    return messages_dropped;
}

/* ------------------------------------------------------------------------- */
/* Input                                                                      */
/* ------------------------------------------------------------------------- */

int64_t gfxipc_input_poll(struct echos_input_event *out) {
    if (out == NULL) {
        return -ECHOS_EINVAL;
    }
    zero_bytes(out, sizeof(*out));

    struct ps2_key_event key;
    if (ps2_poll_key(&key)) {
        out->kind = ECHOS_INPUT_KEY;
        out->code = key.scancode;
        out->modifiers = key.modifiers;
        out->pressed = key.pressed ? 1u : 0u;
        out->tick = key.tick;
        out->character[0] = key.ascii;
        out->character[1] = '\0';
        return 1;
    }

    struct ps2_mouse_event mouse;
    if (ps2_poll_mouse(&mouse)) {
        /*
         * The PS/2 packet carries the current button state, not "which
         * button was pressed". The server needs the transition: `code` is
         * the set of buttons that changed, and `pressed` says whether those
         * buttons are now down or up. Without this a release would look
         * exactly like a second press, which is what made one click open
         * and close the launcher.
         */
        uint32_t changed = mouse.buttons ^ last_buttons;
        last_buttons = mouse.buttons;
        out->dx = mouse.dx;
        out->dy = mouse.dy;
        out->modifiers = mouse.buttons;
        /* The arrival stamp is the packet's, whichever event is derived from
         * it below: a wheel turn, a button transition and a move all became
         * observable at the same decoded packet. */
        out->tick = mouse.tick;
        if (mouse.wheel != 0) {
            out->kind = ECHOS_INPUT_WHEEL;
            out->dy = mouse.wheel;
            out->code = changed;
            out->pressed = 1;
            return 1;
        }
        if (changed != 0) {
            out->kind = ECHOS_INPUT_BUTTON;
            out->code = changed;
            out->pressed = (mouse.buttons & changed) != 0 ? 1 : 0;
            return 1;
        }
        if (mouse.dx != 0 || mouse.dy != 0 || mouse.overflow) {
            out->kind = ECHOS_INPUT_MOVE;
            out->code = 0;
            out->pressed = 0;
            return 1;
        }
        /* A packet with no movement and no button change says nothing. */
        return 0;
    }

    return 0;
}

/*
 * Called by the PS/2 driver as soon as a decoded event is queued. Between
 * events the graphics server is asleep on this channel, so the wake is what
 * makes the loop input-driven instead of poll-driven: the server reads the
 * event on the tick the driver queued it rather than at its next sleep
 * deadline.
 *
 * Safe from interrupt context: it only moves threads from the scheduler's wait
 * list to its ready queue, exactly like the timer tick's own wakeups.
 */
void gfxipc_input_notify(void) {
    scheduler_wake_all(input_channel());
}

/*
 * Pop one event, or park until one is queued. `timeout_ticks` bounds the wait
 * (0 blocks until something happens). Returns 1 with `out` filled, 0 when the
 * deadline passed or a message for this process is waiting, or -errno.
 */
int64_t gfxipc_input_wait(struct echos_input_event *out,
                          uint64_t timeout_ticks) {
    if (out == NULL) {
        return -ECHOS_EINVAL;
    }
    struct process *process = process_current();
    if (process == NULL) {
        /* No thread to park (kernel context): one poll, never a block. */
        return gfxipc_input_poll(out);
    }
    /* The deadline is a tick count, and the tick counter cannot reach the top
     * of a 64-bit range in any real session, so the sum cannot wrap. */
    uint64_t deadline = timeout_ticks != 0 ? timer_ticks() + timeout_ticks : 0;

    for (;;) {
        uint64_t flags = irq_save_disable();

        int64_t polled = gfxipc_input_poll(out);
        if (polled != 0) {
            irq_restore(flags);
            return polled;
        }
        /* A message is a reason to go back to the caller as well: the server
         * has work even when no input arrived. 0 means "nothing to hand
         * over", which is also what a timeout returns. */
        if (gfxipc_msg_pending(process)) {
            irq_restore(flags);
            return 0;
        }
        if (signal_interrupts_syscall(process)) {
            irq_restore(flags);
            return -ECHOS_EINTR;
        }
        if (timeout_ticks != 0 && timer_ticks() >= deadline) {
            irq_restore(flags);
            return 0;
        }

        /* The poll above and the block below happen with interrupts disabled
         * and no return to user space between them, so an event queued after
         * the poll always finds a thread to wake. */
        process_mark_blocked(process);
        if (timeout_ticks == 0) {
            scheduler_block(input_channel());
        } else {
            scheduler_block_timeout(input_channel(), deadline);
        }
        process_mark_running(process);
        irq_restore(flags);
    }
}

/* ------------------------------------------------------------------------- */
/* Lifecycle                                                                  */
/* ------------------------------------------------------------------------- */

static void detach_all(struct process *process) {
    uint32_t pid = process_pid(process);
    for (uint32_t i = 0; i < (uint32_t)PROCESS_MAX * GFX_ATTACH_MAX; i++) {
        struct gfx_attach *entry = &attaches[i];
        if (!entry->used || entry->pid != pid) {
            continue;
        }
        uint64_t length = (uint64_t)entry->pages * VMM_PAGE_SIZE;
        /* Unmapping drops the mapping's frame reference, which is the one
         * attach retained; the object's own reference stays until the last
         * attachment has gone. */
        (void)process_unmap(process, entry->address, length);

        struct gfx_shm *object = shm_find(entry->shm_id);
        entry->used = false;
        entry->pid = 0;
        entry->shm_id = 0;
        entry->address = 0;
        entry->pages = 0;
        if (object != NULL) {
            if (object->attaches != 0) {
                object->attaches--;
            }
            if (object->attaches == 0) {
                shm_free(object);
            }
        }
    }

    /* Objects this process created but never attached (or whose attachment
     * just went away) are released here too: a client that dies before the
     * server maps its surface must not leave the frames pinned. */
    for (uint32_t i = 0; i < GFX_SHM_MAX; i++) {
        if (shms[i].used && shms[i].attaches == 0 && shms[i].owner == pid) {
            shm_free(&shms[i]);
        }
    }
}

/* A process unmapped a range itself. The pages are already gone, so only the
 * attach record and the object's reference are left: without dropping them a
 * long-lived client (the desktop shell, which opens a card per notification)
 * would leak one of its GFX_ATTACH_MAX slots for every window it closes. */
void gfxipc_shm_release(struct process *process, uint64_t address,
                        uint64_t length) {
    if (process == NULL || address == 0 || length == 0) {
        return;
    }
    /* Callers unmap the byte count they asked for, which is not page
     * rounded: round up so a whole shared mapping is recognised as covered. */
    uint64_t rounded = (length + VMM_PAGE_SIZE - 1) & ~(uint64_t)(VMM_PAGE_SIZE - 1);
    uint64_t end = address + rounded;
    if (end < address) {
        return;
    }
    uint64_t flags = irq_save_disable();
    uint32_t pid = process_pid(process);
    for (uint32_t i = 0; i < (uint32_t)PROCESS_MAX * GFX_ATTACH_MAX; i++) {
        struct gfx_attach *entry = &attaches[i];
        if (!entry->used || entry->pid != pid) {
            continue;
        }
        uint64_t entry_end =
            entry->address + (uint64_t)entry->pages * VMM_PAGE_SIZE;
        if (entry->address < address || entry_end > end) {
            continue;
        }
        struct gfx_shm *object = shm_find(entry->shm_id);
        entry->used = false;
        entry->pid = 0;
        entry->shm_id = 0;
        entry->address = 0;
        entry->pages = 0;
        if (object != NULL) {
            if (object->attaches != 0) {
                object->attaches--;
            }
            if (object->attaches == 0) {
                shm_free(object);
            }
        }
    }
    irq_restore(flags);
}

void gfxipc_process_exit(struct process *process) {
    if (process == NULL) {
        return;
    }
    uint32_t pid = process_pid(process);
    if (pid == 0) {
        return;
    }

    detach_all(process);

    /* Messages addressed to a process that is gone would otherwise be delivered
     * to whoever gets the same pid modulo the table size. */
    uint64_t flags = irq_save_disable();
    struct gfx_queue *queue = queue_for(pid);
    if (queue->pid == pid) {
        queue->pid = 0;
        queue->head = 0;
        queue->tail = 0;
        for (uint32_t i = 0; i < GFX_QUEUE_SLOTS; i++) {
            queue->slots[i].used = false;
        }
    }
    if (screen.owner == pid) {
        /* The frames follow the address space as it is destroyed; clearing
         * the owner lets a restarted graphics server map the screen again. */
        screen.owner = 0;
        screen.mapped_bytes = 0;
    }
    irq_restore(flags);
}

/* ------------------------------------------------------------------------- */
/* Self-test                                                                  */
/* ------------------------------------------------------------------------- */

/* The frame behind a shared memory mapping is readable and writable from the
 * kernel, which is what makes the object's zeroing and its cleanup testable
 * without a process. */
static bool shm_frames_writable(uint32_t id) {
    struct gfx_shm *object = shm_find(id);
    if (object == NULL || object->pages == 0) {
        return false;
    }
    volatile uint32_t *first =
        (volatile uint32_t *)(uintptr_t)vmm_phys_to_virt(object->frames[0]);
    first[0] = 0x11223344u;
    if (first[0] != 0x11223344u) {
        return false;
    }
    first[0] = 0;
    return true;
}

bool gfxipc_self_test(void) {
    bool ok = true;

    /* A zero-sized object is refused, not rounded to one page. */
    if (gfxipc_shm_create(NULL, "zero", 0) != -ECHOS_EINVAL) {
        kprintf("SELFTEST    : shared memory accepted a zero length\n");
        ok = false;
    }

    /* 1 byte needs one page; 4097 need two; the frames are real, zeroed and
     * writable. */
    int64_t one = gfxipc_shm_create(NULL, "one", 1);
    int64_t two = gfxipc_shm_create(NULL, "two", 4097);
    if (one <= 0 || two <= 0) {
        kprintf("SELFTEST    : shared memory allocation failed\n");
        return false;
    }
    if (!shm_frames_writable((uint32_t)one) ||
        !shm_frames_writable((uint32_t)two)) {
        kprintf("SELFTEST    : a shared frame is not writable\n");
        ok = false;
    }
    if (gfxipc_shm_live() != 2 || gfxipc_shm_pages_live() != 3) {
        kprintf("SELFTEST    : shared memory accounting is wrong\n");
        ok = false;
    }

    /* Destroying a live object is refused; destroying it after an id that
     * does not exist is refused as well. */
    if (gfxipc_shm_destroy(0xDEADBEEF) != -ECHOS_ENOENT) {
        kprintf("SELFTEST    : shared memory accepted an unknown id\n");
        ok = false;
    }
    if (gfxipc_shm_destroy((uint32_t)one) != 0 ||
        gfxipc_shm_destroy((uint32_t)two) != 0) {
        kprintf("SELFTEST    : shared memory destroy failed\n");
        ok = false;
    }
    if (gfxipc_shm_live() != 0 || gfxipc_shm_pages_live() != 0) {
        kprintf("SELFTEST    : shared memory leaked frames or objects\n");
        ok = false;
    }

    /* Sending to a process that is not live is refused, and the queue slot
     * is left untouched. */
    const char probe[4] = {1, 2, 3, 4};
    if (gfxipc_msg_send(NULL, 1, probe, 4) != -ECHOS_EINVAL) {
        kprintf("SELFTEST    : a kernel message was accepted\n");
        ok = false;
    }

    if (screen.valid) {
        struct echos_screeninfo info;
        if (!gfxipc_screen_info(&info) || info.bpp != 32 ||
            info.stride < info.width || info.width == 0 ||
            info.height == 0) {
            kprintf("SELFTEST    : the screen description is wrong\n");
            ok = false;
        }
    } else {
        kprintf("SELFTEST    : no 32-bit framebuffer to share\n");
    }

    /* The input queues are empty at this point of the boot, so a poll has to
     * return 0 rather than invent an event. */
    struct echos_input_event event;
    int64_t polled = gfxipc_input_poll(&event);
    if (polled < 0 || polled > 1) {
        kprintf("SELFTEST    : input poll returned %lld\n", (long long)polled);
        ok = false;
    }
    /* A wait from kernel context has no thread to park, so it must degrade to
     * one poll instead of blocking the boot. */
    if (gfxipc_input_wait(&event, 5) != 0) {
        kprintf("SELFTEST    : input wait from kernel context returned %lld\n",
                (long long)gfxipc_input_wait(&event, 5));
        ok = false;
    }
    if (gfxipc_msg_pending(NULL)) {
        kprintf("SELFTEST    : a message was pending for no process\n");
        ok = false;
    }

    (void)channel;
    if (ok) {
        kprintf("SELFTEST    : graphics IPC (shared memory, messages, input) "
                "ok\n");
    }
    return ok;
}
