/*
 * EchOS — the graphics server (Milestone 20).
 *
 * This is an ordinary ring 3 program. It owns the screen because the kernel
 * hands the framebuffer to the process it started as the server, and to no
 * other process. Everything the desktop used to do inside the kernel happens
 * here instead:
 *
 *   compositor   wallpaper, windows in z-order, shadows and decorations,
 *                clipped partial redraws and a save-under cursor;
 *   window manager  create, destroy, move, resize, focus, raise, maximise;
 *   input router  the PS/2 events are turned into window events for the
 *                focused window, with client coordinates.
 *
 * Applications never draw into the screen: they draw into a shared surface
 * the server maps read-only (the server never writes it, the client never
 * writes anything else) and the server composes it. A client can only change
 * a window it created, and the desktop shell -- the first client to connect
 * -- is the only process allowed to raise another application's windows.
 *
 * A client that exits is removed by the kernel's notification, never by
 * trusting the client to clean up after itself; every message is validated
 * before it changes anything, so a malformed request cannot crash the
 * compositor.
 */

#include <echos/gui.h>
#include <echos/unistd.h>
#include <echos/errno.h>
#include <echos/runtime.h>

#define SERVER_WINDOWS 16
#define TITLE_HEIGHT   24
#define BORDER          1
#define SHADOW_OFFSET   4
#define MIN_CLIENT_W   64
#define MIN_CLIENT_H   32
#define CURSOR_W       12
#define CURSOR_H       18
#define DAMAGE_MAX     24
#define CLOSE_BOX      16
#define MAX_BOX        16

#define COLOR_WALL_TOP     0x0C1220u
#define COLOR_WALL_BOTTOM  0x1A2C42u
#define COLOR_FRAME        0x0A0F16u
#define COLOR_TITLE        0x18222Eu
#define COLOR_TITLE_FOCUS  0x22344Au
#define COLOR_TEXT         0xE6EDF3u
#define COLOR_TEXT_DIM     0x8C9AABu
#define COLOR_BORDER       0x1B2634u
#define COLOR_ACCENT       0x4C8DFFu
#define COLOR_CLOSE        0xD06A6Au

struct server_window {
    bool used;
    uint32_t id;
    uint32_t owner;
    char title[48];
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
    struct gfx_surface client;
    uint64_t shm_bytes;
    uint32_t shm_id;
    bool maximized;
    bool visible;
    struct gfx_rect restore;
};

static struct server_window windows[SERVER_WINDOWS];
static int32_t order[SERVER_WINDOWS]; /* slot indexes, bottom to top */
static uint32_t order_count;
static uint32_t next_id = 1;
static uint32_t desktop_pid;
static struct gfx_surface screen;
static struct echos_screeninfo display;
static int32_t cursor_x;
static int32_t cursor_y;
static uint32_t saved_under[CURSOR_W * CURSOR_H];
static int32_t saved_x;
static int32_t saved_y;
static bool cursor_saved;
static uint32_t buttons;
static uint32_t modifiers;
static struct gfx_rect damages[DAMAGE_MAX];
static uint32_t damage_count;
static uint64_t frames;

#define MOD_CTRL  0x04u
#define MOD_ALT   0x08u

static const uint8_t cursor_shape[CURSOR_H] = {
    0x80, 0xC0, 0xE0, 0xF0, 0xF8, 0xFC, 0xFE, 0xFF,
    0xF8, 0xF8, 0xE0, 0xE0, 0xC0, 0xC0, 0x80, 0x80,
    0x00, 0x00,
};

static void zero(void *data, uint64_t length) {
    uint8_t *bytes = data;
    for (uint64_t index = 0; index < length; index++) {
        bytes[index] = 0;
    }
}

static void copy_text(char *destination, uint32_t capacity,
                      const char *source) {
    uint32_t index = 0;
    while (index + 1 < capacity && source[index] != '\0') {
        destination[index] = source[index];
        index++;
    }
    destination[index] = '\0';
}

/* Sanitise a title from a client: control characters would be drawn as
 * garbage and a missing terminator would run into the next field. */
static void copy_title(char *destination, uint32_t capacity,
                       const char *source) {
    uint32_t index = 0;
    while (index + 1 < capacity && source[index] != '\0') {
        char ch = source[index];
        destination[index] = (ch >= 32 && ch < 127) ? ch : '?';
        index++;
    }
    destination[index] = '\0';
}

static uint32_t blend(uint32_t dst, uint32_t src, uint32_t alpha) {
    return gfx_blend(dst, src, alpha);
}

/* ------------------------------------------------------------------------- */
/* Geometry                                                                   */
/* ------------------------------------------------------------------------- */

