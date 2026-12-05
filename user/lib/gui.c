/*
 * EchOS — the native GUI toolkit: protocol client and the design system.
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
 *
 * The widgets below are the "Modern Futuristic Dark" design system: every
 * colour comes from <echos/design.h> through a `struct gx_theme`, every
 * rectangle is drawn with one of the primitives in <echos/gfx.h>, and an
 * icon is drawn from geometry rather than loaded from a file, so the whole
 * session stays inside one visual language and one toolkit.
 */

#include <echos/gui.h>
#include <echos/unistd.h>
#include <echos/errno.h>
#include <echos/runtime.h>

static bool shadow_room(const struct gfx_surface *surface, struct gfx_rect r);

/* ---- themes -------------------------------------------------------------- */

const struct gx_theme gx_dark = {
    .back = DS_BG_PRIMARY,
    .panel = DS_BG_SECONDARY,
    .header = DS_HEADER,
    .text = DS_TEXT,
    .dim = DS_TEXT_SECONDARY,
    .accent = DS_ACCENT,
    .button = DS_SURFACE,
    .hot = 0x223650u,
    .border = DS_BORDER,
    .good = DS_SUCCESS,
    .bad = DS_ERROR,
    .surface = DS_SURFACE,
    .window = DS_WINDOW,
    .floating = DS_FLOATING,
    .accent_bright = DS_ACCENT_BRIGHT,
    .cyan = DS_CYAN,
    .violet = DS_VIOLET,
    .warn = DS_WARNING,
    .shadow = 0x000000u,
    .scrim = 0x000000u,
    .glass = DS_GLASS,
    .glass_edge = DS_GLASS_EDGE,
    .mint = DS_MINT,
};

const struct gx_theme gx_light = {
    .back = 0xEDF1F7u,
    .panel = 0xE3E9F1u,
    .header = 0xEEF2F8u,
    .text = 0x16202Eu,
    .dim = 0x5F6D80u,
    .accent = 0x2C6FD6u,
    .button = 0xE8EDF5u,
    .hot = 0xDCE4EFu,
    .border = 0xC7D1DEu,
    .good = 0x1F8A55u,
    .bad = 0xC03A4Eu,
    .surface = 0xF7F9FCu,
    .window = 0xFFFFFFu,
    .floating = 0xFFFFFFu,
    .accent_bright = 0x438EFFu,
    .cyan = 0x0E8FA6u,
    .violet = 0x5A4FD1u,
    .warn = 0xB57914u,
    .shadow = 0x000000u,
    .scrim = 0x000000u,
    .glass = 0xDDE4EEu,
    .glass_edge = 0xFFFFFFu,
    .mint = 0x198A60u,
};

static uint32_t gx_server;
static uint32_t gx_open_chrome_flag;
static int32_t screen_width;
static int32_t screen_height;
static struct gx_window windows[GX_MAX_WINDOWS];

struct inbox_event {
    uint32_t window;
    struct gx_event event;
};

static struct inbox_event inbox[GX_INBOX];
static uint32_t inbox_count;

/* The most recent focus report from the server (ECHOS_GFX_ACTIVE). */
static bool active_pending;
static uint32_t active_pid;
static char active_title[48];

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

static uint32_t length_of(const char *text) {
    uint32_t length = 0;
    while (text[length] != '\0') {
        length++;
    }
    return length;
}

static int hex_digit(char ch) {
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return ch - 'a' + 10;
    }
    if (ch >= 'A' && ch <= 'F') {
        return ch - 'A' + 10;
    }
    return -1;
}

/* ---- preferences --------------------------------------------------------- */

void gx_prefs_defaults(struct gx_prefs *prefs) {
    prefs->light = false;
    prefs->accent = DS_ACCENT;
}

int gx_prefs_load(struct gx_prefs *prefs) {
    gx_prefs_defaults(prefs);
    int file = open("/SETTINGS.CFG", O_RDONLY);
    if (file < 0) {
        errno = ENOENT;
        return -1;
    }
    char buffer[256];
    int read_bytes = (int)read(file, buffer, sizeof(buffer) - 1);
    close(file);
    if (read_bytes <= 0) {
        return -1;
    }
    buffer[read_bytes] = '\0';
    for (int index = 0; index + 6 <= read_bytes; index++) {
        const char *text = "theme=";
        bool match = true;
        for (int at = 0; at < 6; at++) {
            if (buffer[index + at] != text[at]) {
                match = false;
                break;
            }
        }
        if (match && index + 11 <= read_bytes) {
            const char *light = "light";
            bool is_light = true;
            for (int at = 0; at < 5; at++) {
                if (buffer[index + 6 + at] != light[at]) {
                    is_light = false;
                    break;
                }
            }
            prefs->light = is_light;
        }
    }
    for (int index = 0; index + 7 <= read_bytes; index++) {
        const char *text = "accent=";
        bool match = true;
        for (int at = 0; at < 7; at++) {
            if (buffer[index + at] != text[at]) {
                match = false;
                break;
            }
        }
        if (match && index + 13 <= read_bytes) {
            uint32_t value = 0;
            bool valid = true;
            for (int at = 0; at < 6; at++) {
                int digit = hex_digit(buffer[index + 7 + at]);
                if (digit < 0) {
                    valid = false;
                    break;
                }
                value = (value << 4) | (uint32_t)digit;
            }
            if (valid && value != 0) {
                prefs->accent = value;
            }
        }
    }
    return 0;
}

int gx_prefs_save(const struct gx_prefs *prefs) {
    int file = open("/SETTINGS.CFG", O_WRONLY | O_CREAT | O_TRUNC);
    if (file < 0) {
        return -1;
    }
    static const char digits[] = "0123456789abcdef";
    char text[32];
    int at = 0;
    const char *theme = prefs->light ? "theme=light\n" : "theme=dark\n";
    while (theme[at] != '\0') {
        text[at] = theme[at];
        at++;
    }
    const char *accent = "accent=";
    for (int index = 0; accent[index] != '\0'; index++) {
        text[at++] = accent[index];
    }
    for (int shift = 20; shift >= 0; shift -= 4) {
        text[at++] = digits[(prefs->accent >> shift) & 0xF];
    }
    text[at++] = '\n';
    int written = (int)write(file, text, (size_t)at);
    close(file);
    return written == at ? 0 : -1;
}

