/*
 * EchOS — the native GUI toolkit.
 *
 * The client half of the window protocol:
 *
 *   connect   -> HELLO, wait for HELLO_ACK (bounded sleep, never a busy loop)
 *   open      -> CREATE (title, size), wait for CREATED (window id, shared
 *                surface id), map the surface
 *   present   -> PRESENT (the server composes the surface exactly once)
 *   events    -> EVENT messages the server routed to this window
 *
 * Every message is validated before it is believed: a CREATED for a window id
 * that is already in use, a shm id of 0 or a size other than the one asked
 * for is refused rather than mapped. A message from a process other than the
 * graphics server is ignored, so another application cannot forge an event.
 *
 * The inbox is a small array shared by all of a program's windows. Events
 * carry the window the server routed them to; gx_poll() returns only the
 * events for the window it was asked about, so a program with two windows
 * cannot read the other one's keystrokes by accident.
 */

#include <echos/gui.h>
#include <echos/unistd.h>
#include <echos/errno.h>

const struct gx_theme gx_dark = {
    .back = 0x11161Eu,
    .panel = 0x0E151Du,
    .header = 0x1B2838u,
    .text = 0xE6EDF3u,
    .dim = 0x8C9AABu,
    .accent = 0x4C8DFFu,
    .button = 0x18222Eu,
    .hot = 0x22344Au,
    .border = 0x1B2634u,
    .good = 0x3FA659u,
    .bad = 0xD06A6Au,
};

const struct gx_theme gx_light = {
    .back = 0xF2F4F8u,
    .panel = 0xE3E8EFu,
    .header = 0xD5DCE6u,
    .text = 0x1B2430u,
    .dim = 0x5A6778u,
    .accent = 0x2C6FD6u,
    .button = 0xE8ECF2u,
    .hot = 0xD8E0EAu,
    .border = 0xB8C2D0u,
    .good = 0x2F8C4Au,
    .bad = 0xB04A4Au,
};

static uint32_t gx_server;
static int32_t screen_width;
static int32_t screen_height;
static struct gx_window windows[GX_MAX_WINDOWS];

struct inbox_event {
    uint32_t window;
    struct gx_event event;
};

static struct inbox_event inbox[GX_INBOX];
static uint32_t inbox_count;

static void zero(void *data, uint64_t length) {
    uint8_t *bytes = data;
    for (uint64_t index = 0; index < length; index++) {
        bytes[index] = 0;
    }
}

static void copy_text(char *destination, uint32_t capacity,
                      const char *source) {
    uint32_t index = 0;
    if (source != NULL) {
        while (index + 1 < capacity && source[index] != '\0') {
            destination[index] = source[index];
            index++;
        }
    }
    while (index < capacity) {
        destination[index++] = '\0';
    }
}

static void copy_message(struct echos_gfx_msg *message,
                         const struct echos_msg *raw) {
    zero(message, sizeof(*message));
    const uint8_t *source = raw->data;
    uint8_t *target = (uint8_t *)message;
    uint64_t copied = raw->length;
    if (copied > sizeof(*message)) {
        copied = sizeof(*message);
    }
    for (uint64_t index = 0; index < copied; index++) {
        target[index] = source[index];
    }
}

int gx_server_pid(void) {
    return (int)gx_server;
}

static int send(struct echos_gfx_msg *message) {
    if (gx_server == 0) {
        errno = ENOENT;
        return -1;
    }
    return msg_send((int)gx_server, message, sizeof(*message)) < 0 ? -1 : 0;
}

static void queue_event(const struct echos_gfx_msg *message) {
    if (inbox_count >= GX_INBOX) {
        /* A full inbox drops the event rather than overwriting one the
         * application has not read yet. */
        return;
    }
    struct inbox_event *slot = &inbox[inbox_count++];
    slot->window = message->window;
    slot->event.type = message->flags & 0xFFu;
    slot->event.key = message->key;
    slot->event.mods = message->mods;
    slot->event.pressed = (message->flags >> 8) & 0xFFu;
    slot->event.x = message->x;
    slot->event.y = message->y;
    slot->event.character = message->character;
}

static void drain(void) {
    struct echos_msg raw;
    while (msg_recv(&raw) == 1) {
        if (raw.from != gx_server ||
            raw.length != sizeof(struct echos_gfx_msg)) {
            /* Only the graphics server may send events, and only a full
             * protocol message is one. */
            continue;
        }
        struct echos_gfx_msg message;
        copy_message(&message, &raw);
        if (message.type == ECHOS_GFX_EVENT) {
            queue_event(&message);
        }
    }
}