static struct gfx_rect frame_rect(const struct server_window *w) {
    return (struct gfx_rect){w->x - BORDER, w->y - TITLE_HEIGHT - BORDER,
                             w->width + 2 * BORDER,
                             w->height + TITLE_HEIGHT + 2 * BORDER};
}

static struct gfx_rect close_rect(const struct server_window *w) {
    return (struct gfx_rect){w->x + w->width - CLOSE_BOX - 6,
                             w->y - TITLE_HEIGHT + (TITLE_HEIGHT - CLOSE_BOX) / 2,
                             CLOSE_BOX, CLOSE_BOX};
}

static struct gfx_rect max_rect(const struct server_window *w) {
    return (struct gfx_rect){w->x + w->width - CLOSE_BOX - MAX_BOX - 12,
                             w->y - TITLE_HEIGHT + (TITLE_HEIGHT - MAX_BOX) / 2,
                             MAX_BOX, MAX_BOX};
}

static struct gfx_rect client_rect(const struct server_window *w) {
    return (struct gfx_rect){w->x, w->y, w->width, w->height};
}

/* ------------------------------------------------------------------------- */
/* Damage and painting                                                        */
/* ------------------------------------------------------------------------- */

static void add_damage(struct gfx_rect r) {
    if (gfx_rect_empty(r)) {
        return;
    }
    /*
     * Every rectangle is grown by the decorations and the drop shadow before
     * it is clipped: a window's shadow reaches SHADOW_OFFSET pixels past its
     * frame, and a damage region that stopped at the frame would leave a thin
     * dark outline behind after a move that the wallpaper never repaints.
     */
    r.x -= SHADOW_OFFSET + BORDER + 2;
    r.y -= SHADOW_OFFSET + BORDER + 2;
    r.w += 2 * (SHADOW_OFFSET + BORDER + 2);
    r.h += 2 * (SHADOW_OFFSET + BORDER + 2);
    struct gfx_rect bounds = {0, 0, screen.width, screen.height};
    r = gfx_intersect(r, bounds);
    if (gfx_rect_empty(r)) {
        return;
    }
    if (damage_count >= DAMAGE_MAX) {
        /* Too many rectangles: repaint everything rather than lose one. */
        damages[0] = bounds;
        damage_count = 1;
        return;
    }
    damages[damage_count++] = r;
}

static void paint_wallpaper(struct gfx_rect r) {
    if (r.h <= 0) {
        return;
    }
    for (int32_t row = 0; row < r.h; row++) {
        int32_t y = r.y + row;
        uint32_t alpha = (uint32_t)((int64_t)y * 255 /
                                    (screen.height > 1 ? screen.height - 1 : 1));
        gfx_fill_rect(&screen, (struct gfx_rect){r.x, y, r.w, 1},
                      blend(COLOR_WALL_TOP, COLOR_WALL_BOTTOM, alpha));
    }
}

static void paint_window(const struct server_window *w) {
    struct gfx_rect frame = frame_rect(w);

    /* Shadow: a soft offset rectangle under the frame. */
    gfx_fill_rect_alpha(&screen,
                        (struct gfx_rect){frame.x + SHADOW_OFFSET,
                                          frame.y + SHADOW_OFFSET, frame.w,
                                          frame.h},
                        0x000000u, 90);

    gfx_fill_rect(&screen, frame, COLOR_FRAME);
    gfx_fill_rect(&screen,
                  (struct gfx_rect){w->x, w->y - TITLE_HEIGHT, w->width,
                                    TITLE_HEIGHT},
                  w->owner == desktop_pid ? COLOR_TITLE : COLOR_TITLE_FOCUS);
    /* The title bar of the focused window is the brighter one; a client that
     * is not the focused window is dimmed, which is how the user can tell
     * where the keyboard goes. */
    bool focused = order_count != 0 &&
                   windows[order[order_count - 1]].id == w->id;
    if (!focused) {
        gfx_fill_rect_alpha(&screen,
                            (struct gfx_rect){w->x, w->y - TITLE_HEIGHT,
                                              w->width, TITLE_HEIGHT},
                            0x000000u, 70);
    }

    gfx_text(&screen, w->x + 8, w->y - TITLE_HEIGHT + 8, w->title, 1,
             focused ? COLOR_TEXT : COLOR_TEXT_DIM);

    struct gfx_rect close = close_rect(w);
    gfx_fill_rect(&screen, close, COLOR_CLOSE);
    gfx_text(&screen, close.x + 5, close.y + 4, "x", 1, 0xFFFFFFu);

    struct gfx_rect maximize = max_rect(w);
    gfx_outline(&screen, maximize, 1, COLOR_TEXT_DIM);
    if (w->maximized) {
        gfx_fill_rect(&screen,
                      (struct gfx_rect){maximize.x + 2, maximize.y + 2,
                                        maximize.w - 4, maximize.h - 4},
                      COLOR_TEXT_DIM);
    }

    /* The client surface is read, never written: a client cannot paint over
     * its own frame, and it cannot touch another window at all. */
    gfx_blit(&screen, w->x, w->y, &w->client);

    gfx_outline(&screen, frame, 1,
                focused ? COLOR_ACCENT : COLOR_BORDER);
}