/* ---- protocol ------------------------------------------------------------ */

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

/*
 * The kernel's queue is bounded: a burst of requests (a window being drawn
 * step by step, an animation, a drag) can find it momentarily full. A full
 * queue is backpressure, not an error, so a request is retried for a short,
 * bounded time instead of being dropped -- losing the last PRESENT of a
 * window is what leaves a half-drawn panel on the screen.
 */
static int send(struct echos_gfx_msg *message) {
    if (gx_server == 0) {
        errno = ENOENT;
        return -1;
    }
    for (int attempt = 0; attempt < 40; attempt++) {
        if (msg_send((int)gx_server, message, sizeof(*message)) >= 0) {
            return 0;
        }
        if (errno != EAGAIN) {
            return -1;
        }
        sleep_ms(1);
    }
    errno = EAGAIN;
    return -1;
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
        } else if (message.type == ECHOS_GFX_ACTIVE) {
            active_pid = message.window;
            copy_text(active_title, sizeof(active_title), message.title);
            active_pending = true;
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
            } else if (message->type == ECHOS_GFX_ACTIVE) {
                active_pid = message->window;
                copy_text(active_title, sizeof(active_title), message->title);
                active_pending = true;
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
    request.flags = gx_open_chrome_flag;
    copy_text(request.title, sizeof(request.title), title);
    if (send(&request) < 0) {
        return NULL;
    }

    struct echos_gfx_msg reply;
    if (receive(&reply, 400, ECHOS_GFX_CREATED) != 1) {
        printf("gui        : no CREATED for '%s' (%d)\n", title, errno);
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
        printf("gui        : attach of shm %u failed (%d)\n", reply.shm_id,
               errno);
        return NULL;
    }

    zero(window, sizeof(*window));
    window->used = true;
    window->id = reply.window;
    window->shm_id = reply.shm_id;
    window->shm_bytes = reply.shm_bytes;
    window->width = width;
    window->height = height;
    window->x = reply.x;
    window->y = reply.y;
    copy_text(window->title, sizeof(window->title), title);
    gfx_wrap(&window->surface, base, width, height, width);
    gfx_fill(&window->surface, gx_dark.window);
    return window;
}