/* Pop one message, waiting at most `tries` short sleeps. Events that arrive
 * while waiting are queued, not dropped. Returns 1, 0 on timeout, -1 on
 * error. */
static int receive(struct echos_gfx_msg *message, uint32_t tries,
                   uint32_t expected) {
    for (uint32_t attempt = 0; attempt < tries; attempt++) {
        struct echos_msg raw;
        while (msg_recv(&raw) == 1) {
            if (raw.from != gx_server ||
                raw.length != sizeof(struct echos_gfx_msg)) {
                continue;
            }
            copy_message(message, &raw);
            if (expected == 0 || message->type == expected) {
                return 1;
            }
            if (message->type == ECHOS_GFX_EVENT) {
                queue_event(message);
            }
        }
        if (attempt + 1 < tries) {
            sleep_ms(5);
        }
    }
    return 0;
}

int gx_connect(void) {
    if (gx_server != 0) {
        return 0;
    }
    int server = gfx_server();
    if (server <= 0) {
        errno = ENOENT;
        return -1;
    }
    gx_server = (uint32_t)server;

    struct echos_gfx_msg hello;
    zero(&hello, sizeof(hello));
    hello.type = ECHOS_GFX_HELLO;
    if (send(&hello) < 0) {
        gx_server = 0;
        return -1;
    }

    struct echos_gfx_msg reply;
    int received = receive(&reply, 200, ECHOS_GFX_HELLO_ACK);
    if (received != 1) {
        gx_server = 0;
        if (received == 0) {
            errno = ETIMEDOUT;
        }
        return -1;
    }
    /* The acknowledgement is where the server says how big the screen is,
     * so a shell can size its panel without guessing. */
    if (reply.width > 0 && reply.height > 0) {
        screen_width = reply.width;
        screen_height = reply.height;
    }
    return 0;
}

int32_t gx_screen_width(void) {
    return screen_width;
}

int32_t gx_screen_height(void) {
    return screen_height;
}

static bool window_id_taken(uint32_t id) {
    for (uint32_t index = 0; index < GX_MAX_WINDOWS; index++) {
        if (windows[index].used && windows[index].id == id) {
            return true;
        }
    }
    return false;
}

static struct gx_window *free_window(void) {
    for (uint32_t index = 0; index < GX_MAX_WINDOWS; index++) {
        if (!windows[index].used) {
            return &windows[index];
        }
    }
    return NULL;
}

struct gx_window *gx_open(const char *title, int32_t width, int32_t height) {
    if (width <= 0 || height <= 0 || width > 2048 || height > 1200) {
        errno = EINVAL;
        return NULL;
    }
    if (gx_connect() != 0) {
        return NULL;
    }
    struct gx_window *window = free_window();
    if (window == NULL) {
        errno = EAGAIN;
        return NULL;
    }

    struct echos_gfx_msg request;
    zero(&request, sizeof(request));
    request.type = ECHOS_GFX_CREATE;
    request.width = width;
    request.height = height;
    copy_text(request.title, sizeof(request.title), title);
    if (send(&request) < 0) {
        return NULL;
    }

    struct echos_gfx_msg reply;
    if (receive(&reply, 400, ECHOS_GFX_CREATED) != 1) {
        if (errno == 0) {
            errno = ETIMEDOUT;
        }
        return NULL;
    }
    if (reply.window == 0 || reply.shm_id == 0 ||
        window_id_taken(reply.window) ||
        (int32_t)reply.width != width || (int32_t)reply.height != height ||
        reply.shm_bytes != (uint32_t)((uint64_t)width * 4ULL * (uint64_t)height)) {
        /* A CREATED that does not describe the window we asked for is not an
         * answer to our request. */
        errno = EPROTO;
        return NULL;
    }

    void *base = NULL;
    if (shm_attach((int)reply.shm_id, &base) != 0 || base == NULL) {
        return NULL;
    }

    zero(window, sizeof(*window));
    window->used = true;
    window->id = reply.window;
    window->shm_id = reply.shm_id;
    window->shm_bytes = reply.shm_bytes;
    window->width = width;
    window->height = height;
    copy_text(window->title, sizeof(window->title), title);
    gfx_wrap(&window->surface, base, width, height, width);
    gfx_fill(&window->surface, gx_dark.back);
    return window;
}