static void paint_rect(struct gfx_rect r) {
    paint_wallpaper(r);
    for (uint32_t index = 0; index < order_count; index++) {
        struct server_window *w = &windows[order[index]];
        if (!w->used || !w->visible) {
            continue;
        }
        if (!gfx_rect_overlap(frame_rect(w), r)) {
            continue;
        }
        paint_window(w);
    }
}

/* ------------------------------------------------------------------------- */
/* Cursor                                                                     */
/* ------------------------------------------------------------------------- */

static void cursor_draw(void) {
    if (cursor_saved) {
        return;
    }
    saved_x = cursor_x;
    saved_y = cursor_y;
    for (int32_t row = 0; row < CURSOR_H; row++) {
        for (int32_t column = 0; column < CURSOR_W; column++) {
            int32_t x = cursor_x + column;
            int32_t y = cursor_y + row;
            uint32_t index = (uint32_t)row * CURSOR_W + (uint32_t)column;
            if (x >= 0 && y >= 0 && x < screen.width && y < screen.height) {
                saved_under[index] =
                    screen.pixels[(uint64_t)y * (uint64_t)screen.stride +
                                  (uint64_t)x];
            } else {
                saved_under[index] = 0;
            }
        }
    }
    for (int32_t row = 0; row < CURSOR_H; row++) {
        uint8_t bits = cursor_shape[row];
        for (int32_t column = 0; column < CURSOR_W; column++) {
            if (!(bits & (0x80u >> column))) {
                continue;
            }
            int32_t x = cursor_x + column;
            int32_t y = cursor_y + row;
            if (x < 0 || y < 0 || x >= screen.width || y >= screen.height) {
                continue;
            }
            screen.pixels[(uint64_t)y * (uint64_t)screen.stride + (uint64_t)x] =
                0xFFFFFFu;
        }
    }
    cursor_saved = true;
}

static void cursor_erase(void) {
    if (!cursor_saved) {
        return;
    }
    for (int32_t row = 0; row < CURSOR_H; row++) {
        for (int32_t column = 0; column < CURSOR_W; column++) {
            int32_t x = saved_x + column;
            int32_t y = saved_y + row;
            if (x < 0 || y < 0 || x >= screen.width || y >= screen.height) {
                continue;
            }
            uint32_t index = (uint32_t)row * CURSOR_W + (uint32_t)column;
            screen.pixels[(uint64_t)y * (uint64_t)screen.stride + (uint64_t)x] =
                saved_under[index];
        }
    }
    cursor_saved = false;
}

static void render(void) {
    if (damage_count == 0) {
        return;
    }
    cursor_erase();
    for (uint32_t index = 0; index < damage_count; index++) {
        paint_rect(damages[index]);
    }
    damage_count = 0;
    frames++;
    cursor_draw();
}

/* ------------------------------------------------------------------------- */
/* Protocol                                                                   */
/* ------------------------------------------------------------------------- */

static void post_event(const struct server_window *w, uint32_t kind,
                       uint32_t key, uint32_t mods, uint32_t pressed,
                       int32_t client_x, int32_t client_y, uint32_t character) {
    struct echos_gfx_msg message;
    zero(&message, sizeof(message));
    message.type = ECHOS_GFX_EVENT;
    message.window = w->id;
    message.flags = (pressed << 8) | kind;
    message.key = key;
    message.mods = mods;
    message.x = client_x;
    message.y = client_y;
    message.character = character;
    (void)msg_send((int)w->owner, &message, sizeof(message));
}

static void reply_created(uint32_t pid, uint32_t id, uint32_t shm_id,
                          uint64_t shm_bytes, int32_t width, int32_t height) {
    struct echos_gfx_msg message;
    zero(&message, sizeof(message));
    message.type = ECHOS_GFX_CREATED;
    message.window = id;
    message.shm_id = shm_id;
    message.shm_bytes = (uint32_t)shm_bytes;
    message.width = width;
    message.height = height;
    (void)msg_send((int)pid, &message, sizeof(message));
}