struct gx_window *gx_open_chrome(const char *title, int32_t width,
                                 int32_t height) {
    gx_open_chrome_flag = 1;
    struct gx_window *window = gx_open(title, width, height);
    gx_open_chrome_flag = 0;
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
    window->x = x;
    window->y = y;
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

int gx_active_poll(uint32_t *pid, char *title, uint32_t capacity) {
    drain();
    if (!active_pending) {
        return 0;
    }
    active_pending = false;
    if (pid != NULL) {
        *pid = active_pid;
    }
    if (title != NULL && capacity > 0) {
        copy_text(title, capacity, active_title);
    }
    return 1;
}

void gx_window_action(uint32_t pid, uint32_t action) {
    struct echos_gfx_msg request;
    zero(&request, sizeof(request));
    request.type = ECHOS_GFX_ACTION;
    request.window = pid;
    request.flags = action;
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

int gx_background_poll(struct gx_event *event) {
    if (event == NULL) {
        errno = EINVAL;
        return -1;
    }
    drain();
    for (uint32_t index = 0; index < inbox_count; index++) {
        if (inbox[index].window != 0) {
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

/* ---- the design system -------------------------------------------------- */

void gx_round(struct gfx_surface *surface, struct gfx_rect r, int32_t radius,
              uint32_t rgb) {
    gfx_round_rect(surface, r, radius, rgb);
}

void gx_round_alpha(struct gfx_surface *surface, struct gfx_rect r,
                    int32_t radius, uint32_t rgb, uint8_t alpha) {
    gfx_round_rect_alpha(surface, r, radius, rgb, alpha);
}

void gx_shadow(struct gfx_surface *surface, struct gfx_rect r, int32_t radius,
               int32_t spread, uint8_t alpha) {
    for (int32_t layer = 0; layer < 3; layer++) {
        int32_t grow = spread * (3 - layer) / 3;
        uint8_t step = (uint8_t)((uint32_t)alpha * (uint32_t)(layer + 1) / 3u);
        gfx_round_rect_alpha(surface,
                             (struct gfx_rect){r.x - grow,
                                               r.y - grow + DS_SHADOW_OFFSET,
                                               r.w + 2 * grow, r.h + 2 * grow},
                             radius + grow, 0x000000u, step);
    }
}

void gx_round_outline(struct gfx_surface *surface, struct gfx_rect r,
                      int32_t radius, uint32_t rgb) {
    if (radius <= 0 || r.w <= 0 || r.h <= 0) {
        gfx_outline(surface, r, 1, rgb);
        return;
    }
    gfx_fill_rect(surface,
                  (struct gfx_rect){r.x + radius, r.y,
                                    r.w - 2 * radius > 0 ? r.w - 2 * radius : 1,
                                    1},
                  rgb);
    gfx_fill_rect(surface,
                  (struct gfx_rect){r.x + radius, r.y + r.h - 1,
                                    r.w - 2 * radius > 0 ? r.w - 2 * radius : 1,
                                    1},
                  rgb);
    for (int32_t dy = 0; dy < radius; dy++) {
        int64_t d = (int64_t)radius * radius -
                    (int64_t)(radius - dy) * (radius - dy);
        if (d < 0) {
            d = 0;
        }
        int32_t inset = radius - gfx_isqrt((uint64_t)d);
        gfx_fill_rect(surface,
                      (struct gfx_rect){r.x + inset, r.y + dy, 1, 1}, rgb);
        gfx_fill_rect(surface,
                      (struct gfx_rect){r.x + r.w - 1 - inset, r.y + dy, 1, 1},
                      rgb);
        gfx_fill_rect(surface,
                      (struct gfx_rect){r.x + inset, r.y + r.h - 1 - dy, 1, 1},
                      rgb);
        gfx_fill_rect(surface,
                      (struct gfx_rect){r.x + r.w - 1 - inset,
                                        r.y + r.h - 1 - dy, 1, 1},
                      rgb);
    }
}

void gx_icon(struct gfx_surface *surface, int32_t x, int32_t y, int32_t size,
             enum gx_icon_kind kind, uint32_t rgb) {
    int32_t unit = size / 16;
    if (unit < 1) {
        unit = 1;
    }
    int32_t thin = unit;
#define U(value) (x + (value) * unit)
#define V(value) (y + (value) * unit)
    switch (kind) {
        case GX_ICON_APPS: {
            int32_t box = 5 * unit;
            int32_t radius = 2 * unit;
            gfx_round_rect(surface, (struct gfx_rect){U(1), V(1), box, box},
                           radius, rgb);
            gfx_round_rect(surface, (struct gfx_rect){U(10), V(1), box, box},
                           radius, rgb);
            gfx_round_rect(surface, (struct gfx_rect){U(1), V(10), box, box},
                           radius, rgb);
            gfx_round_rect(surface, (struct gfx_rect){U(10), V(10), box, box},
                           radius, rgb);
            break;
        }
        case GX_ICON_FOLDER:
            gfx_round_rect(surface, (struct gfx_rect){U(2), V(3), 6 * unit,
                                                      4 * unit},
                           unit, rgb);
            gfx_round_rect(surface, (struct gfx_rect){U(1), V(6), 14 * unit,
                                                      9 * unit},
                           2 * unit, rgb);
            break;
        case GX_ICON_FILE:
            gx_round_outline(surface,
                             (struct gfx_rect){U(3), V(1), 10 * unit,
                                               14 * unit},
                             2 * unit, rgb);
            gfx_fill_rect(surface, (struct gfx_rect){U(5), V(5), 6 * unit, unit},
                          rgb);
            gfx_fill_rect(surface, (struct gfx_rect){U(5), V(8), 4 * unit, unit},
                          rgb);
            break;
        case GX_ICON_GEAR:
            gfx_ring(surface, U(8), V(8), 6 * unit, 2 * unit, rgb, 0);
            gfx_line(surface, U(8), V(1), U(8), V(4), thin, rgb);
            gfx_line(surface, U(8), V(12), U(8), V(15), thin, rgb);
            gfx_line(surface, U(1), V(8), U(4), V(8), thin, rgb);
            gfx_line(surface, U(12), V(8), U(15), V(8), thin, rgb);
            gfx_disc(surface, U(8), V(8), unit, rgb);
            break;
        case GX_ICON_ACTIVITY:
            gfx_line(surface, U(1), V(11), U(5), V(7), thin, rgb);
            gfx_line(surface, U(5), V(7), U(8), V(10), thin, rgb);
            gfx_line(surface, U(8), V(10), U(12), V(3), thin, rgb);
            gfx_line(surface, U(12), V(3), U(15), V(6), thin, rgb);
            break;
        case GX_ICON_TERMINAL:
            gx_round_outline(surface,
                             (struct gfx_rect){U(1), V(2), 14 * unit,
                                               12 * unit},
                             unit, rgb);
            gfx_line(surface, U(4), V(6), U(7), V(8), thin, rgb);
            gfx_line(surface, U(7), V(8), U(4), V(10), thin, rgb);
            gfx_fill_rect(surface, (struct gfx_rect){U(9), V(10), 4 * unit, unit},
                          rgb);
            break;
        case GX_ICON_SEARCH:
            gfx_ring(surface, U(7), V(7), 5 * unit, unit, rgb, 0);
            gfx_line(surface, U(10), V(10), U(14), V(14), thin, rgb);
            break;
        case GX_ICON_HOME:
            gfx_line(surface, U(2), V(8), U(8), V(2), thin, rgb);
            gfx_line(surface, U(8), V(2), U(14), V(8), thin, rgb);
            gx_round_outline(surface,
                             (struct gfx_rect){U(4), V(8), 8 * unit,
                                               7 * unit},
                             unit, rgb);
            break;
        case GX_ICON_DISK:
            gx_round_outline(surface,
                             (struct gfx_rect){U(1), V(4), 14 * unit,
                                               9 * unit},
                             3 * unit, rgb);
            gfx_fill_rect(surface, (struct gfx_rect){U(4), V(10), 3 * unit, unit},
                          rgb);
            break;
        case GX_ICON_NETWORK:
            gfx_fill_rect(surface,
                          (struct gfx_rect){U(3), V(10), 2 * unit, 4 * unit},
                          rgb);
            gfx_fill_rect(surface,
                          (struct gfx_rect){U(7), V(7), 2 * unit, 7 * unit},
                          rgb);
            gfx_fill_rect(surface,
                          (struct gfx_rect){U(11), V(3), 2 * unit, 11 * unit},
                          rgb);
            break;
        case GX_ICON_POWER:
            gfx_ring(surface, U(8), V(8), 6 * unit, 2 * unit, rgb, 1);
            gfx_fill_rect(surface, (struct gfx_rect){U(7), V(2), 2 * unit,
                                                     6 * unit},
                          rgb);
            break;
        case GX_ICON_CHEVRON:
            gfx_line(surface, U(6), V(3), U(11), V(8), thin, rgb);
            gfx_line(surface, U(11), V(8), U(6), V(13), thin, rgb);
            break;
        case GX_ICON_CLOCK:
            gfx_ring(surface, U(8), V(8), 6 * unit, unit, rgb, 0);
            gfx_line(surface, U(8), V(8), U(8), V(4), thin, rgb);
            gfx_line(surface, U(8), V(8), U(11), V(9), thin, rgb);
            break;
        case GX_ICON_LEAF:
            gfx_disc(surface, U(8), V(8), 3 * unit, rgb);
            gfx_ring(surface, U(8), V(8), 6 * unit, unit, rgb, 0);
            break;
        case GX_ICON_WIFI:
            /* Three quarter arcs opening upwards, plus the dot. */
            gfx_ring(surface, U(8), V(12), 8 * unit, unit, rgb, 2 | 4 | 8);
            gfx_ring(surface, U(8), V(12), 5 * unit, unit, rgb, 2 | 4 | 8);
            gfx_ring(surface, U(8), V(12), 2 * unit, unit, rgb, 2 | 4 | 8);
            gfx_disc(surface, U(8), V(13), unit + 1, rgb);
            break;
        case GX_ICON_SLIDERS:
            gfx_fill_rect(surface,
                          (struct gfx_rect){U(2), V(5), 12 * unit, unit}, rgb);
            gfx_fill_rect(surface,
                          (struct gfx_rect){U(2), V(11), 12 * unit, unit}, rgb);
            gfx_disc(surface, U(5), V(5) + unit / 2, 2 * unit, rgb);
            gfx_disc(surface, U(11), V(11) + unit / 2, 2 * unit, rgb);
            break;
        case GX_ICON_PLUS:
            gfx_fill_rect(surface,
                          (struct gfx_rect){U(7), V(3), 2 * unit, 10 * unit},
                          rgb);
            gfx_fill_rect(surface,
                          (struct gfx_rect){U(3), V(7), 10 * unit, 2 * unit},
                          rgb);
            break;
        case GX_ICON_TRASH:
            gfx_fill_rect(surface,
                          (struct gfx_rect){U(3), V(4), 10 * unit, unit}, rgb);
            gfx_fill_rect(surface,
                          (struct gfx_rect){U(6), V(2), 4 * unit, unit}, rgb);
            gx_round_outline(surface,
                             (struct gfx_rect){U(4), V(5), 8 * unit,
                                               10 * unit},
                             2 * unit, rgb);
            gfx_fill_rect(surface,
                          (struct gfx_rect){U(7), V(8), unit, 4 * unit}, rgb);
            gfx_fill_rect(surface,
                          (struct gfx_rect){U(10), V(8), unit, 4 * unit}, rgb);
            break;
        case GX_ICON_BACK:
            gfx_line(surface, U(10), V(3), U(5), V(8), thin, rgb);
            gfx_line(surface, U(5), V(8), U(10), V(13), thin, rgb);
            break;
        case GX_ICON_GRID:
            for (int32_t gy = 0; gy < 2; gy++) {
                for (int32_t gx = 0; gx < 2; gx++) {
                    gfx_round_rect(surface,
                                   (struct gfx_rect){U(2 + gx * 8),
                                                     V(2 + gy * 8),
                                                     6 * unit, 6 * unit},
                                   unit, rgb);
                }
            }
            break;
        case GX_ICON_LIST:
            for (int32_t row = 0; row < 3; row++) {
                gfx_fill_rect(surface,
                              (struct gfx_rect){U(2), V(3 + row * 5),
                                                2 * unit, 2 * unit},
                              rgb);
                gfx_fill_rect(surface,
                              (struct gfx_rect){U(6), V(4 + row * 5),
                                                8 * unit, unit},
                              rgb);
            }
            break;
        case GX_ICON_INFO:
            gfx_ring(surface, U(8), V(8), 6 * unit, unit, rgb, 0);
            gfx_fill_rect(surface,
                          (struct gfx_rect){U(8) - unit / 2, V(4), unit,
                                            unit * 2},
                          rgb);
            gfx_fill_rect(surface,
                          (struct gfx_rect){U(8) - unit / 2, V(8), unit,
                                            unit * 4},
                          rgb);
            break;
        case GX_ICON_CALC:
            gx_round_outline(surface,
                             (struct gfx_rect){U(3), V(1), 10 * unit,
                                               14 * unit},
                             2 * unit, rgb);
            gfx_fill_rect(surface,
                          (struct gfx_rect){U(4), V(3), 8 * unit, 3 * unit},
                          rgb);
            for (int32_t row = 0; row < 3; row++) {
                for (int32_t column = 0; column < 3; column++) {
                    gfx_fill_rect(surface,
                                  (struct gfx_rect){U(5 + column * 3),
                                                    V(8 + row * 2),
                                                    2 * unit, unit},
                                  rgb);
                }
            }
            break;
        case GX_ICON_EDITOR:
            gx_round_outline(surface,
                             (struct gfx_rect){U(2), V(1), 11 * unit,
                                               14 * unit},
                             2 * unit, rgb);
            gfx_fill_rect(surface,
                          (struct gfx_rect){U(4), V(5), 6 * unit, unit}, rgb);
            gfx_fill_rect(surface,
                          (struct gfx_rect){U(4), V(8), 7 * unit, unit}, rgb);
            gfx_fill_rect(surface,
                          (struct gfx_rect){U(4), V(11), 4 * unit, unit}, rgb);
            break;
        case GX_ICON_BRIGHTNESS:
            gfx_disc(surface, U(8), V(8), 3 * unit, rgb);
            for (int32_t ray = 0; ray < 8; ray++) {
                int32_t rx = 0;
                int32_t ry = 0;
                if (ray == 0) { rx = 0; ry = -6; }
                if (ray == 1) { rx = 4; ry = -4; }
                if (ray == 2) { rx = 6; ry = 0; }
                if (ray == 3) { rx = 4; ry = 4; }
                if (ray == 4) { rx = 0; ry = 6; }
                if (ray == 5) { rx = -4; ry = 4; }
                if (ray == 6) { rx = -6; ry = 0; }
                if (ray == 7) { rx = -4; ry = -4; }
                int32_t inner = 4;
                int32_t outer = 6;
                int32_t scale = unit * 16 / 16;
                gfx_line(surface, U(8) + rx * inner * scale / 16,
                         V(8) + ry * inner * scale / 16,
                         U(8) + rx * outer * scale / 16,
                         V(8) + ry * outer * scale / 16, thin, rgb);
            }
            break;
        case GX_ICON_VOLUME:
            gfx_fill_rect(surface,
                          (struct gfx_rect){U(2), V(6), 3 * unit, 4 * unit},
                          rgb);
            gfx_line(surface, U(5), V(7), U(9), V(3), 3 * unit, rgb);
            gfx_line(surface, U(5), V(9), U(9), V(13), 3 * unit, rgb);
            gfx_ring(surface, U(8), V(8), 6 * unit, unit, rgb, 1 | 4 | 8);
            break;
        default:
            break;
    }
#undef U
#undef V
}

void gx_text_fit(struct gfx_surface *surface, int32_t x, int32_t y,
                 int32_t width, const char *text, uint8_t scale,
                 uint32_t rgb) {
    int32_t full = gfx_text_width(text, scale);
    if (full <= width) {
        gfx_text(surface, x, y, text, scale, rgb);
        return;
    }
    int32_t fits = width / (8 * (scale > 0 ? scale : 1));
    if (fits <= 0) {
        return;
    }
    char cut[96];
    int32_t at = 0;
    uint32_t length = length_of(text);
    if ((uint32_t)fits < length) {
        length = (uint32_t)fits;
    }
    for (uint32_t index = 0; index + 1 < length && at < 94; index++) {
        cut[at++] = text[index];
    }
    cut[at++] = '.';
    cut[at] = '\0';
    gfx_text(surface, x, y, cut, scale, rgb);
}

void gx_card(struct gfx_surface *surface, struct gfx_rect r,
             const struct gx_theme *theme) {
    gx_shadow(surface, r, DS_RADIUS_CARD, 7, 84);
    gx_round(surface, r, DS_RADIUS_CARD, theme->surface);
    gx_round_outline(surface, r, DS_RADIUS_CARD, theme->border);
}

void gx_card_header(struct gfx_surface *surface, struct gfx_rect r,
                    const char *title, const char *subtitle,
                    const struct gx_theme *theme) {
    gfx_text_tracked(surface, r.x + 18, r.y + 16, title, 1, 1, theme->text);
    if (subtitle != NULL && subtitle[0] != '\0') {
        int32_t width = gfx_text_width(subtitle, 1);
        gfx_text(surface, r.x + r.w - width - 18, r.y + 16, subtitle, 1,
                 theme->dim);
    }
    gfx_fill_rect(surface,
                  (struct gfx_rect){r.x + 18, r.y + 34, r.w - 36, 1},
                  theme->border);
    gfx_fill_rect(surface, (struct gfx_rect){r.x + 18, r.y + 34, 34, 1},
                  theme->accent);
}

void gx_status_dot(struct gfx_surface *surface, int32_t cx, int32_t cy,
                   int32_t radius, uint32_t rgb) {
    if (radius <= 0) {
        return;
    }
    gfx_disc(surface, cx, cy, radius, rgb);
}

/* ---- widgets ------------------------------------------------------------ */

bool gx_hit(struct gfx_rect r, int32_t x, int32_t y) {
    return gfx_rect_contains(r, x, y);
}

void gx_panel(struct gfx_surface *surface, struct gfx_rect r, uint32_t color) {
    gfx_fill_rect(surface, r, color);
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
    gfx_text_tracked(surface, x, y, text, 2, 1, color);
}

void gx_button(struct gfx_surface *surface, struct gfx_rect r,
               const char *label, bool hot, bool active,
               const struct gx_theme *theme) {
    uint32_t fill = active ? theme->accent : (hot ? theme->hot : theme->button);
    gx_round(surface, r, DS_RADIUS_BUTTON, fill);
    if (!active) {
        gx_round_outline(surface, r, DS_RADIUS_BUTTON, theme->border);
    }
    int32_t width = gfx_text_width(label, 1);
    gfx_text(surface, r.x + (r.w - width) / 2, r.y + (r.h - 8) / 2, label, 1,
             active ? 0xFFFFFFu : theme->text);
}

void gx_icon_button(struct gfx_surface *surface, struct gfx_rect r,
                    enum gx_icon_kind kind, bool hot, bool active,
                    const struct gx_theme *theme) {
    if (active || hot) {
        gx_round(surface, r, DS_RADIUS_BUTTON,
                 active ? theme->accent : theme->hot);
    }
    int32_t size = r.h - 14;
    if (size < 10) {
        size = 10;
    }
    gx_icon(surface, r.x + (r.w - size) / 2, r.y + (r.h - size) / 2, size,
            kind, active ? 0xFFFFFFu : theme->text);
}

void gx_row(struct gfx_surface *surface, struct gfx_rect r, const char *label,
            bool selected, bool hot, const struct gx_theme *theme) {
    if (selected) {
        gx_round(surface, r, 6, gfx_blend(theme->accent, theme->surface, 56));
    } else if (hot) {
        gx_round(surface, r, 6, theme->hot);
    }
    gfx_text(surface, r.x + 10, r.y + (r.h - 8) / 2, label, 1,
             selected ? theme->text : theme->text);
}

void gx_list_row(struct gfx_surface *surface, struct gfx_rect r,
                 enum gx_icon_kind icon, const char *label, const char *tail,
                 bool selected, bool hot, const struct gx_theme *theme) {
    if (selected) {
        gx_round(surface, r, 6, gfx_blend(theme->accent, theme->surface, 52));
    } else if (hot) {
        gx_round(surface, r, 6, theme->hot);
    }
    gx_icon(surface, r.x + 10, r.y + (r.h - 16) / 2, 16, icon,
            selected ? theme->accent_bright : theme->dim);
    gx_text_fit(surface, r.x + 34, r.y + (r.h - 8) / 2, r.w - 110, label, 1,
                selected ? theme->text : theme->text);
    if (tail != NULL && tail[0] != '\0') {
        int32_t width = gfx_text_width(tail, 1);
        gfx_text(surface, r.x + r.w - width - 12, r.y + (r.h - 8) / 2, tail, 1,
                 theme->dim);
    }
}

void gx_sidebar_item(struct gfx_surface *surface, struct gfx_rect r,
                     enum gx_icon_kind icon, const char *label,
                     bool selected, bool hot, const struct gx_theme *theme) {
    if (selected) {
        gx_round(surface, r, 7, gfx_blend(theme->accent, theme->surface, 60));
        gfx_fill_rect(surface,
                      (struct gfx_rect){r.x, r.y + 6, 2,
                                        r.h - 12 > 0 ? r.h - 12 : 1},
                      theme->accent);
    } else if (hot) {
        gx_round(surface, r, 7, theme->hot);
    }
    gx_icon(surface, r.x + 12, r.y + (r.h - 16) / 2, 16, icon,
            selected ? theme->accent_bright : theme->dim);
    gfx_text(surface, r.x + 38, r.y + (r.h - 8) / 2, label, 1,
             selected ? theme->text : theme->dim);
}

void gx_checkbox(struct gfx_surface *surface, int32_t x, int32_t y,
                 bool checked, const char *label,
                 const struct gx_theme *theme) {
    struct gfx_rect box = {x, y, 14, 14};
    gx_round(surface, box, 4, checked ? theme->accent : theme->button);
    gx_round_outline(surface, box, 4,
                     checked ? theme->accent : theme->border);
    if (checked) {
        gfx_fill_rect(surface, (struct gfx_rect){x + 5, y + 4, 2, 6},
                      theme->accent);
        gfx_fill_rect(surface, (struct gfx_rect){x + 4, y + 9, 4, 2},
                      theme->accent);
        gfx_fill_rect(surface, (struct gfx_rect){x + 8, y + 5, 3, 2},
                      theme->accent);
    }
    gfx_text(surface, x + 22, y + 3, label, 1, theme->text);
}

void gx_toggle(struct gfx_surface *surface, struct gfx_rect r, bool on,
               const char *label, const struct gx_theme *theme) {
    struct gfx_rect track = {r.x, r.y, 38, 18};
    gx_round(surface, track, 9, on ? theme->accent : theme->button);
    if (!on) {
        gx_round_outline(surface, track, 9, theme->border);
    }
    gfx_disc(surface, on ? track.x + 29 : track.x + 9, track.y + 9, 6,
             0xFFFFFFu);
    if (label != NULL && label[0] != '\0') {
        gfx_text(surface, r.x + 48, r.y + 5, label, 1, theme->text);
    }
}

void gx_progress(struct gfx_surface *surface, struct gfx_rect r,
                 uint32_t permille, const struct gx_theme *theme) {
    if (permille > 1000) {
        permille = 1000;
    }
    gx_round(surface, r, r.h / 2, theme->button);
    int32_t filled = (r.w - 2) * (int32_t)permille / 1000;
    if (filled >= 6) {
        gx_round(surface, (struct gfx_rect){r.x + 1, r.y + 1, filled, r.h - 2},
                 (r.h - 2) / 2, theme->accent);
    }
}

void gx_scrollbar(struct gfx_surface *surface, struct gfx_rect r,
                  uint32_t position, uint32_t visible, uint32_t total,
                  const struct gx_theme *theme) {
    gx_round(surface, r, r.w / 2, theme->button);
    if (total == 0 || visible >= total || r.h <= 0) {
        return;
    }
    uint32_t thumb = (uint32_t)r.h * visible / total;
    if (thumb < 10) {
        thumb = 10;
    }
    int32_t slack = r.h - (int32_t)thumb;
    int32_t offset = slack * (int32_t)position / (int32_t)(total - visible);
    gx_round(surface,
             (struct gfx_rect){r.x, r.y + offset, r.w, (int32_t)thumb},
             r.w / 2, theme->accent);
}

void gx_tab(struct gfx_surface *surface, struct gfx_rect r, const char *label,
            bool active, const struct gx_theme *theme) {
    if (active) {
        gx_round(surface, r, 6, theme->surface);
        gfx_fill_rect(surface,
                      (struct gfx_rect){r.x + 10, r.y + r.h - 2,
                                        r.w - 20 > 0 ? r.w - 20 : 1, 2},
                      theme->accent);
    }
    int32_t width = gfx_text_width(label, 1);
    gfx_text(surface, r.x + (r.w - width) / 2, r.y + (r.h - 8) / 2 - 1, label,
             1, active ? theme->text : theme->dim);
}

void gx_tab_icon(struct gfx_surface *surface, struct gfx_rect r,
                 enum gx_icon_kind icon, const char *label, bool active,
                 const struct gx_theme *theme) {
    gx_sidebar_item(surface, r, icon, label, active, false, theme);
}

void gx_separator(struct gfx_surface *surface, int32_t x, int32_t y,
                  int32_t width, const struct gx_theme *theme) {
    gfx_fill_rect(surface, (struct gfx_rect){x, y, width, 1}, theme->border);
}

void gx_search_field(struct gfx_surface *surface, struct gfx_rect r,
                     const char *text, bool active,
                     const struct gx_theme *theme) {
    gx_round(surface, r, 8, theme->button);
    gx_round_outline(surface, r, 8, active ? theme->accent : theme->border);
    gx_icon(surface, r.x + 10, r.y + (r.h - 14) / 2, 14, GX_ICON_SEARCH,
            active ? theme->accent : theme->dim);
    int32_t room = r.w - 34 - 12;
    if (text != NULL && text[0] != '\0') {
        gx_text_fit(surface, r.x + 32, r.y + (r.h - 8) / 2, room, text, 1,
                    theme->text);
        int32_t width = gfx_text_width(text, 1);
        if (active && width < room) {
            gfx_fill_rect(surface,
                          (struct gfx_rect){r.x + 32 + width + 1,
                                            r.y + (r.h - 10) / 2, 1, 10},
                          theme->accent);
        }
    } else {
        gfx_text(surface, r.x + 32, r.y + (r.h - 8) / 2, "Search applications",
                 1, theme->dim);
    }
}

void gx_breadcrumb(struct gfx_surface *surface, struct gfx_rect r,
                   const char *path, const struct gx_theme *theme) {
    int32_t x = r.x;
    int32_t room = r.w;
    const char *start = path;
    if (path[0] == '/') {
        gfx_text(surface, x, r.y + (r.h - 8) / 2, "/", 1, theme->dim);
        x += 8;
        room -= 8;
        start = path + 1;
    }
    while (*start != '\0' && room > 12) {
        const char *end = start;
        while (*end != '\0' && *end != '/') {
            end++;
        }
        char part[32];
        int32_t at = 0;
        for (const char *ch = start; ch < end && at < 30; ch++) {
            part[at++] = *ch;
        }
        part[at] = '\0';
        int32_t width = gfx_text_width(part, 1);
        if (width > room - 12) {
            gfx_text(surface, x, r.y + (r.h - 8) / 2, "...", 1, theme->dim);
            break;
        }
        gfx_text(surface, x, r.y + (r.h - 8) / 2, part, 1, theme->text);
        x += width + 4;
        if (*end == '/') {
            gfx_text(surface, x + 2, r.y + (r.h - 8) / 2, "/", 1, theme->dim);
            x += 8;
        }
        room = r.x + r.w - x;
        start = *end == '/' ? end + 1 : end;
    }
}

void gx_tooltip(struct gfx_surface *surface, int32_t x, int32_t y,
                const char *text, const struct gx_theme *theme) {
    int32_t width = gfx_text_width(text, 1) + 20;
    struct gfx_rect r = {x - width / 2, y - 26, width, 20};
    if (r.x < 4) {
        r.x = 4;
    }
    if (r.x + r.w > surface->width - 4) {
        r.x = surface->width - r.w - 4;
    }
    if (r.y < 4) {
        r.y = y + 8;
    }
    gx_round(surface, r, 6, theme->floating);
    gx_round_outline(surface, r, 6, theme->border);
    int32_t text_width = gfx_text_width(text, 1);
    gfx_text(surface, r.x + (r.w - text_width) / 2, r.y + 6, text, 1,
             theme->text);
}

void gx_scrim(struct gfx_surface *surface, const struct gx_theme *theme) {
    gfx_fill_rect_alpha(surface,
                        (struct gfx_rect){0, 0, surface->width,
                                          surface->height},
                        theme->scrim, 140);
}

void gx_dialog(struct gfx_surface *surface, struct gfx_rect r, const char *title,
               const char *line1, const char *line2,
               const struct gx_theme *theme) {
    gx_shadow(surface, r, 12, 10, 120);
    gx_round(surface, r, 12, theme->surface);
    gx_round_outline(surface, r, 12, theme->border);
    gfx_text_tracked(surface, r.x + 22, r.y + 20, title, 1, 1, theme->text);
    gfx_fill_rect(surface,
                  (struct gfx_rect){r.x + 22, r.y + 38, r.w - 44, 1},
                  theme->border);
    if (line1 != NULL) {
        gx_text_fit(surface, r.x + 22, r.y + 52, r.w - 44, line1, 1,
                     theme->dim);
    }
    if (line2 != NULL) {
        gx_text_fit(surface, r.x + 22, r.y + 68, r.w - 44, line2, 1,
                     theme->dim);
    }
}

void gx_dialog_button(struct gfx_surface *surface, struct gfx_rect r,
                      const char *label, bool primary, bool hot,
                      const struct gx_theme *theme) {
    uint32_t fill = primary ? theme->accent
                            : (hot ? theme->hot : theme->button);
    gx_round(surface, r, DS_RADIUS_BUTTON, fill);
    if (!primary) {
        gx_round_outline(surface, r, DS_RADIUS_BUTTON, theme->border);
    }
    int32_t width = gfx_text_width(label, 1);
    gfx_text(surface, r.x + (r.w - width) / 2, r.y + (r.h - 8) / 2, label, 1,
             primary ? 0xFFFFFFu : theme->text);
}

void gx_stat_card(struct gfx_surface *surface, struct gfx_rect r,
                  const char *label, const char *value, uint32_t accent,
                  uint32_t permille, const struct gx_theme *theme) {
    gx_card(surface, r, theme);
    gfx_fill_rect(surface, (struct gfx_rect){r.x + 18, r.y + 18, 3, 14},
                  accent);
    gfx_text_tracked(surface, r.x + 30, r.y + 18, label, 1, 0, theme->dim);
    gfx_text(surface, r.x + 18, r.y + 40, value, 2, theme->text);
    if (permille <= 1000) {
        struct gfx_rect bar = {r.x + 18, r.y + r.h - 26, r.w - 36, 6};
        gx_progress(surface, bar, permille, theme);
    }
}

void gx_sparkline(struct gfx_surface *surface, struct gfx_rect r,
                  const uint32_t *values, uint32_t count, uint32_t maximum,
                  uint32_t accent, const struct gx_theme *theme) {
    if (count < 2 || r.w < 8 || r.h < 8) {
        return;
    }
    if (maximum == 0) {
        maximum = 1;
    }
    /* A hairline baseline, then the samples joined by one pixel lines:
     * the plot is the real history the application collected. */
    gfx_fill_rect(surface, (struct gfx_rect){r.x, r.y + r.h - 1, r.w, 1},
                  theme->border);
    int32_t previous_x = r.x;
    int32_t previous_y = r.y + r.h - 1 -
                         (int32_t)((uint64_t)values[0] * (uint64_t)(r.h - 4) /
                                   (uint64_t)maximum);
    for (uint32_t index = 1; index < count; index++) {
        int32_t x = r.x + (int32_t)((uint64_t)index * (uint64_t)(r.w - 1) /
                                    (uint64_t)(count - 1));
        uint32_t value = values[index] > maximum ? maximum : values[index];
        int32_t y = r.y + r.h - 1 -
                    (int32_t)((uint64_t)value * (uint64_t)(r.h - 4) /
                              (uint64_t)maximum);
        if (previous_y < y) {
            int32_t swap = previous_y;
            previous_y = y;
            y = swap;
        }
        gfx_line(surface, previous_x, previous_y, x, y, 1, accent);
        gfx_line(surface, previous_x, y, x, previous_y, 1, accent);
        previous_x = x;
    }
}

void gx_notification(struct gfx_surface *surface, struct gfx_rect r,
                     enum gx_icon_kind icon, const char *title,
                     const char *body, const struct gx_theme *theme) {
    if (shadow_room(surface, r)) {
        gx_shadow(surface, r, DS_RADIUS_CARD, 8, 100);
    }
    gx_round(surface, r, DS_RADIUS_CARD, theme->floating);
    gx_round_outline(surface, r, DS_RADIUS_CARD, theme->border);
    gfx_fill_rect(surface, (struct gfx_rect){r.x + 1, r.y + 10, 3, r.h - 20},
                  theme->accent);
    gx_icon(surface, r.x + 18, r.y + (r.h - 20) / 2, 20, icon, theme->cyan);
    gx_text_fit(surface, r.x + 48, r.y + 16, r.w - 62, title, 1, theme->text);
    gx_text_fit(surface, r.x + 48, r.y + 34, r.w - 62, body, 1, theme->dim);
}

void gx_wallpaper_under(struct gx_window *window, int32_t screen_w,
                        int32_t screen_h) {
    if (window == NULL || !window->used) {
        return;
    }
    /* The surface is filled with the wallpaper that lives at the window's
     * own screen position, as the server reported it in CREATED: a
     * floating panel's corners then show the pixels the server painted
     * behind it. */
    wallpaper_sample(&window->surface, window->x, window->y, screen_w,
                     screen_h);
}

/*
 * A shadow needs room to fall. A panel that fills its whole window has none:
 * the shadow layers would be cut into square patches at the window's corners,
 * which is what a dark notch in a rounded corner looks like. Only draw it when
 * the surface carries a margin around the pane.
 */
static bool shadow_room(const struct gfx_surface *surface, struct gfx_rect r) {
    int32_t margin = 12;
    return r.x >= margin && r.y >= margin &&
           r.x + r.w + margin <= surface->width &&
           r.y + r.h + margin + DS_SHADOW_OFFSET <= surface->height;
}

void gx_glass(struct gfx_surface *surface, struct gfx_rect r, int32_t radius,
              uint8_t alpha, const struct gx_theme *theme) {
    if (shadow_room(surface, r)) {
        gx_shadow(surface, r, radius, 10, 120);
    }
    gfx_round_rect_alpha(surface, r, radius, theme->glass, alpha);
    gfx_round_rect_alpha(surface, r, radius, theme->floating,
                         (uint8_t)(alpha / 3));

    /* The top edge catches the light: one blended highlight across the
     * straight part of the top border, shorter than the pane so it reads as
     * a reflection rather than a second border. */
    int32_t inset = radius + 10;
    if (r.w > 2 * inset) {
        gfx_fill_rect_alpha(surface,
                            (struct gfx_rect){r.x + inset, r.y + 1,
                                              r.w - 2 * inset, 1},
                            theme->glass_edge, 120);
    }
    gx_round_outline(surface, r, radius,
                     gfx_blend(theme->glass_edge, theme->border, 130));
}

void gx_app_icon(struct gfx_surface *surface, int32_t x, int32_t y,
                 int32_t size, enum gx_icon_kind kind) {
    if (size < 8) {
        return;
    }
    uint32_t top = DS_ACCENT;
    uint32_t bottom = DS_ACCENT_DEEP;
    uint32_t glyph = 0xFFFFFFu;
    switch (kind) {
        case GX_ICON_FOLDER:
            top = 0x62C8E8u;
            bottom = 0x2E7FC8u;
            break;
        case GX_ICON_GEAR:
            top = 0x8D93A8u;
            bottom = 0x4A5268u;
            break;
        case GX_ICON_ACTIVITY:
            top = 0x5EE0B2u;
            bottom = 0x1E8E76u;
            break;
        case GX_ICON_TERMINAL:
            top = 0x2B3648u;
            bottom = 0x121A26u;
            glyph = 0x6BE3A8u;
            break;
        case GX_ICON_CALC:
            top = 0xF2B36Au;
            bottom = 0xD27B2Cu;
            break;
        case GX_ICON_EDITOR:
            top = 0x7E8CFFu;
            bottom = 0x4249C8u;
            break;
        case GX_ICON_LEAF:
            top = 0x7FC4FFu;
            bottom = 0x2F6BD6u;
            break;
        default:
            break;
    }

    struct gfx_rect tile = {x, y, size, size};
    int32_t radius = size / 4;
    gfx_round_rect(surface, tile, radius, bottom);
    for (int32_t row = 0; row < size * 6 / 10; row++) {
        int32_t inset = row < radius ? radius - gfx_isqrt((uint64_t)((int64_t)radius * radius - (int64_t)(radius - row) * (radius - row))) : 0;
        gfx_fill_rect(surface,
                      (struct gfx_rect){x + inset, y + row,
                                        size - 2 * inset, 1},
                      gfx_blend(top, bottom, (uint32_t)row * 255u / (uint32_t)(size * 6 / 10)));
    }
    /* A quiet specular sheen across the top third. */
    gfx_fill_rect_alpha(surface,
                        (struct gfx_rect){x + radius / 2, y + 2,
                                          size - radius, size / 5},
                        0xFFFFFFu, 26);
    int32_t glyph_size = size * 52 / 100;
    gx_icon(surface, x + (size - glyph_size) / 2,
            y + (size - glyph_size) / 2, glyph_size, kind, glyph);
}

void gx_menu_row(struct gfx_surface *surface, struct gfx_rect r,
                 const char *label, const char *shortcut, bool enabled,
                 bool hot, const struct gx_theme *theme) {
    if (enabled && hot) {
        gx_round(surface, r, 6, theme->accent);
    }
    uint32_t colour = !enabled ? theme->dim : (hot ? 0xFFFFFFu : theme->text);
    gfx_text(surface, r.x + 12, r.y + (r.h - 8) / 2, label, 1, colour);
    if (shortcut != NULL && shortcut[0] != '\0') {
        int32_t width = gfx_text_width(shortcut, 1);
        gfx_text(surface, r.x + r.w - width - 12, r.y + (r.h - 8) / 2,
                 shortcut, 1, hot && enabled ? 0xE9F1FFu : theme->dim);
    }
}

void gx_segment(struct gfx_surface *surface, struct gfx_rect r,
                const char *label, bool active, bool hot,
                const struct gx_theme *theme) {
    uint32_t fill = active ? theme->accent : (hot ? theme->hot : theme->button);
    gx_round(surface, r, 7, fill);
    if (!active) {
        gx_round_outline(surface, r, 7, theme->border);
    }
    int32_t width = gfx_text_width(label, 1);
    gfx_text(surface, r.x + (r.w - width) / 2, r.y + (r.h - 8) / 2, label, 1,
             active ? 0xFFFFFFu : theme->text);
}