void gx_close(struct gx_window *window) {
    if (window == NULL || !window->used) {
        return;
    }
    struct echos_gfx_msg request;
    zero(&request, sizeof(request));
    request.type = ECHOS_GFX_DESTROY;
    request.window = window->id;
    (void)send(&request);

    munmap(window->surface.pixels, window->shm_bytes);
    window->used = false;
    window->id = 0;
    window->shm_id = 0;
    window->surface.pixels = NULL;

    /* Drop events that were routed to the window that no longer exists. */
    uint32_t kept = 0;
    for (uint32_t index = 0; index < inbox_count; index++) {
        if (inbox[index].window != request.window) {
            if (kept != index) {
                inbox[kept] = inbox[index];
            }
            kept++;
        }
    }
    inbox_count = kept;
}

void gx_present(struct gx_window *window) {
    if (window == NULL || !window->used) {
        return;
    }
    struct echos_gfx_msg request;
    zero(&request, sizeof(request));
    request.type = ECHOS_GFX_PRESENT;
    request.window = window->id;
    (void)send(&request);
}

void gx_set_title(struct gx_window *window, const char *title) {
    if (window == NULL || !window->used) {
        return;
    }
    struct echos_gfx_msg request;
    zero(&request, sizeof(request));
    request.type = ECHOS_GFX_TITLE;
    request.window = window->id;
    copy_text(request.title, sizeof(request.title), title);
    copy_text(window->title, sizeof(window->title), title);
    (void)send(&request);
}

void gx_move(struct gx_window *window, int32_t x, int32_t y) {
    if (window == NULL || !window->used) {
        return;
    }
    struct echos_gfx_msg request;
    zero(&request, sizeof(request));
    request.type = ECHOS_GFX_CONFIGURE;
    request.window = window->id;
    request.x = x;
    request.y = y;
    (void)send(&request);
}

void gx_resize(struct gx_window *window, int32_t width, int32_t height) {
    if (window == NULL || !window->used || width <= 0 || height <= 0) {
        return;
    }
    struct echos_gfx_msg request;
    zero(&request, sizeof(request));
    request.type = ECHOS_GFX_CONFIGURE;
    request.window = window->id;
    request.width = width;
    request.height = height;
    (void)send(&request);
}

void gx_raise(struct gx_window *window) {
    if (window == NULL || !window->used) {
        return;
    }
    struct echos_gfx_msg request;
    zero(&request, sizeof(request));
    request.type = ECHOS_GFX_RAISE;
    request.window = window->id;
    (void)send(&request);
}

void gx_show(struct gx_window *window, bool visible) {
    if (window == NULL || !window->used) {
        return;
    }
    struct echos_gfx_msg request;
    zero(&request, sizeof(request));
    request.type = ECHOS_GFX_VISIBLE;
    request.window = window->id;
    request.flags = visible ? 1u : 0u;
    (void)send(&request);
}

int gx_poll(struct gx_window *window, struct gx_event *event) {
    if (window == NULL || !window->used || event == NULL) {
        errno = EINVAL;
        return -1;
    }
    drain();
    for (uint32_t index = 0; index < inbox_count; index++) {
        if (inbox[index].window != window->id) {
            continue;
        }
        *event = inbox[index].event;
        for (uint32_t move = index + 1; move < inbox_count; move++) {
            inbox[move - 1] = inbox[move];
        }
        inbox_count--;
        return 1;
    }
    return 0;
}

int gx_wait(struct gx_window *window, struct gx_event *event,
            uint64_t timeout_ms) {
    uint64_t waited = 0;
    for (;;) {
        int polled = gx_poll(window, event);
        if (polled != 0) {
            return polled;
        }
        if (waited >= timeout_ms) {
            return 0;
        }
        sleep_ms(5);
        waited += 5;
    }
}

/* ---- widgets ------------------------------------------------------------ */

bool gx_hit(struct gfx_rect r, int32_t x, int32_t y) {
    return gfx_rect_contains(r, x, y);
}

void gx_panel(struct gfx_surface *surface, struct gfx_rect r, uint32_t color) {
    gfx_fill_rect(surface, r, color);
    gfx_fill_rect(surface, (struct gfx_rect){r.x, r.y + r.h - 1, r.w, 1},
                  gfx_blend(color, 0xFFFFFFu, 28));
}

void gx_label(struct gfx_surface *surface, int32_t x, int32_t y,
              const char *text, uint8_t scale, uint32_t color) {
    gfx_text(surface, x, y, text, scale, color);
}