static struct server_window *window_by_id(uint32_t id) {
    for (uint32_t index = 0; index < SERVER_WINDOWS; index++) {
        if (windows[index].used && windows[index].id == id) {
            return &windows[index];
        }
    }
    return NULL;
}

static bool owned_by(const struct server_window *w, uint32_t pid) {
    return w != NULL && w->owner == pid;
}

static void order_remove(const struct server_window *w) {
    for (uint32_t index = 0; index < order_count; index++) {
        if (order[index] == (int32_t)(w - windows)) {
            for (uint32_t move = index + 1; move < order_count; move++) {
                order[move - 1] = order[move];
            }
            order_count--;
            return;
        }
    }
}

static void order_push(struct server_window *w) {
    order_remove(w);
    if (order_count < SERVER_WINDOWS) {
        order[order_count++] = (int32_t)(w - windows);
    }
    add_damage(frame_rect(w));
}

static void focus_next(void);

static struct server_window *focused_window(void) {
    if (order_count == 0) {
        return NULL;
    }
    for (uint32_t index = order_count; index > 0; index--) {
        struct server_window *w = &windows[order[index - 1]];
        if (w->used && w->visible) {
            return w;
        }
    }
    return NULL;
}

static void focus_window(struct server_window *w) {
    if (w == NULL || !w->used) {
        return;
    }
    struct server_window *previous = focused_window();
    if (previous != NULL && previous != w) {
        post_event(previous, ECHOS_GFX_EV_BLUR, 0, 0, 0, 0, 0, 0);
        add_damage(frame_rect(previous));
    }
    order_remove(w);
    if (order_count < SERVER_WINDOWS) {
        order[order_count++] = (int32_t)(w - windows);
    }
    if (previous != w) {
        post_event(w, ECHOS_GFX_EV_FOCUS, 0, 0, 0, 0, 0, 0);
        printf("GfxServer  : focus -> window %u ('%s')\n", w->id, w->title);
    }
    add_damage(frame_rect(w));
}

static struct server_window *hit_test(int32_t x, int32_t y) {
    for (uint32_t index = order_count; index > 0; index--) {
        struct server_window *w = &windows[order[index - 1]];
        if (w->used && w->visible && gfx_rect_contains(frame_rect(w), x, y)) {
            return w;
        }
    }
    return NULL;
}

static void remove_window(struct server_window *w) {
    if (w == NULL || !w->used) {
        return;
    }
    add_damage(frame_rect(w));
    order_remove(w);
    if (w->client.pixels != NULL) {
        munmap(w->client.pixels, w->shm_bytes);
        w->client.pixels = NULL;
    }
    printf("GfxServer  : window %u ('%s') closed\n", w->id, w->title);
    w->used = false;
    w->id = 0;
    if (order_count != 0) {
        focus_window(&windows[order[order_count - 1]]);
    }
}

static void remove_windows_of(uint32_t pid) {
    uint32_t removed = 0;
    for (uint32_t index = 0; index < SERVER_WINDOWS; index++) {
        if (windows[index].used && windows[index].owner == pid) {
            remove_window(&windows[index]);
            removed++;
        }
    }
    if (removed != 0) {
        printf("GfxServer  : client pid %u exited, %u window(s) removed\n",
                pid, removed);
    }
    if (pid == desktop_pid) {
        desktop_pid = 0;
    }
}

