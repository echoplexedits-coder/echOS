/*
 * EchOS — the graphics server (Design edition).
 *
 * This is an ordinary ring 3 program. It owns the screen because the kernel
 * hands the framebuffer to the process it started as the server, and to no
 * other process. Everything the desktop used to do inside the kernel happens
 * here instead:
 *
 *   compositor   the wallpaper, windows in z-order, rounded frames, soft
 *                shadows, title bars with their controls, a clipped partial
 *                redraw and a save-under cursor;
 *   window manager  create, destroy, move, resize, focus, raise, maximise,
 *                minimise and restore;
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
 *
 * The visual language comes from <echos/design.h> and the wallpaper from
 * <echos/wallpaper.h>, the same tokens and the same pixels the desktop
 * shell samples for the corners of its floating panels.
 */

#include <echos/gui.h>
#include <echos/unistd.h>
#include <echos/errno.h>
#include <echos/runtime.h>

#define SERVER_WINDOWS 16
#define TITLE_HEIGHT   DS_TITLE_HEIGHT
#define BORDER         DS_BORDER_WIDTH
#define RADIUS         DS_RADIUS_WINDOW
#define SHADOW_OFFSET  DS_SHADOW_OFFSET
#define SHADOW_SPREAD  DS_SHADOW_SPREAD
#define MIN_CLIENT_W   64
#define MIN_CLIENT_H   32
#define CURSOR_W       12
#define CURSOR_H       18
#define DAMAGE_MAX     24
#define CONTROL_BOX    20
#define CONTROL_RADIUS  5

/* The stat pieces: every pixel count is a real rectangle the compositor
 * repainted, not a guess. */
#define STATS_FRAMES   512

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
    int32_t client_width;
    int32_t client_height;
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
static uint64_t painted_pixels;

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

/* ------------------------------------------------------------------------- */
/* Geometry                                                                   */
/* ------------------------------------------------------------------------- */

static struct gfx_rect client_rect(const struct server_window *w) {
    return (struct gfx_rect){w->x, w->y, w->width, w->height};
}

/* The desktop shell's own windows are undecorated: the shell draws its
 * own rounded floating panels, so a title bar and controls would be a
 * second frame around a frame. Every other window gets the compositor's
 * frame. */
static bool decorated(const struct server_window *w) {
    return w->owner != desktop_pid;
}

/* The frame is the title bar and the client area, with the one pixel border
 * around both: the rounded shape the compositor draws. */
static struct gfx_rect frame_rect(const struct server_window *w) {
    if (!decorated(w)) {
        return client_rect(w);
    }
    return (struct gfx_rect){w->x - BORDER, w->y - TITLE_HEIGHT - BORDER,
                             w->width + 2 * BORDER,
                             w->height + TITLE_HEIGHT + 2 * BORDER};
}

static int32_t close_centre_x(const struct server_window *w) {
    return w->x + w->width - 18;
}

static int32_t control_centre_y(const struct server_window *w) {
    return w->y - TITLE_HEIGHT / 2;
}

static struct gfx_rect close_rect(const struct server_window *w) {
    return (struct gfx_rect){close_centre_x(w) - CONTROL_BOX / 2,
                             control_centre_y(w) - CONTROL_BOX / 2,
                             CONTROL_BOX, CONTROL_BOX};
}

static struct gfx_rect maximise_rect(const struct server_window *w) {
    return (struct gfx_rect){close_centre_x(w) - 22 - CONTROL_BOX / 2,
                             control_centre_y(w) - CONTROL_BOX / 2,
                             CONTROL_BOX, CONTROL_BOX};
}

static struct gfx_rect minimise_rect(const struct server_window *w) {
    return (struct gfx_rect){close_centre_x(w) - 44 - CONTROL_BOX / 2,
                             control_centre_y(w) - CONTROL_BOX / 2,
                             CONTROL_BOX, CONTROL_BOX};
}

/* The horizontal inset of a rounded corner on one row, from the top. */
static int32_t corner_inset(int32_t radius, int32_t row) {
    int64_t d = (int64_t)radius * radius -
                (int64_t)(radius - row) * (int64_t)(radius - row);
    if (d < 0) {
        d = 0;
    }
    return radius - gfx_isqrt((uint64_t)d);
}