void gx_label_right(struct gfx_surface *surface, struct gfx_rect r,
                    const char *text, uint8_t scale, uint32_t color) {
    int32_t width = gfx_text_width(text, scale);
    gfx_text(surface, r.x + r.w - width, r.y + (r.h - 8 * scale) / 2, text,
             scale, color);
}

void gx_heading(struct gfx_surface *surface, int32_t x, int32_t y,
                const char *text, uint32_t color) {
    gfx_text(surface, x, y, text, 2, color);
}

void gx_button(struct gfx_surface *surface, struct gfx_rect r,
               const char *label, bool hot, bool active,
               const struct gx_theme *theme) {
    uint32_t fill = active ? theme->accent : (hot ? theme->hot : theme->button);
    gfx_round_rect(surface, r, 3, fill);
    gfx_outline(surface, r, 1, theme->border);
    int32_t width = gfx_text_width(label, 1);
    gfx_text(surface, r.x + (r.w - width) / 2, r.y + (r.h - 8) / 2, label, 1,
             active ? 0xFFFFFFu : theme->text);
}

void gx_row(struct gfx_surface *surface, struct gfx_rect r, const char *label,
            bool selected, bool hot, const struct gx_theme *theme) {
    if (selected) {
        gfx_fill_rect(surface, r, gfx_blend(theme->accent, theme->back, 80));
    } else if (hot) {
        gfx_fill_rect(surface, r, theme->hot);
    }
    gfx_text(surface, r.x + 6, r.y + (r.h - 8) / 2, label, 1,
             selected ? 0xFFFFFFu : theme->text);
}

void gx_checkbox(struct gfx_surface *surface, int32_t x, int32_t y,
                 bool checked, const char *label,
                 const struct gx_theme *theme) {
    struct gfx_rect box = {x, y, 12, 12};
    gfx_fill_rect(surface, box, theme->button);
    gfx_outline(surface, box, 1, theme->border);
    if (checked) {
        gfx_fill_rect(surface, (struct gfx_rect){x + 3, y + 3, 6, 6},
                      theme->accent);
    }
    gfx_text(surface, x + 18, y + 2, label, 1, theme->text);
}

void gx_progress(struct gfx_surface *surface, struct gfx_rect r,
                 uint32_t permille, const struct gx_theme *theme) {
    if (permille > 1000) {
        permille = 1000;
    }
    gfx_fill_rect(surface, r, theme->button);
    gfx_outline(surface, r, 1, theme->border);
    int32_t filled = (r.w - 2) * (int32_t)permille / 1000;
    if (filled > 0) {
        gfx_fill_rect(surface,
                       (struct gfx_rect){r.x + 1, r.y + 1, filled, r.h - 2},
                       theme->accent);
    }
}

void gx_scrollbar(struct gfx_surface *surface, struct gfx_rect r,
                  uint32_t position, uint32_t visible, uint32_t total,
                  const struct gx_theme *theme) {
    gfx_fill_rect(surface, r, theme->button);
    if (total == 0 || visible >= total || r.h <= 0) {
        return;
    }
    uint32_t thumb = (uint32_t)r.h * visible / total;
    if (thumb < 8) {
        thumb = 8;
    }
    int32_t slack = r.h - (int32_t)thumb;
    int32_t offset = slack * (int32_t)position / (int32_t)(total - visible);
    gfx_fill_rect(surface,
                   (struct gfx_rect){r.x + 2, r.y + offset, r.w - 4,
                                     (int32_t)thumb},
                   theme->accent);
}

void gx_tab(struct gfx_surface *surface, struct gfx_rect r, const char *label,
            bool active, const struct gx_theme *theme) {
    uint32_t fill = active ? theme->header : theme->panel;
    gfx_fill_rect(surface, r, fill);
    if (active) {
        gfx_fill_rect(surface,
                       (struct gfx_rect){r.x, r.y + r.h - 2, r.w, 2},
                       theme->accent);
    }
    int32_t width = gfx_text_width(label, 1);
    gfx_text(surface, r.x + (r.w - width) / 2, r.y + (r.h - 8) / 2, label, 1,
             active ? theme->text : theme->dim);
}

void gx_separator(struct gfx_surface *surface, int32_t x, int32_t y,
                  int32_t width, const struct gx_theme *theme) {
    gfx_fill_rect(surface, (struct gfx_rect){x, y, width, 1}, theme->border);
}