static void handle_create(uint32_t pid, const struct echos_gfx_msg *message) {
    int32_t width = message->width;
    int32_t height = message->height;
    if (width < MIN_CLIENT_W || height < MIN_CLIENT_H ||
        width > screen.width || height > screen.height) {
        printf("GfxServer  : refused a window of %dx%d from pid %u\n", width,
                height, pid);
        return;
    }
    if ((uint64_t)width * (uint64_t)height > (uint64_t)screen.width *
                                                  (uint64_t)screen.height) {
        return;
    }

    struct server_window *slot = NULL;
    for (uint32_t index = 0; index < SERVER_WINDOWS; index++) {
        if (!windows[index].used) {
            slot = &windows[index];
            break;
        }
    }
    if (slot == NULL) {
        printf("GfxServer  : refused a window from pid %u, no slot\n", pid);
        return;
    }

    uint64_t bytes = (uint64_t)width * 4ULL * (uint64_t)height;
    int shm = shm_create("surface", (size_t)bytes);
    if (shm < 0) {
        printf("GfxServer  : no memory for a %dx%d surface\n", width, height);
        return;
    }
    void *base = NULL;
    if (shm_attach(shm, &base) != 0 || base == NULL) {
        printf("GfxServer  : could not map a new surface\n");
        return;
    }

    zero(slot, sizeof(*slot));
    slot->used = true;
    slot->visible = true;
    slot->id = next_id++;
    slot->owner = pid;
    copy_title(slot->title, sizeof(slot->title), message->title);
    if (slot->title[0] == '\0') {
        copy_text(slot->title, sizeof(slot->title), "window");
    }
    slot->width = width;
    slot->height = height;
    slot->shm_id = (uint32_t)shm;
    slot->shm_bytes = bytes;
    gfx_wrap(&slot->client, base, width, height, width);
    gfx_fill(&slot->client, 0x11161Eu);

    /* A cascade that stays inside the screen, so a new window never starts
     * entirely off-screen. */
    slot->x = 64 + (int32_t)((slot->id % 5) * 32);
    slot->y = 96 + (int32_t)((slot->id % 5) * 28);
    if (slot->x + width > screen.width) {
        slot->x = screen.width - width;
    }
    if (slot->y + height - TITLE_HEIGHT > screen.height) {
        slot->y = screen.height - height;
    }
    if (slot->x < 0) {
        slot->x = 0;
    }
    if (slot->y < TITLE_HEIGHT) {
        slot->y = TITLE_HEIGHT;
    }

    reply_created(pid, slot->id, slot->shm_id, slot->shm_bytes, width, height);
    order_push(slot);
    focus_window(slot);
    printf("GfxServer  : window %u '%s' from pid %u (%dx%d)\n", slot->id,
            slot->title, pid, width, height);
}

static void handle_message(uint32_t pid, const struct echos_gfx_msg *message) {
    switch (message->type) {
        case ECHOS_GFX_HELLO: {
            if (desktop_pid == 0) {
                desktop_pid = pid;
                printf("GfxServer  : desktop shell is pid %u\n", pid);
            }
            struct echos_gfx_msg reply;
            zero(&reply, sizeof(reply));
            reply.type = ECHOS_GFX_HELLO_ACK;
            reply.width = screen.width;
            reply.height = screen.height;
            (void)msg_send((int)pid, &reply, sizeof(reply));
            break;
        }

        case ECHOS_GFX_CREATE:
            handle_create(pid, message);
            break;

        case ECHOS_GFX_DESTROY: {
            struct server_window *w = window_by_id(message->window);
            if (!owned_by(w, pid)) {
                /* Only the creator can close a window. */
                break;
            }
            remove_window(w);
            break;
        }

        case ECHOS_GFX_PRESENT: {
            struct server_window *w = window_by_id(message->window);
            if (!owned_by(w, pid)) {
                break;
            }
            add_damage(client_rect(w));
            break;
        }

        case ECHOS_GFX_VISIBLE: {
            struct server_window *w = window_by_id(message->window);
            if (!owned_by(w, pid)) {
                break;
            }
            bool visible = message->flags != 0;
            if (w->visible == visible) {
                break;
            }
            add_damage(frame_rect(w));
            w->visible = visible;
            if (!visible && focused_window() == w) {
                focus_next();
            }
            if (visible) {
                focus_window(w);
            }
            break;
        }

        case ECHOS_GFX_CONFIGURE: {
            struct server_window *w = window_by_id(message->window);
            if (!owned_by(w, pid)) {
                break;
            }
            /* A CONFIGURE carries either a position or a visible size. The
             * buffer the client draws into is a fixed rectangle; resizing
             * the window only changes how much of it is shown. */
            if (message->width > 0 && message->height > 0) {
                if (message->width < MIN_CLIENT_W ||
                    message->height < MIN_CLIENT_H ||
                    message->width > w->width ||
                    message->height > w->height) {
                    printf("GfxServer  : refused a resize to %dx%d\n",
                           message->width, message->height);
                    break;
                }
                add_damage(frame_rect(w));
                w->width = message->width;
                w->height = message->height;
                add_damage(frame_rect(w));
                break;
            }
            struct gfx_rect old_frame = frame_rect(w);
            int32_t x = message->x;
            int32_t y = message->y;
            if (x < -w->width + 40) {
                x = -w->width + 40;
            }
            if (x > screen.width - 40) {
                x = screen.width - 40;
            }
            if (y < 0) {
                y = 0;
            }
            if (y > screen.height - TITLE_HEIGHT) {
                y = screen.height - TITLE_HEIGHT;
            }
            if (x != w->x || y != w->y) {
                add_damage(old_frame);
                w->x = x;
                w->y = y;
                order_push(w);
            }
            break;
        }

        case ECHOS_GFX_TITLE: {
            struct server_window *w = window_by_id(message->window);
            if (!owned_by(w, pid)) {
                break;
            }
            if (message->title[0] == '\0') {
                break; /* an empty title is refused, not drawn as nothing */
            }
            copy_title(w->title, sizeof(w->title), message->title);
            add_damage(frame_rect(w));
            break;
        }

        case ECHOS_GFX_RAISE: {
            struct server_window *w = window_by_id(message->window);
            if (!owned_by(w, pid)) {
                break;
            }
            focus_window(w);
            break;
        }

        case ECHOS_GFX_ACTIVATE: {
            /* Taskbar activation: only the desktop shell may raise another
             * application's window. */
            if (pid != desktop_pid) {
                printf("GfxServer  : refused activation from pid %u\n", pid);
                break;
            }
            uint32_t target = message->window;
            struct server_window *best = NULL;
            for (uint32_t index = 0; index < order_count; index++) {
                struct server_window *w = &windows[order[index]];
                if (w->used && w->owner == target) {
                    best = w;
                }
            }
            if (best != NULL) {
                focus_window(best);
            }
            break;
        }

        case ECHOS_GFX_PING:
            break;

        default:
            printf("GfxServer  : ignored message %u from pid %u\n",
                    message->type, pid);
            break;
    }
}