/* ------------------------------------------------------------------------- */
/* Damage and painting                                                        */
/* ------------------------------------------------------------------------- */

static void add_damage(struct gfx_rect r) {
    if (gfx_rect_empty(r)) {
        return;
    }
    /*
     * Every rectangle is grown by the shadow, the frame and its glow before
     * it is clipped: a window's shadow reaches past its frame, and a damage
     * region that stopped at the frame would leave a thin dark outline
     * behind after a move that the wallpaper never repainted.
     */
    r.x -= SHADOW_SPREAD + BORDER + 2;
    r.y -= SHADOW_SPREAD + BORDER + 2;
    r.w += 2 * (SHADOW_SPREAD + BORDER + 2);
    r.h += 2 * (SHADOW_SPREAD + BORDER + 2);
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

/* A window's client pixels, scaled when the window is maximised: the
 * client's buffer is a fixed rectangle, so enlarging the window is the
 * server's job, not the client's. */
static void blit_client(const struct server_window *w) {
    if (w->client.pixels == NULL) {
        return;
    }
    if (w->width == w->client_width && w->height == w->client_height) {
        gfx_blit_region(&screen, w->x, w->y, &w->client, 0, 0, w->width,
                        w->height);
        return;
    }
    if (w->width <= 0 || w->height <= 0) {
        return;
    }
    for (int32_t row = 0; row < w->height; row++) {
        int32_t source_y = (int32_t)((int64_t)row * w->client_height /
                                     w->height);
        int32_t y = w->y + row;
        if (y < 0 || y >= screen.height) {
            continue;
        }
        for (int32_t column = 0; column < w->width; column++) {
            int32_t source_x = (int32_t)((int64_t)column * w->client_width /
                                         w->width);
            int32_t x = w->x + column;
            if (x < 0 || x >= screen.width) {
                continue;
            }
            screen.pixels[(uint64_t)y * (uint64_t)screen.stride +
                          (uint64_t)x] =
                w->client.pixels[(uint64_t)source_y *
                                     (uint64_t)w->client.stride +
                                 (uint64_t)source_x];
        }
    }
}

static bool is_focused(const struct server_window *w) {
    if (order_count == 0) {
        return false;
    }
    return windows[order[order_count - 1]].id == w->id &&
           windows[order[order_count - 1]].used;
}

static void paint_control(struct gfx_rect box, uint32_t colour,
                          uint32_t glyph, bool hot, bool focused) {
    if (!focused) {
        colour = gfx_blend(colour, 0x202020u, 90);
        glyph = 0x9AA5B4u;
    }
    int32_t cx = box.x + box.w / 2;
    int32_t cy = box.y + box.h / 2;
    gfx_ring(&screen, cx, cy, CONTROL_RADIUS + 1, 1,
             gfx_blend(0xFFFFFFu, colour, 40), 0);
    gfx_disc(&screen, cx, cy, CONTROL_RADIUS, colour);
    int32_t arm = hot ? 3 : 2;
    switch (glyph) {
        case 1: /* close */
            gfx_line(&screen, cx - arm, cy - arm, cx + arm, cy + arm, 1,
                     0x1A0C10u);
            gfx_line(&screen, cx + arm, cy - arm, cx - arm, cy + arm, 1,
                     0x1A0C10u);
            break;
        case 2: /* minimise */
            gfx_fill_rect(&screen, (struct gfx_rect){cx - arm, cy, 1 + 2 * arm,
                                                     1},
                          0x241A08u);
            break;
        case 3: /* maximise */
            gfx_outline(&screen,
                        (struct gfx_rect){cx - arm, cy - arm, 1 + 2 * arm,
                                          1 + 2 * arm},
                        1, 0x0D2016u);
            break;
        default:
            break;
    }
}

static void paint_window(const struct server_window *w) {
    struct gfx_rect frame = frame_rect(w);
    if (!decorated(w)) {
        /* A floating panel: the shell painted its own shadow, rounding
         * and contents, so the compositor only reads its pixels. */
        blit_client(w);
        return;
    }
    bool focused = is_focused(w);

    /* The drop shadow: three blended rounded rectangles, offset downwards,
     * so the window floats above the wallpaper instead of being glued to
     * it. */
    for (int32_t layer = 0; layer < 3; layer++) {
        int32_t grow = SHADOW_SPREAD * (3 - layer) / 3;
        gfx_round_rect_alpha(&screen,
                             (struct gfx_rect){frame.x - grow,
                                               frame.y - grow +
                                                   SHADOW_OFFSET,
                                               frame.w + 2 * grow,
                                               frame.h + 2 * grow},
                             RADIUS + grow, 0x000000u,
                             (uint8_t)(30 * (layer + 1) / 3));
    }

    /* The body: one rounded rectangle, then the title bar painted row by
     * row so its two top corners follow the same circle. */
    gx_round(&screen, frame, RADIUS, DS_WINDOW);
    uint32_t top = focused ? 0x21324Cu : 0x18243Au;
    uint32_t bottom = focused ? 0x18243Au : 0x141E2Eu;
    int32_t title_rows = TITLE_HEIGHT > 0 ? TITLE_HEIGHT : 1;
    for (int32_t row = 0; row < title_rows; row++) {
        uint32_t alpha = (uint32_t)((int64_t)row * 255 / title_rows);
        uint32_t colour = gfx_blend(top, bottom, alpha);
        int32_t y = frame.y + row;
        if (y < 0 || y >= screen.height) {
            continue;
        }
        int32_t inset = row < RADIUS ? corner_inset(RADIUS, row) : BORDER;
        int32_t left = frame.x + inset;
        int32_t right = frame.x + frame.w - inset;
        if (left < 0) {
            left = 0;
        }
        if (right > screen.width) {
            right = screen.width;
        }
        if (right > left) {
            gfx_fill_rect(&screen, (struct gfx_rect){left, y, right - left, 1},
                          colour);
        }
    }
    gfx_fill_rect(&screen,
                  (struct gfx_rect){frame.x + 1, w->y - 1, frame.w - 2, 1},
                  gfx_blend(DS_ACCENT, DS_WINDOW, focused ? 150 : 40));

    /* The client's own pixels, read only. */
    blit_client(w);

    /* Round the bottom corners over the client's rectangular buffer: the
     * client cannot paint a rounded corner, so the compositor does. */
    if (w->width > 2 * RADIUS && w->height > RADIUS) {
        for (int32_t row = 0; row < RADIUS; row++) {
            int32_t inset = corner_inset(RADIUS, row);
            int32_t y = w->y + w->height - 1 - row;
            if (y < 0 || y >= screen.height) {
                continue;
            }
            int32_t left = frame.x;
            int32_t right = frame.x + frame.w;
            int32_t inner = frame.x + inset;
            int32_t inner_right = frame.x + frame.w - inset;
            if (left < 0) {
                left = 0;
            }
            if (right > screen.width) {
                right = screen.width;
            }
            if (inner > left) {
                gfx_fill_rect(&screen,
                              (struct gfx_rect){left, y, inner - left, 1},
                              DS_WINDOW);
            }
            if (right > inner_right) {
                gfx_fill_rect(&screen,
                              (struct gfx_rect){inner_right, y,
                                                right - inner_right, 1},
                              DS_WINDOW);
            }
        }
    }

    /* The title, and the three controls. */
    int32_t room = frame.w - 3 * 22 - 24;
    if (room > 0) {
        gx_text_fit(&screen, w->x + 10, w->y - TITLE_HEIGHT / 2 - 4, room,
                    w->title, 1, focused ? DS_TEXT : DS_TEXT_SECONDARY);
    }
    bool over_close = gfx_rect_contains(close_rect(w), cursor_x, cursor_y);
    bool over_max = gfx_rect_contains(maximise_rect(w), cursor_x, cursor_y);
    bool over_min = gfx_rect_contains(minimise_rect(w), cursor_x, cursor_y);
    paint_control(minimise_rect(w), DS_WARNING, 2, over_min, focused);
    paint_control(maximise_rect(w), DS_SUCCESS, 3, over_max, focused);
    paint_control(close_rect(w), DS_ERROR, 1, over_close, focused);

    /* The one pixel outline: the accent colour when this is the window the
     * keyboard goes to, a quiet border otherwise. */
    gx_round_outline(&screen, frame, RADIUS,
                     focused ? gfx_blend(DS_ACCENT, DS_WINDOW, 190)
                             : DS_BORDER);
}

static void paint_rect(struct gfx_rect r) {
    wallpaper_fill(&screen, r, screen.width, screen.height);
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
    /* A one pixel dark rim keeps the pointer visible over a white window
     * as well as over the dark wallpaper. */
    for (int32_t row = 0; row < CURSOR_H; row++) {
        uint8_t bits = cursor_shape[row];
        for (int32_t column = 0; column < CURSOR_W; column++) {
            if (!(bits & (0x80u >> column))) {
                continue;
            }
            for (int32_t step = 0; step < 2; step++) {
                int32_t x = cursor_x + column + (step == 0 ? 1 : 0);
                int32_t y = cursor_y + row + 1;
                if (x < 0 || y < 0 || x >= screen.width ||
                    y >= screen.height) {
                    continue;
                }
                screen.pixels[(uint64_t)y * (uint64_t)screen.stride +
                              (uint64_t)x] = 0x0A1018u;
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
        struct gfx_rect r = damages[index];
        painted_pixels += (uint64_t)r.w * (uint64_t)r.h;
        paint_rect(r);
    }
    damage_count = 0;
    frames++;
    cursor_draw();
    if ((frames % STATS_FRAMES) == 0) {
        printf("GfxServer  : %llu frames, average damage %llu px, %u windows\n",
               frames, painted_pixels / frames, order_count);
    }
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
    message.window = w != NULL ? w->id : 0;
    message.flags = (pressed << 8) | kind;
    message.key = key;
    message.mods = mods;
    message.x = client_x;
    message.y = client_y;
    message.character = character;
    (void)msg_send((int)(w != NULL ? w->owner : desktop_pid), &message,
                   sizeof(message));
}

/* A click that hit no window belongs to the desktop shell: it is what
 * closes its launcher when the user clicks the wallpaper. */
static void post_background(uint32_t kind, uint32_t pressed, int32_t x,
                            int32_t y) {
    struct echos_gfx_msg message;
    zero(&message, sizeof(message));
    message.type = ECHOS_GFX_EVENT;
    message.window = 0;
    message.flags = (pressed << 8) | kind;
    message.x = x;
    message.y = y;
    (void)msg_send((int)desktop_pid, &message, sizeof(message));
}

static void reply_created(uint32_t pid, uint32_t id, uint32_t shm_id,
                          uint64_t shm_bytes, int32_t width, int32_t height,
                          int32_t x, int32_t y) {
    struct echos_gfx_msg message;
    zero(&message, sizeof(message));
    message.type = ECHOS_GFX_CREATED;
    message.window = id;
    message.shm_id = shm_id;
    message.shm_bytes = (uint32_t)shm_bytes;
    message.width = width;
    message.height = height;
    message.x = x;
    message.y = y;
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
    slot->client_width = width;
    slot->client_height = height;
    slot->shm_id = (uint32_t)shm;
    slot->shm_bytes = bytes;
    gfx_wrap(&slot->client, base, width, height, width);
    gfx_fill(&slot->client, DS_WINDOW);

    /* A cascade that stays inside the screen, so a new window never starts
     * entirely off-screen or under the dock. */
    slot->x = 80 + (int32_t)((slot->id % 5) * 34);
    slot->y = TITLE_HEIGHT + 40 + (int32_t)((slot->id % 5) * 30);
    if (slot->x + width > screen.width) {
        slot->x = screen.width - width;
    }
    if (slot->y + height > screen.height - 78) {
        slot->y = screen.height - 78 - height;
    }
    if (slot->x < 0) {
        slot->x = 0;
    }
    if (slot->y < TITLE_HEIGHT) {
        slot->y = TITLE_HEIGHT;
    }

    reply_created(pid, slot->id, slot->shm_id, slot->shm_bytes, width, height,
                  slot->x, slot->y);
    order_push(slot);
    focus_window(slot);
    printf("GfxServer  : window %u '%s' from pid %u (%dx%d)\n", slot->id,
           slot->title, pid, width, height);
    printf("GfxServer  : window %u at (%d,%d) %dx%d\n", slot->id, slot->x,
           slot->y, slot->width, slot->height);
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
                    message->height > w->height || w->maximized) {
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
             * application's window, and that is also what restores a
             * window its own title bar minimised. */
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
                if (!best->visible) {
                    best->visible = true;
                    add_damage(frame_rect(best));
                    printf("GfxServer  : window %u restored\n", best->id);
                }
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
    add_damage((struct gfx_rect){cursor_x - 1, cursor_y - 1, CURSOR_W + 2,
                                 CURSOR_H + 2});
}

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
    if (width > w->client_width) {
        width = w->client_width;
    }
    if (height > w->client_height) {
        height = w->client_height;
    }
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

static void toggle_maximize(struct server_window *w, bool visible_now) {
    if (!w->maximized) {
        w->restore = (struct gfx_rect){w->x, w->y, w->width, w->height};
        add_damage(frame_rect(w));
        w->x = BORDER;
        w->y = TITLE_HEIGHT + BORDER;
        w->width = screen.width - 2 * BORDER;
        w->height = screen.height - TITLE_HEIGHT - 2 * BORDER;
        w->maximized = true;
        add_damage(frame_rect(w));
        printf("GfxServer  : window %u maximized %dx%d\n", w->id, w->width,
               w->height);
    } else {
        add_damage(frame_rect(w));
        w->x = w->restore.x;
        w->y = w->restore.y;
        w->width = w->restore.w;
        w->height = w->restore.h;
        w->maximized = false;
        add_damage(frame_rect(w));
        printf("GfxServer  : window %u restored to (%d,%d) %dx%d\n", w->id,
               w->x, w->y, w->width, w->height);
    }
    printf("GfxServer  : window %u at (%d,%d) %dx%d\n", w->id, w->x, w->y,
           w->width, w->height);
    (void)visible_now;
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
        bool title = cursor_y < under->y;
        if (title) {
            add_damage(frame_rect(under));
        }
        if (client_x >= 0 && client_y >= 0 && client_x < under->width &&
            client_y < under->height) {
            post_event(under, ECHOS_GFX_EV_MOVE, 0, buttons, 0, client_x,
                       client_y, 0);
        }
    } else if (desktop_pid != 0) {
        post_background(ECHOS_GFX_EV_MOVE, 0, cursor_x, cursor_y);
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
        printf("GfxServer  : click at (%d,%d) -> %s\n", cursor_x, cursor_y,
               hit != NULL ? hit->title : "nothing");
        if (hit == NULL) {
            if (desktop_pid != 0) {
                post_background(ECHOS_GFX_EV_BUTTON, 1, cursor_x, cursor_y);
            }
            return;
        }
        focus_window(hit);

        if (decorated(hit) &&
            gfx_rect_contains(close_rect(hit), cursor_x, cursor_y)) {
            post_event(hit, ECHOS_GFX_EV_CLOSE, 0, 0, 1, 0, 0, 0);
            printf("GfxServer  : window %u close requested\n", hit->id);
            return;
        }
        if (decorated(hit) &&
            gfx_rect_contains(maximise_rect(hit), cursor_x, cursor_y)) {
            toggle_maximize(hit, hit->visible);
            return;
        }
        if (decorated(hit) &&
            gfx_rect_contains(minimise_rect(hit), cursor_x, cursor_y)) {
            /* Minimise is a window-manager action, not a client one: the
             * window stays alive and hidden, and the dock's activation
             * message brings it back. */
            add_damage(frame_rect(hit));
            hit->visible = false;
            printf("GfxServer  : window %u minimized\n", hit->id);
            if (focused_window() == hit || focused_window() == NULL) {
                focus_next();
            }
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
 * window under the pointer, which is what lets the desktop's dock offer a
 * force-quit action without the server knowing what a dock is.
 */
static void handle_right_button(bool pressed) {
    if (!pressed) {
        return;
    }
    struct server_window *hit = hit_test(cursor_x, cursor_y);
    if (hit == NULL) {
        if (desktop_pid != 0) {
            post_background(ECHOS_GFX_EV_BUTTON, 1, cursor_x, cursor_y);
        }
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
            post_event(focused, ECHOS_GFX_EV_KEY, event->code,
                       event->modifiers, 0, client_x, client_y,
                       (uint8_t)event->character[0]);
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

        /* Reap the desktop shell without blocking the compositor, so its
         * exit status is collected and its slot is freed. */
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