/* ------------------------------------------------------------------------- */
/* Input                                                                      */
/* ------------------------------------------------------------------------- */

static void clamp_cursor(void) {
    if (cursor_x < 0) {
        cursor_x = 0;
    }
    if (cursor_y < 0) {
        cursor_y = 0;
    }
    if (cursor_x >= screen.width) {
        cursor_x = screen.width - 1;
    }
    if (cursor_y >= screen.height) {
        cursor_y = screen.height - 1;
    }
}

static void add_cursor_damage(void) {
    add_damage((struct gfx_rect){cursor_x, cursor_y, CURSOR_W, CURSOR_H});
}

/* Window drag state, kept by the server: the client is told about a move
 * only through its frame position changing, which is what a window manager
 * does. */
static struct server_window *drag_window;
static bool drag_move;
static bool drag_resize;
static int32_t drag_dx;
static int32_t drag_dy;

static void move_window(struct server_window *w, int32_t x, int32_t y) {
    if (x > screen.width - 40) {
        x = screen.width - 40;
    }
    if (y > screen.height - TITLE_HEIGHT) {
        y = screen.height - TITLE_HEIGHT;
    }
    if (y < 0) {
        y = 0;
    }
    add_damage(frame_rect(w));
    w->x = x;
    w->y = y;
    add_damage(frame_rect(w));
}

static void resize_window(struct server_window *w, int32_t width,
                          int32_t height) {
    if (width < MIN_CLIENT_W) {
        width = MIN_CLIENT_W;
    }
    if (height < MIN_CLIENT_H) {
        height = MIN_CLIENT_H;
    }
    if (w->x + width > screen.width) {
        width = screen.width - w->x;
    }
    if (w->y + height > screen.height) {
        height = screen.height - w->y;
    }
    if (width < MIN_CLIENT_W || height < MIN_CLIENT_H) {
        return;
    }
    add_damage(frame_rect(w));
    w->width = width;
    w->height = height;
    add_damage(frame_rect(w));
    printf("GfxServer  : window %u resized to %dx%d\n", w->id, width, height);
}

static void toggle_maximize(struct server_window *w) {
    if (!w->maximized) {
        w->restore = (struct gfx_rect){w->x, w->y, w->width, w->height};
        add_damage(frame_rect(w));
        w->x = 0;
        w->y = TITLE_HEIGHT;
        w->maximized = true;
        add_damage(frame_rect(w));
    } else {
        add_damage(frame_rect(w));
        w->x = w->restore.x;
        w->y = w->restore.y;
        w->maximized = false;
        add_damage(frame_rect(w));
    }
    printf("GfxServer  : window %u %s\n", w->id,
            w->maximized ? "maximized" : "restored");
}

static void focus_next(void) {
    if (order_count < 2) {
        return;
    }
    uint32_t top = order_count - 1;
    int32_t previous = order[top];
    for (uint32_t index = top; index > 0; index--) {
        order[index] = order[index - 1];
    }
    order[0] = previous;
    focus_window(&windows[order[order_count - 1]]);
}

static void handle_move(int32_t dx, int32_t dy) {
    add_cursor_damage();
    cursor_x += dx;
    cursor_y -= dy; /* the hardware reports positive up */
    clamp_cursor();
    add_cursor_damage();

    if (drag_window != NULL && drag_window->used) {
        if (drag_move) {
            move_window(drag_window, drag_dx + dx, drag_dy - dy);
            drag_dx += dx;
            drag_dy -= dy;
        } else if (drag_resize) {
            resize_window(drag_window, drag_window->width + dx,
                          drag_window->height - dy);
        }
        return;
    }

    if (drag_window != NULL) {
        return;
    }

    struct server_window *under = hit_test(cursor_x, cursor_y);
    if (under != NULL) {
        int32_t client_x = cursor_x - under->x;
        int32_t client_y = cursor_y - under->y;
        if (client_x >= 0 && client_y >= 0 && client_x < under->width &&
            client_y < under->height) {
            post_event(under, ECHOS_GFX_EV_MOVE, 0, buttons, 0, client_x,
                       client_y, 0);
        }
    }
}

static void handle_button(uint32_t code, bool pressed) {
    if (pressed) {
        buttons |= code;
    } else {
        buttons &= ~code;
    }
    if (code != 1) {
        return; /* only the left button drives windows and click events */
    }

    if (pressed) {
        add_cursor_damage();
        struct server_window *hit = hit_test(cursor_x, cursor_y);
        if (code == 1) {
            printf("GfxServer  : click at (%d,%d) -> %s\n", cursor_x, cursor_y,
                   hit != NULL ? hit->title : "nothing");
        }
        if (hit == NULL) {
            return;
        }
        focus_window(hit);

        if (gfx_rect_contains(close_rect(hit), cursor_x, cursor_y)) {
            post_event(hit, ECHOS_GFX_EV_CLOSE, 0, 0, 1, 0, 0, 0);
            printf("GfxServer  : window %u close requested\n", hit->id);
            return;
        }
        if (gfx_rect_contains(max_rect(hit), cursor_x, cursor_y)) {
            toggle_maximize(hit);
            return;
        }
        if (cursor_y < hit->y) {
            /* The title bar: drag the whole window. */
            drag_window = hit;
            drag_move = true;
            drag_dx = hit->x;
            drag_dy = hit->y;
            return;
        }
        int32_t client_x = cursor_x - hit->x;
        int32_t client_y = cursor_y - hit->y;
        if (client_x >= 0 && client_y >= 0 && client_x < hit->width &&
            client_y < hit->height) {
            if (client_x > hit->width - 12 && client_y > hit->height - 12) {
                drag_window = hit;
                drag_resize = true;
                return;
            }
            post_event(hit, ECHOS_GFX_EV_BUTTON, 1, buttons, 1, client_x,
                       client_y, 0);
        }
        return;
    }

    struct server_window *focused = focused_window();
    drag_window = NULL;
    drag_move = false;
    drag_resize = false;
    if (focused != NULL) {
        int32_t client_x = cursor_x - focused->x;
        int32_t client_y = cursor_y - focused->y;
        post_event(focused, ECHOS_GFX_EV_BUTTON, 1, buttons, 0, client_x,
                   client_y, 0);
    }
}

/*
 * The right button is not a window-manager button: it is delivered to the
 * window under the pointer, which is what lets the desktop's taskbar offer a
 * force-quit action without the server knowing what a taskbar is.
 */
static void handle_right_button(bool pressed) {
    if (!pressed) {
        return;
    }
    struct server_window *hit = hit_test(cursor_x, cursor_y);
    if (hit == NULL) {
        return;
    }
    int32_t client_x = cursor_x - hit->x;
    int32_t client_y = cursor_y - hit->y;
    post_event(hit, ECHOS_GFX_EV_BUTTON, 2, 2, 1, client_x, client_y, 0);
}

static void handle_key(const struct echos_input_event *event) {
    modifiers = event->modifiers;
    if (event->kind != ECHOS_INPUT_KEY) {
        return;
    }
    if (!event->pressed) {
        struct server_window *focused = focused_window();
        if (focused != NULL) {
            int32_t client_x = cursor_x - focused->x;
            int32_t client_y = cursor_y - focused->y;
            post_event(focused, ECHOS_GFX_EV_KEY, event->code, event->modifiers,
                       0, client_x, client_y, (uint8_t)event->character[0]);
        }
        return;
    }

    /* Tab cycles the focus in the server; every other key belongs to the
     * focused window. */
    if (event->code == 0x0F && (modifiers & (MOD_CTRL | MOD_ALT)) == 0) {
        focus_next();
        return;
    }

    struct server_window *focused = focused_window();
    if (focused == NULL) {
        return;
    }
    int32_t client_x = cursor_x - focused->x;
    int32_t client_y = cursor_y - focused->y;
    uint8_t character = (uint8_t)event->character[0];
    post_event(focused, ECHOS_GFX_EV_KEY, event->code, event->modifiers, 1,
               client_x, client_y, character);
    printf("GfxServer  : key %u -> window %u ('%s')\n", event->code,
            focused->id, focused->title);
}

static void handle_wheel(int32_t delta) {
    struct server_window *under = hit_test(cursor_x, cursor_y);
    if (under == NULL) {
        return;
    }
    int32_t client_x = cursor_x - under->x;
    int32_t client_y = cursor_y - under->y;
    post_event(under, ECHOS_GFX_EV_WHEEL, 0, buttons, delta > 0 ? 1u : 0u,
               client_x, client_y, 0);
}

/* ------------------------------------------------------------------------- */
/* Startup                                                                    */
/* ------------------------------------------------------------------------- */

static bool start(void) {
    if (gfx_server() != getpid()) {
        printf("GfxServer  : only the process the kernel started may draw\n");
        return false;
    }
    if (screen_info(&display) != 0) {
        printf("GfxServer  : no framebuffer to own\n");
        return false;
    }
    if (screen_map() != 0) {
        printf("GfxServer  : the kernel refused the framebuffer mapping\n");
        return false;
    }
    gfx_wrap(&screen, (void *)ECHOS_SCREEN_BASE, (int32_t)display.width,
             (int32_t)display.height, (int32_t)display.stride);

    cursor_x = screen.width / 2;
    cursor_y = screen.height / 2;

    paint_rect((struct gfx_rect){0, 0, screen.width, screen.height});
    cursor_draw();

    printf("GfxServer  : screen %dx%d, %u bits per pixel\n", screen.width,
            screen.height, display.bpp);
    printf("GfxServer  : ready, compositing in ring 3\n");
    return true;
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;
    if (!start()) {
        exit(1);
    }

    /* The graphics session starts its desktop shell; the shell is an ordinary
     * program from here on, and every application it starts is one too. */
    int shell = fork();
    if (shell == 0) {
        char *const argv[] = {"DESKTOP.ELF", NULL};
        int failed = execv("/BIN/DESKTOP.ELF", argv);
        printf("GfxServer  : could not start the desktop shell (execve %d)\n",
               failed);
        exit(127);
    }
    printf("GfxServer  : desktop shell forked as pid %d\n", shell);

    uint64_t last_check = getticks();
    for (;;) {
        struct echos_input_event event;
        while (input_poll(&event) > 0) {
            switch (event.kind) {
                case ECHOS_INPUT_MOVE:
                    handle_move(event.dx, event.dy);
                    break;
                case ECHOS_INPUT_BUTTON:
                    /* `code` is the buttons that changed: the left one
                     * drives windows and clicks, the right one is only an
                     * event for the window under the pointer. */
                    if ((event.code & 1u) != 0) {
                        handle_button(1, event.pressed != 0);
                    } else if ((event.code & 2u) != 0) {
                        handle_right_button(event.pressed != 0);
                    }
                    break;
                case ECHOS_INPUT_WHEEL:
                    handle_wheel(event.dy);
                    break;
                case ECHOS_INPUT_KEY:
                    handle_key(&event);
                    break;
                default:
                    break;
            }
        }

        struct echos_msg raw;
        while (msg_recv(&raw) > 0) {
            if (raw.from == 0) {
                /* Kernel notification: a client exited. */
                uint32_t type = 0;
                uint32_t pid = 0;
                if (raw.length >= 8) {
                    for (uint32_t index = 0; index < 4; index++) {
                        type |= (uint32_t)raw.data[index] << (8 * index);
                        pid |= (uint32_t)raw.data[4 + index] << (8 * index);
                    }
                }
                if (type == ECHOS_GFX_MSG_EXIT) {
                    remove_windows_of(pid);
                }
                continue;
            }
            if (raw.length != sizeof(struct echos_gfx_msg)) {
                continue;
            }
            struct echos_gfx_msg message;
            zero(&message, sizeof(message));
            const uint8_t *bytes = raw.data;
            uint8_t *target = (uint8_t *)&message;
            for (uint64_t index = 0; index < sizeof(message); index++) {
                target[index] = bytes[index];
            }
            handle_message(raw.from, &message);
        }

        render();

        /* Reap the desktop shell without blocking the compositor, so its exit
         * status is collected and its slot is freed. */
        uint64_t now = getticks();
        if (now - last_check >= 50) {
            last_check = now;
            uint64_t status = 0;
            if (shell > 0) {
                int reaped = waitpid_flags(shell, &status, ECHOS_WNOHANG);
                if (reaped == shell) {
                    printf("GfxServer  : desktop shell exited, status %llu\n",
                            status);
                    shell = -1;
                }
            }
        }

        sleep_ms(2);
    }
}
