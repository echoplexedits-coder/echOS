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
#include <echos/damage.h>
#include <echos/latency.h>
#include <echos/unistd.h>
#include <echos/errno.h>
#include <echos/runtime.h>

#define SERVER_WINDOWS 20
#define TITLE_HEIGHT   DS_TITLE_HEIGHT
#define BORDER         DS_BORDER_WIDTH
#define RADIUS         DS_RADIUS_WINDOW
#define SHADOW_OFFSET  DS_SHADOW_OFFSET
#define SHADOW_SPREAD  DS_SHADOW_SPREAD
#define MIN_CLIENT_W   64
#define MIN_CLIENT_H   24
#define CURSOR_W       12
#define CURSOR_H       18
#define CONTROL_BOX    DS_CONTROL_SIZE
#define CONTROL_RADIUS  6
#define CONTROL_STEP   DS_CONTROL_GAP

/* The reserved chrome strips: the menu bar at the top and the dock's band at
 * the bottom. A window never starts or grows into them, so the shell is never
 * covered by an application, exactly as a desktop's reserved areas are.
 * These are design tokens, not measurements of the shell's windows. */
#define WORK_TOP       DS_MENUBAR_H
#define WORK_BOTTOM    (DS_DOCK_HEIGHT + DS_DOCK_MARGIN + 26)

/* The stat pieces: every pixel count is a real rectangle the compositor
 * repainted, not a guess. */
#define STATS_FRAMES   128

struct server_window {
    bool used;
    bool light;
    uint8_t corner_radius;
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
    /* A chrome window belongs to the shell and sits in a reserved layer:
     * always above application windows, never below another panel and never
     * the keyboard focus. */
    bool chrome;
    struct gfx_rect restore;
};

static struct server_window windows[SERVER_WINDOWS];
static int32_t order[SERVER_WINDOWS]; /* slot indexes, bottom to top */
static uint32_t order_count;
static uint32_t next_id = 1;
static uint32_t desktop_pid;
static struct gfx_surface screen, wallpaper;
static struct echos_screeninfo display;
static bool gpu_active = false;
/* Damage region forwarded to the GPU present path (bounding box of the last
 * composed frame's merged damage). When gpu_present_valid is false, no present
 * is issued (idle frame). */
static int32_t gpu_present_x, gpu_present_y, gpu_present_w, gpu_present_h;
static bool gpu_present_valid = false;
static bool gpu_present_full = false;
static int32_t cursor_x;
static int32_t cursor_y;
static uint32_t saved_under[CURSOR_W * CURSOR_H];
static int32_t saved_x;
static int32_t saved_y;
static bool cursor_saved;
static uint32_t buttons;
static uint32_t modifiers;
static struct damage_list damage;
static uint64_t frames;
static uint64_t painted_pixels;
static uint32_t last_region_count;
static uint64_t worst_frame_pixels;
/* Composition timing, in PIT ticks (1 tick = 10 ms at 100 Hz). */
static int64_t comp_ns_last;
static int64_t comp_ns_min = -1;
static int64_t comp_ns_max;
static int64_t comp_ns_sum;
static uint64_t comp_frames;
static int64_t frame_interval_ns_last;
static int64_t frame_interval_ns_min = -1;
static int64_t frame_interval_ns_max;
static struct echos_timespec last_render_time;
static bool have_last_render_time;

/*
 * Input latency.
 *
 * Three stamps follow one event through the session:
 *
 *   arrival   the PS/2 driver stamped the event when the hardware delivered
 *             it (echos_input_event.tick), which is the earliest moment the
 *             guest knows about it;
 *   receipt   the graphics server read the PIT as input_poll() handed the
 *             event over, before the handler ran;
 *   paint     the end of the first frame that painted the event's damage.
 *
 * queue wait       = receipt - arrival, recorded for every event, including
 *                    one that paints nothing (it still waited in the queue);
 * latency to paint = paint - receipt, recorded only for an event that
 *                    changed the damage list, because nothing else has a
 *                    first frame to be attributed to.
 *
 * The PIT runs at 100 Hz (ECHOS_TIMER_HZ), so one unit is 10 ms -- and in
 * QEMU's TCG the time source only advances when a timer interrupt fires, so
 * sub-tick values are not measurable here. The figures below are therefore
 * whole ticks, never a pretended nanosecond precision. The histograms keep a
 * bucket per tick from 0 to 99; only 100 or more collapses into one bucket,
 * which still prints as a lower bound ("100+").
 */
#define LATENCY_PENDING       64
#define LATENCY_REPORT_EVERY  32

/*
 * How long the server sleeps when there is nothing to do at all. Input and
 * messages both wake it, so this bounds housekeeping (reaping, the latency
 * report) and is not a latency: an idle desktop need not wake ten times a
 * second for a queue that is empty.
 */
#define INPUT_IDLE_TICKS      20

static uint64_t latency_pending[LATENCY_PENDING];
static uint32_t latency_pending_count;
static struct latency_hist latency_to_paint;
static struct latency_hist queue_wait;
static uint64_t latency_unpainted;
static uint64_t latency_coalesced;
static uint64_t latency_reported;
/*
 * Why the server was woken. Every loop pass spends its idle time in one
 * input_wait(): `wait_events` says the kernel handed it input, `wait_messages`
 * says a client message (or a client-exit notice) woke it, and `wait_timeouts`
 * says it slept the whole INPUT_IDLE_TICKS with nothing to do. The counters are
 * what make the loop's behaviour visible instead of asserted: if input were
 * still being polled for on a timer, `wait_timeouts` would dwarf the others.
 */
static uint64_t wait_events;
static uint64_t wait_messages;
static uint64_t wait_timeouts;
/*
 * How long one loop pass keeps the server away from its next wait: from the
 * moment a wait returns to the moment it returns to waiting. An event that
 * arrives during that window cannot be received until the pass ends, so this
 * is the other half of the queue wait -- it says whether a tail of tens of
 * ticks is the server sleeping or the server working.
 */
static uint64_t busy_passes;
static uint64_t busy_ticks;
static uint64_t busy_worst;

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

/* The three window controls sit on the left of the title bar, in the order
 * close, minimise, zoom, inset from the rounded corner. */
static int32_t control_centre_x(const struct server_window *w, int32_t slot) {
    return w->x + DS_CONTROL_INSET + slot * CONTROL_STEP;
}

static int32_t control_centre_y(const struct server_window *w) {
    return w->y - TITLE_HEIGHT / 2;
}

static struct gfx_rect control_rect(const struct server_window *w,
                                    int32_t slot) {
    return (struct gfx_rect){control_centre_x(w, slot) - CONTROL_BOX / 2,
                             control_centre_y(w) - CONTROL_BOX / 2,
                             CONTROL_BOX, CONTROL_BOX};
}

static struct gfx_rect close_rect(const struct server_window *w) {
    return control_rect(w, 0);
}

static struct gfx_rect minimise_rect(const struct server_window *w) {
    return control_rect(w, 1);
}

static struct gfx_rect maximise_rect(const struct server_window *w) {
    return control_rect(w, 2);
}

/* ------------------------------------------------------------------------- */
/* Damage and painting                                                        */
/* ------------------------------------------------------------------------- */

static void add_damage(struct gfx_rect r) {
    /*
     * Every rectangle is grown by the shadow, the frame and its glow before
     * it is clipped: a window's shadow reaches past its frame, and a damage
     * region that stopped at the frame would leave a thin dark outline
     * behind after a move that the wallpaper never repainted.
     */
    /* The growth covers the shadow's spread and its downward offset too: a
     * window that is hidden must not leave a one pixel line where its
     * shadow's lowest edge used to be. */
    int32_t grow = SHADOW_SPREAD + SHADOW_OFFSET + BORDER + 4;
    struct gfx_rect bounds = {0, 0, screen.width, screen.height};
    damage_add(&damage, r, bounds, grow);
}

static struct server_window *focused_window(void);

/* A window's client pixels, scaled when the window is maximised: the
 * client's buffer is a fixed rectangle, so enlarging the window is the
 * server's job, not the client's. The destination is clipped to the screen
 * on both axes before a single pixel is written, so a maximised window can
 * never run past the framebuffer at a different resolution. */
static void blit_client(const struct server_window *w) {
    if (w->client.pixels == NULL || w->width <= 0 || w->height <= 0 ||
        w->client_width <= 0 || w->client_height <= 0) {
        return;
    }
    /* Shell panels round all four corners. App windows share their top
     * edge with the title bar, so only their lower corners are masked. */
    int32_t cap = decorated(w) ? RADIUS : w->corner_radius;
    if (w->height < 2 * cap || w->width < 2 * cap) cap = 0;
    int32_t top = decorated(w) ? 0 : cap;
    int32_t offset = decorated(w) ? BORDER : 0;
    if (w->width == w->client_width && w->height == w->client_height) {
        gfx_blit_region(&screen, w->x, w->y + top, &w->client, 0, top, w->width,
                        w->height - cap - top);
        for (int32_t row = 0; row < cap; row++) {
            int32_t dy = w->height - row - 1;
            int32_t inset = gfx_corner_inset(cap, row + offset);
            if (row < top) {
                gfx_blit_region(&screen, w->x + inset, w->y + row, &w->client,
                                inset, row, w->width - 2 * inset, 1);
            }
            gfx_blit_region(&screen, w->x + inset, w->y + dy, &w->client,
                            inset, dy, w->width - 2 * inset, 1);
        }
        return;
    }
    struct gfx_rect visible = gfx_intersect(client_rect(w), screen.clip);
    for (int32_t y = visible.y; y < visible.y + visible.h; y++) {
        int32_t row = y - w->y;
        int32_t source_y = (int32_t)((int64_t)row * w->client_height /
                                     w->height);
        if (source_y >= w->client_height) {
            source_y = w->client_height - 1;
        }
        const uint32_t *source_row =
            w->client.pixels + (uint64_t)source_y * (uint64_t)w->client.stride;
        uint32_t *target_row = screen.pixels +
                               (uint64_t)y * (uint64_t)screen.stride;
        int32_t start = visible.x - w->x;
        int32_t end = start + visible.w;
        int32_t edge = row < top ? row : w->height - 1 - row;
        int32_t inset = gfx_corner_inset(cap, edge + offset);
        if (start < inset) start = inset;
        if (end > w->width - inset) end = w->width - inset;
        for (int32_t column = start; column < end; column++) {
            int32_t source_x = (int32_t)((int64_t)column * w->client_width /
                                         w->width);
            if (source_x >= w->client_width) {
                source_x = w->client_width - 1;
            }
            target_row[w->x + column] = source_row[source_x];
        }
    }
}

static bool is_focused(const struct server_window *w) {
    return focused_window() == w;
}

/*
 * One window control: a filled disc with a darker rim, and its glyph drawn
 * only while the pointer is over the control group. That is the behaviour a
 * desktop user already knows, and it keeps a quiet title bar quiet.
 */
static void paint_control(struct gfx_rect box, uint32_t colour,
                          uint32_t glyph, bool show_glyph, bool focused) {
    if (!focused) {
        colour = gfx_blend(colour, 0x2A3140u, 120);
    }
    int32_t cx = box.x + box.w / 2;
    int32_t cy = box.y + box.h / 2;
    gfx_disc(&screen, cx, cy, CONTROL_RADIUS, gfx_blend(colour, 0x000000u, 40));
    gfx_disc(&screen, cx, cy, CONTROL_RADIUS - 1, colour);
    if (!show_glyph) {
        return;
    }
    uint32_t ink = gfx_blend(colour, 0x000000u, 190);
    int32_t arm = 2;
    switch (glyph) {
        case 1: /* close */
            gfx_line(&screen, cx - arm, cy - arm, cx + arm, cy + arm, 1, ink);
            gfx_line(&screen, cx + arm, cy - arm, cx - arm, cy + arm, 1, ink);
            break;
        case 2: /* minimise */
            gfx_fill_rect(&screen,
                          (struct gfx_rect){cx - arm - 1, cy, 2 * arm + 1, 1},
                          ink);
            break;
        case 3: /* zoom */
            gfx_line(&screen, cx - arm, cy + arm, cx + arm, cy - arm, 1, ink);
            gfx_line(&screen, cx - arm, cy - arm, cx + arm, cy - arm, 1, ink);
            gfx_line(&screen, cx + arm, cy - arm, cx + arm, cy + arm, 1, ink);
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
    const struct gx_theme *theme = w->light ? &gx_light : &gx_dark;

    /* A repaint entirely inside opaque content needs no frame or shadow. */
    struct gfx_rect clip = screen.clip;
    if (clip.x >= w->x && clip.y >= w->y && clip.x + clip.w <= w->x + w->width &&
        clip.y + clip.h <= w->y + w->height - RADIUS) {
        blit_client(w);
        return;
    }

    /* The drop shadow: four blended rounded rectangles, offset downwards,
     * so the window floats above the wallpaper instead of being glued to
     * it. A focused window casts a deeper shadow than a quiet one. */
    uint8_t depth = focused ? 40 : 26;
    /* Blend only around the frame. Its opaque interior would immediately
     * cover every layer, making most framebuffer reads unnecessary. */
    int pad = SHADOW_SPREAD + SHADOW_OFFSET;
    int right = frame.x + frame.w - RADIUS;
    int edge_top = frame.y + RADIUS, edge_bottom = frame.y + frame.h - RADIUS;
    struct gfx_rect strips[] = {
        {frame.x-pad, frame.y-pad, frame.w+2*pad, pad+RADIUS},
        {frame.x-pad, edge_bottom, frame.w+2*pad, pad+RADIUS},
        {frame.x-pad, edge_top, pad+RADIUS, edge_bottom-edge_top},
        {right, edge_top, pad+RADIUS, edge_bottom-edge_top},
    };
    for (int side=0; side<4; side++) {
        struct gfx_rect edge = gfx_intersect(clip, strips[side]);
        if (gfx_rect_empty(edge)) continue;
        gfx_set_clip(&screen, edge);
        for (int32_t layer = 0; layer < 4; layer++) {
            int32_t grow = SHADOW_SPREAD * (4 - layer) / 4;
            gfx_round_rect_alpha(&screen,
                                 (struct gfx_rect){frame.x - grow,
                                                   frame.y - grow +
                                                       SHADOW_OFFSET,
                                                   frame.w + 2 * grow,
                                                   frame.h + 2 * grow},
                                 RADIUS + grow, 0x000000u,
                                 (uint8_t)(depth * (layer + 1) / 4));
        }
    }
    gfx_set_clip(&screen, clip);

    /* The body: one rounded rectangle, then the title bar painted row by
     * row so its two top corners follow the same circle. */
    gx_round(&screen, frame, RADIUS, theme->window);
    uint32_t bottom = theme->header;
    uint32_t top = gfx_blend(bottom, 0xFFFFFF, focused ? 14 : 5);
    int32_t title_rows = TITLE_HEIGHT > 0 ? TITLE_HEIGHT : 1;
    for (int32_t row = 0; row < title_rows; row++) {
        uint32_t alpha = (uint32_t)((int64_t)row * 255 / title_rows);
        uint32_t colour = gfx_blend(top, bottom, alpha);
        int32_t y = frame.y + row;
        if (y < 0 || y >= screen.height) {
            continue;
        }
        int32_t inset = row < RADIUS ? gfx_corner_inset(RADIUS, row) : BORDER;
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
    /* The title bar's top edge catches the light, and its bottom edge is a
     * hairline instead of a hard change of colour. */
    gfx_fill_rect_alpha(&screen,
                        (struct gfx_rect){frame.x + RADIUS, frame.y + 1,
                                          frame.w - 2 * RADIUS, 1},
                        0xFFFFFFu, w->light ? 164 : 25);
    gfx_fill_rect(&screen,
                  (struct gfx_rect){frame.x + 1, w->y - 1, frame.w - 2, 1},
                  bottom);

    /* The client's own pixels, read only. */
    blit_client(w);

    /* The title, centred on the frame, and the three controls on the left. */
    int32_t room = frame.w - 3 * 24 - 40;
    if (room > 0) {
        int32_t width = gx_text_width(w->title, 1);
        if (width > room) {
            width = room;
        }
        gx_text_fit(&screen, w->x + (w->width - width) / 2,
                    w->y - TITLE_HEIGHT / 2 - 4, room, w->title, 1,
                    focused ? theme->text : theme->dim);
    }
    bool over_close = gfx_rect_contains(close_rect(w), cursor_x, cursor_y);
    bool over_max = gfx_rect_contains(maximise_rect(w), cursor_x, cursor_y);
    bool over_min = gfx_rect_contains(minimise_rect(w), cursor_x, cursor_y);
    bool group = over_close || over_max || over_min;
    paint_control(close_rect(w), 0xFF5F57u, 1, group && focused, focused);
    paint_control(minimise_rect(w), 0xFEBF2Eu, 2, group && focused, focused);
    paint_control(maximise_rect(w), 0x2ACB57u, 3, group && focused, focused);

    gx_round_outline(&screen, frame, RADIUS, focused ? theme->glass_edge : theme->border);
}

/* Rebuild each damaged pixel from the wallpaper upwards. Painting a whole
 * window for a small change would blend its shadow onto old pixels outside
 * the damage region, or overwrite an overlapping window in another region. */
static void paint_rect(struct gfx_rect r) {
    gfx_set_clip(&screen, r);
    if (wallpaper.pixels)
        gfx_blit_region(&screen, r.x, r.y, &wallpaper, r.x, r.y, r.w, r.h);
    else
        wallpaper_fill(&screen, r, screen.width, screen.height);
    for (uint32_t index = 0; index < order_count; index++) {
        struct server_window *w = &windows[order[index]];
        if (!w->used || !w->visible) continue;
        struct gfx_rect bounds = frame_rect(w);
        if (decorated(w)) {
            bounds.x -= SHADOW_SPREAD;
            bounds.y -= SHADOW_SPREAD;
            bounds.w += 2 * SHADOW_SPREAD;
            bounds.h += 2 * SHADOW_SPREAD + SHADOW_OFFSET;
        }
        if (gfx_rect_overlap(bounds, r)) paint_window(w);
    }
    gfx_clear_clip(&screen);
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

/* Merge overlapping damage rectangles into a compact list so that the
 * compositor repaints each disjoint region on its own instead of the whole
 * bounding box between two small damages. Returns the number of regions. */
static uint32_t merge_damages(struct gfx_rect *out) {
    return damage_merge(&damage, out);
}

/* A tick difference that never underflows: a stamp can only be later than
 * the one it is compared with, but a clock that has not advanced yet must be
 * a zero wait rather than a huge one. */
static uint64_t tick_gap(uint64_t from, uint64_t to) {
    return to > from ? to - from : 0;
}

static void note_input(uint64_t arrival, uint64_t received) {
    /* Queue wait is known at receipt and is recorded for every event, whether
     * or not it ends up painting: the wait happened either way. */
    latency_record(&queue_wait, tick_gap(arrival, received));
    if (latency_pending_count < LATENCY_PENDING) {
        latency_pending[latency_pending_count++] = received;
    } else {
        /* A burst larger than the queue: the events still paint, but their
         * individual stamps are not stored. Counted, never silently dropped. */
        latency_coalesced++;
    }
}

/* Print one histogram as "bucket:count" pairs, eight to a serial line. Empty
 * buckets are omitted: with a bucket per tick, the interesting information is
 * where the mass is, and the exact maximum is printed separately anyway. */
static void print_histogram(const char *label, const struct latency_hist *hist) {
    bool started = false;
    uint32_t per_line = 0;
    for (uint32_t index = 0; index < LATENCY_BUCKETS; index++) {
        if (hist->buckets[index] == 0) {
            continue;
        }
        if (!started || per_line == 8) {
            if (started) {
                printf("\n");
            }
            printf("GfxServer  : %s", label);
            per_line = 0;
            started = true;
        }
        printf(" %u%s:%llu", index,
               latency_bucket_is_overflow(index) ? "+" : "",
               (unsigned long long)hist->buckets[index]);
        per_line++;
    }
    if (!started) {
        printf("GfxServer  : %s (no samples)", label);
    }
    printf("\n");
}

static void report_histogram(const char *what, const struct latency_hist *hist) {
    uint64_t tenths = latency_average_tenths(hist);
    uint64_t p50 = latency_percentile(hist, 50);
    uint64_t p95 = latency_percentile(hist, 95);
    uint64_t p99 = latency_percentile(hist, 99);
    printf("GfxServer  : %s: %llu events, min %llu, avg %llu.%llu, "
           "p50 %llu%s, p95 %llu%s, p99 %llu%s, max %llu PIT ticks "
           "(1 tick = 10 ms)\n",
           what, (unsigned long long)hist->samples,
           (unsigned long long)(hist->have_min ? hist->min : 0),
           (unsigned long long)(tenths / 10), (unsigned long long)(tenths % 10),
           (unsigned long long)p50,
           latency_bucket_is_overflow(p50) ? "+" : "",
           (unsigned long long)p95,
           latency_bucket_is_overflow(p95) ? "+" : "",
           (unsigned long long)p99,
           latency_bucket_is_overflow(p99) ? "+" : "",
           (unsigned long long)hist->max);
}

static void report_latency(void) {
    report_histogram("input latency", &latency_to_paint);
    print_histogram("latency ticks", &latency_to_paint);
    report_histogram("input queue wait", &queue_wait);
    print_histogram("queue wait ticks", &queue_wait);
    printf("GfxServer  : latency note: %llu input(s) without a repaint, "
           "%llu coalesced | queue wait starts at the driver's arrival stamp; "
           "the clock advances only on timer interrupts, so sub-tick latency "
           "is not measurable\n",
           (unsigned long long)latency_unpainted,
           (unsigned long long)latency_coalesced);
    printf("GfxServer  : input waits: %llu woken by input, "
           "%llu by a message, %llu idle timeouts of %u ticks\n",
           (unsigned long long)wait_events,
           (unsigned long long)wait_messages,
           (unsigned long long)wait_timeouts, (unsigned)INPUT_IDLE_TICKS);
    printf("GfxServer  : server busy: %llu passes, avg %llu.%llu, max %llu "
           "ticks per pass (an event arriving here waits for it)\n",
           (unsigned long long)busy_passes,
           (unsigned long long)(busy_passes != 0 ? busy_ticks / busy_passes : 0),
           (unsigned long long)(busy_passes != 0
                                    ? (busy_ticks * 10 / busy_passes) % 10
                                    : 0),
           (unsigned long long)busy_worst);
}

/* Attribute every stamped event to the frame that has just painted it. */
static void attribute_frame_latency(uint64_t now) {
    if (latency_pending_count == 0) {
        return;
    }
    for (uint32_t index = 0; index < latency_pending_count; index++) {
        latency_record(&latency_to_paint,
                       tick_gap(latency_pending[index], now));
    }
    latency_pending_count = 0;
    if (latency_to_paint.samples - latency_reported >= LATENCY_REPORT_EVERY) {
        latency_reported = latency_to_paint.samples;
        report_latency();
    }
}

static void render(void) {
    gpu_present_valid = false;
    if (damage.count == 0) {
        return;
    }
    struct echos_timespec t0;
    clock_gettime(ECHOS_CLOCK_MONOTONIC, &t0);
    int64_t t0ns = t0.seconds * 1000000000LL + t0.nanoseconds;
    if (have_last_render_time) {
        int64_t lastns = last_render_time.seconds * 1000000000LL +
                         last_render_time.nanoseconds;
        int64_t interval = t0ns - lastns;
        if (interval >= 0) {
            if (frame_interval_ns_min < 0 || interval < frame_interval_ns_min) {
                frame_interval_ns_min = interval;
            }
            if (interval > frame_interval_ns_max) {
                frame_interval_ns_max = interval;
            }
            frame_interval_ns_last = interval;
        }
    }
    last_render_time = t0;
    have_last_render_time = true;
    cursor_erase();
    struct gfx_rect merged[DAMAGE_MAX];
    uint32_t merged_count = merge_damages(merged);
    /* Compute the bounding box of the damage actually being painted, so the
     * GPU present path can transfer only that region. */
    bool full_frame = false;
    int32_t bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;
    bool have_box = false;
    if (merged_count == 0) {
        merged_count = 1;
        merged[0] = (struct gfx_rect){0, 0, screen.width, screen.height};
        full_frame = true;
    }
    for (uint32_t index = 0; index < merged_count; index++) {
        if (merged[index].w <= 0 || merged[index].h <= 0) {
            continue;
        }
        if (!have_box) {
            bx0 = merged[index].x;
            by0 = merged[index].y;
            bx1 = merged[index].x + merged[index].w;
            by1 = merged[index].y + merged[index].h;
            have_box = true;
        } else {
            if (merged[index].x < bx0) bx0 = merged[index].x;
            if (merged[index].y < by0) by0 = merged[index].y;
            if (merged[index].x + merged[index].w > bx1)
                bx1 = merged[index].x + merged[index].w;
            if (merged[index].y + merged[index].h > by1)
                by1 = merged[index].y + merged[index].h;
        }
    }
    if (have_box && (bx0 < 0 || by0 < 0 || bx1 > (int32_t)screen.width ||
                     by1 > (int32_t)screen.height)) {
        /* Damage escaped the screen; fall back to full frame. */
        full_frame = true;
    }
    if (full_frame || !have_box) {
        gpu_present_full = true;
        gpu_present_x = 0;
        gpu_present_y = 0;
        gpu_present_w = (int32_t)screen.width;
        gpu_present_h = (int32_t)screen.height;
    } else {
        gpu_present_full = false;
        gpu_present_x = bx0;
        gpu_present_y = by0;
        gpu_present_w = bx1 - bx0;
        gpu_present_h = by1 - by0;
    }
    gpu_present_valid = true;
    uint64_t frame_pixels = 0;
    for (uint32_t index = 0; index < merged_count; index++) {
        if (merged[index].w <= 0 || merged[index].h <= 0) {
            continue;
        }
        frame_pixels += (uint64_t)merged[index].w * (uint64_t)merged[index].h;
        paint_rect(merged[index]);
    }
    painted_pixels += frame_pixels;
    last_region_count = merged_count;
    if (frame_pixels > worst_frame_pixels) {
        worst_frame_pixels = frame_pixels;
    }
    struct echos_timespec t1;
    clock_gettime(ECHOS_CLOCK_MONOTONIC, &t1);
    int64_t t1ns = t1.seconds * 1000000000LL + t1.nanoseconds;
    comp_ns_last = t1ns - t0ns;
    if (comp_ns_last < 0) {
        comp_ns_last = 0;
    }
    if (comp_ns_min < 0 || comp_ns_last < comp_ns_min) {
        comp_ns_min = comp_ns_last;
    }
    if (comp_ns_last > comp_ns_max) {
        comp_ns_max = comp_ns_last;
    }
    comp_ns_sum += comp_ns_last;
    comp_frames++;
    damage_reset(&damage);
    frames++;
    cursor_draw();
    if (gpu_active && gpu_present_valid) {
        if (gpu_present_full) {
            gpu_present();
        } else {
            gpu_present_region(gpu_present_x, gpu_present_y, gpu_present_w,
                               gpu_present_h);
        }
    }
    /* The frame is on screen: this is the moment its input became visible. */
    attribute_frame_latency(getticks());
    if ((frames % STATS_FRAMES) == 0) {
        printf("GfxServer  : %llu frames, avg damage %llu px, worst %llu px, regions %u, windows %u | comp %lld/%lld/%lld ns, interval %lld/%lld/%lld ns\n",
               (unsigned long long)frames,
               (unsigned long long)(painted_pixels / frames),
               (unsigned long long)worst_frame_pixels,
               last_region_count, order_count,
               (long long)comp_ns_min, (long long)comp_ns_last,
               (long long)comp_ns_max,
               (long long)frame_interval_ns_min,
               (long long)frame_interval_ns_last,
               (long long)frame_interval_ns_max);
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
    /* Invert the nearest-neighbour scale in blit_client. The client
     * still hit-tests in the original shared surface after zoom/resize. */
    if (w != NULL && w->width > 0 && w->height > 0) {
        client_x = (int32_t)((int64_t)client_x * w->client_width / w->width);
        client_y = (int32_t)((int64_t)client_y * w->client_height / w->height);
    }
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

static bool shell_window(const struct server_window *w) {
    return desktop_pid != 0 && w->owner == desktop_pid;
}

/*
 * The stack has three bands, bottom to top:
 *
 *   applications   every window an application owns, in focus order
 *   chrome          menu bar, dock, notifications and tooltips, never
 *                   covered by an application and never focused
 *   panels          the shell's launcher, menus and Control Centre
 *
 * Placing a window is therefore not one push: the band it belongs to
 * decides where it goes.
 */
static void order_place(struct server_window *w) {
    order_remove(w);
    if (order_count >= SERVER_WINDOWS) {
        return;
    }
    uint32_t at = order_count;
    if (w->chrome) {
        for (uint32_t index = 0; index < order_count; index++) {
            if (shell_window(&windows[order[index]]) &&
                !windows[order[index]].chrome) {
                at = index;
                break;
            }
        }
    } else if (!shell_window(w)) {
        for (uint32_t index = 0; index < order_count; index++) {
            if (shell_window(&windows[order[index]])) {
                at = index;
                break;
            }
        }
    }
    for (uint32_t index = order_count; index > at; index--) {
        order[index] = order[index - 1];
    }
    order[at] = (int32_t)(w - windows);
    order_count++;
    add_damage(frame_rect(w));
}

static void order_push(struct server_window *w) {
    order_place(w);
}

static void focus_next(void);
static void toggle_maximize(struct server_window *w, bool visible_now);
static void announce_active(const struct server_window *w);

/* The keyboard focus is the topmost visible window that is not chrome: the
 * menu bar and the dock never take the keyboard away from a document. */
static struct server_window *focused_window(void) {
    for (uint32_t index = order_count; index > 0; index--) {
        struct server_window *w = &windows[order[index - 1]];
        if (w->used && w->visible && !w->chrome) {
            return w;
        }
    }
    return NULL;
}

static void focus_window(struct server_window *w) {
    if (w == NULL || !w->used) {
        return;
    }
    if (w->chrome) {
        /* Chrome does not take the focus; it only repaints when it changes. */
        add_damage(frame_rect(w));
        return;
    }
    struct server_window *previous = focused_window();
    if (previous != NULL && previous != w) {
        post_event(previous, ECHOS_GFX_EV_BLUR, 0, 0, 0, 0, 0, 0);
        add_damage(frame_rect(previous));
    }
    order_place(w);
    if (previous != w) {
        post_event(w, ECHOS_GFX_EV_FOCUS, 0, 0, 0, 0, 0, 0);
        printf("GfxServer  : focus -> window %u ('%s')\n", w->id, w->title);
    }
    add_damage(frame_rect(w));
    announce_active(w);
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

/* Removing the front window exposes the next one in the existing stack.
 * Cycling here would skip that window. Keep the active app in sync even
 * when a shell menu temporarily owns keyboard focus. */
static void hide_window(struct server_window *w) {
    if (!w->visible) return;
    bool focused = focused_window() == w;
    add_damage(frame_rect(w));
    w->visible = false;
    if (focused) {
        struct server_window *next = focused_window();
        if (next) {
            add_damage(frame_rect(next));
            post_event(next, ECHOS_GFX_EV_FOCUS, 0, 0, 0, 0, 0, 0);
        }
    }
    if (shell_window(w)) return;
    for (uint32_t index = order_count; index > 0; index--) {
        struct server_window *app = &windows[order[index - 1]];
        if (app->used && app->visible && !shell_window(app)) {
            announce_active(app);
            return;
        }
    }
    announce_active(NULL);
}

static void remove_window(struct server_window *w) {
    if (w == NULL || !w->used) {
        return;
    }
    hide_window(w);
    order_remove(w);
    if (w->client.pixels != NULL) {
        munmap(w->client.pixels, w->shm_bytes);
        w->client.pixels = NULL;
    }
    printf("GfxServer  : window %u ('%s') closed\n", w->id, w->title);
    w->used = false;
    w->id = 0;
}

/*
 * Tell the shell which application is focused, so its menu bar can name the
 * active app and send it a window action. The message goes to the shell
 * only: an application cannot learn about another one's focus this way.
 */
static void announce_active(const struct server_window *w) {
    if (desktop_pid == 0 || (w && (!w->used || w->chrome || shell_window(w)))) {
        return;
    }
    struct echos_gfx_msg message;
    zero(&message, sizeof(message));
    message.type = ECHOS_GFX_ACTIVE;
    if (w) {
        message.window = w->owner;
        copy_text(message.title, sizeof(message.title), w->title);
    }
    (void)msg_send((int)desktop_pid, &message, sizeof(message));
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
    slot->chrome = (message->flags & 1u) != 0;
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

    /* A cascade inside the work area: never under the menu bar, never
     * under the dock's band, never entirely off-screen. */
    slot->x = 96 + (int32_t)((slot->id % 5) * 36);
    slot->y = WORK_TOP + 44 + (int32_t)((slot->id % 5) * 32);
    if (slot->x + width > screen.width) {
        slot->x = screen.width - width;
    }
    if (slot->y + height > screen.height - WORK_BOTTOM) {
        slot->y = screen.height - WORK_BOTTOM - height;
    }
    if (slot->x < 0) {
        slot->x = 0;
    }
    if (slot->y < WORK_TOP + TITLE_HEIGHT) {
        slot->y = WORK_TOP + TITLE_HEIGHT;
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
            bool light = (message->flags & ECHOS_GFX_PRESENT_LIGHT) != 0;
            if (w->visible) {
                if (w->light != light) add_damage(frame_rect(w));
                else {
                    struct gfx_rect r = client_rect(w);
                    /* Zero dimensions retain the legacy full-client present. */
                    if (message->x >= 0 && message->y >= 0 &&
                        message->width > 0 && message->height > 0 &&
                        message->x <= r.w - message->width &&
                        message->y <= r.h - message->height) {
                        r.x += message->x;
                        r.y += message->y;
                        r.w = message->width;
                        r.h = message->height;
                    }
                    damage_add(&damage, r, (struct gfx_rect){0,0,screen.width,screen.height}, 0);
                }
            }
            w->light = light;
            if (!decorated(w)) {
                uint8_t radius = (uint8_t)(message->flags >> ECHOS_GFX_PRESENT_RADIUS_SHIFT);
                w->corner_radius = 2 * radius <= w->width && 2 * radius <= w->height
                                       ? radius : 0;
            }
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
            if (visible) {
                w->visible = true;
                focus_window(w);
            } else {
                hide_window(w);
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
                printf("GfxServer  : window %u moved to (%d,%d) %dx%d\n",
                       w->id, w->x, w->y, w->width, w->height);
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

        case ECHOS_GFX_ACTION: {
            /* A window action from the menu bar: only the shell may send
             * it, and it can only affect a window an application owns. */
            if (pid != desktop_pid) {
                printf("GfxServer  : refused an action from pid %u\n", pid);
                break;
            }
            struct server_window *target = NULL;
            for (uint32_t index = 0; index < order_count; index++) {
                struct server_window *w = &windows[order[index]];
                if (w->used && w->owner == message->window) {
                    target = w;
                }
            }
            if (target == NULL) {
                break;
            }
            if (message->flags == ECHOS_GFX_WA_MINIMISE) {
                hide_window(target);
                printf("GfxServer  : window %u minimized by the shell\n",
                       target->id);
            } else if (message->flags == ECHOS_GFX_WA_ZOOM) {
                toggle_maximize(target, target->visible);
            } else if (message->flags == ECHOS_GFX_WA_CLOSE) {
                post_event(target, ECHOS_GFX_EV_CLOSE, 0, 0, 1, 0, 0, 0);
                printf("GfxServer  : window %u close requested by the shell\n",
                       target->id);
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
    damage_add(&damage, (struct gfx_rect){cursor_x - 1, cursor_y - 1,
                                          CURSOR_W + 2, CURSOR_H + 2},
               (struct gfx_rect){0, 0, screen.width, screen.height}, 0);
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

/*
 * Zoom fills the work area: below the menu bar, above the dock, with the
 * frame's border on each side. The client keeps its own buffer, so the
 * compositor scales it while the window is zoomed, and restoring puts the
 * exact rectangle back.
 */
static void toggle_maximize(struct server_window *w, bool visible_now) {
    add_damage(frame_rect(w));
    if (!w->maximized) {
        w->restore = (struct gfx_rect){w->x, w->y, w->width, w->height};
        w->x = BORDER;
        /* The title bar is drawn above the client area, so a zoomed window
         * starts one title bar below the menu bar: its traffic lights must
         * stay on the screen. */
        w->y = WORK_TOP + TITLE_HEIGHT + BORDER;
        w->width = screen.width - 2 * BORDER;
        w->height = screen.height - WORK_TOP - WORK_BOTTOM - TITLE_HEIGHT -
                    2 * BORDER;
        w->maximized = true;
        printf("GfxServer  : window %u maximized %dx%d\n", w->id, w->width,
               w->height);
    } else {
        w->x = w->restore.x;
        w->y = w->restore.y;
        w->width = w->restore.w;
        w->height = w->restore.h;
        w->maximized = false;
        printf("GfxServer  : window %u restored to (%d,%d) %dx%d\n", w->id,
               w->x, w->y, w->width, w->height);
    }
    /* A zoom changes the whole frame and the scale of every client pixel,
     * so the entire screen is recomposited instead of trusting a damage
     * rectangle to describe the new geometry. */
    damage_reset(&damage);
    damage.rects[0] = (struct gfx_rect){0, 0, screen.width, screen.height};
    damage.count = 1;
    printf("GfxServer  : window %u at (%d,%d) %dx%d\n", w->id, w->x, w->y,
           w->width, w->height);
    (void)visible_now;
}

static void focus_next(void) {
    struct server_window *top = focused_window();
    if (top == NULL) {
        return;
    }
    for (uint32_t index = order_count; index > 0; index--) {
        struct server_window *w = &windows[order[index - 1]];
        if (w->used && w->visible && !w->chrome && w != top) {
            focus_window(w);
            return;
        }
    }
}

static void handle_move(int32_t dx, int32_t dy) {
    /* Clear the hover glyphs when leaving the title bar. */
    struct server_window *old = hit_test(cursor_x, cursor_y);
    if (old && decorated(old) && cursor_y < old->y && cursor_x < old->x + 84)
        damage_add(&damage, (struct gfx_rect){old->x, old->y - TITLE_HEIGHT, 84, TITLE_HEIGHT},
                   (struct gfx_rect){0,0,screen.width,screen.height}, 0);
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
        if (title && client_x < 84)
            damage_add(&damage, (struct gfx_rect){under->x, under->y - TITLE_HEIGHT,
                       84, TITLE_HEIGHT}, (struct gfx_rect){0,0,screen.width,screen.height}, 0);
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
        if (focused_window() != hit && !hit->chrome) focus_window(hit);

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
            hide_window(hit);
            printf("GfxServer  : window %u minimized\n", hit->id);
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

    /* Route the global search chord even when no client has focus. */
    bool search = event->code == 0x39 && (modifiers & MOD_CTRL);
    bool window_action = (event->code == 0x11 || event->code == 0x32) &&
                         (modifiers & MOD_ALT);
    if ((search || window_action) && desktop_pid != 0) {
        post_event(NULL, ECHOS_GFX_EV_KEY, event->code, modifiers, 1, 0, 0, 0);
        return;
    }
    /* Tab cycles focus. */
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

    /* Compute the static gradients once. Retain the low-memory fallback. */
    size_t bytes = (size_t)screen.width * screen.height * sizeof(uint32_t);
    void *cache = mmap(NULL, bytes, ECHOS_PROT_READ | ECHOS_PROT_WRITE,
                       ECHOS_MAP_PRIVATE | ECHOS_MAP_ANONYMOUS);
    if (cache != MAP_FAILED && cache) {
        gfx_wrap(&wallpaper, cache, screen.width, screen.height, screen.width);
        wallpaper_fill(&wallpaper, (struct gfx_rect){0,0,screen.width,screen.height},
                       screen.width, screen.height);
    }
    cursor_x = screen.width / 2;
    cursor_y = screen.height / 2;

    paint_rect((struct gfx_rect){0, 0, screen.width, screen.height});
    cursor_draw();

    gpu_active = (gpu_available() != 0);
    printf("GfxServer  : screen %dx%d, %u bits per pixel\n", screen.width,
           screen.height, display.bpp);
    printf("GfxServer  : backend %s\n", gpu_active ? "GPU (VirtIO-GPU)" : "software");
    /* One-time timer resolution probe: 1000 consecutive reads. */
    {
        int64_t min_delta = -1;
        struct echos_timespec prev, cur;
        clock_gettime(ECHOS_CLOCK_MONOTONIC, &prev);
        for (int i = 0; i < 1000; i++) {
            clock_gettime(ECHOS_CLOCK_MONOTONIC, &cur);
            int64_t d = (cur.seconds - prev.seconds) * 1000000000LL +
                        (cur.nanoseconds - prev.nanoseconds);
            if (d > 0 && (min_delta < 0 || d < min_delta)) {
                min_delta = d;
            }
            prev = cur;
        }
        if (min_delta < 0) {
            printf("GfxServer  : timer resolution probe: no nonzero delta in 1000 "
                   "consecutive reads (effective resolution coarser than a "
                   "single call; TSC advances only on timer events in this "
                   "environment)\n");
        } else {
            printf("GfxServer  : timer resolution probe: min nonzero delta = %lld ns "
                   "(1000 samples)\n",
                   (long long)min_delta);
        }
    }
    printf("GfxServer  : ready, compositing in ring 3\n");
    return true;
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    /*
     * A test boot may ask the kernel for a stress client as well as the
     * desktop (boot option `echos.stress=1`). The kernel passes it as the
     * second argument, so an ordinary boot never starts the stress app: only
     * a session that deliberately requested it does.
     */
    bool stress_client = argv != NULL && argc > 1 && argv[1] != NULL;
    if (stress_client) {
        const char *wanted = "stress";
        const char *given = argv[1];
        while (*wanted != '\0' && *wanted == *given) {
            wanted++;
            given++;
        }
        stress_client = *wanted == '\0' && *given == '\0';
    }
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

    /*
     * The stress client is an ordinary application: it connects to this
     * server, draws into its own shared surfaces and is removed by the same
     * client-exit notification as every other program. It is started only
     * after the desktop shell has said hello, because the first client to do
     * so is the shell: starting both at once would race for that role.
     */
    int stress = -1;
    bool stress_started = false;
    const char *stress_mode =
        (argc > 2 && argv[2] != NULL) ? argv[2] : "animate";

    uint64_t last_check = getticks();
    for (;;) {
        /*
         * Sleep until the kernel has something for this process: a PS/2 event
         * (the driver wakes this channel as it queues one) or a message from a
         * client (delivery wakes the same channel). The loop is therefore
         * input-driven instead of polling on a timer -- an event reaches the
         * handler on the tick it arrived rather than at the next sleep -- and
         * the bounded wait only paces the housekeeping below.
         */
        struct echos_input_event event;
        int pending = input_wait(&event, INPUT_IDLE_TICKS);
        if (pending < 0) {
            pending = 0; /* -EINTR: a signal, not an event to handle */
        }
        int woke_with_event = pending > 0;
        if (woke_with_event) {
            wait_events++;
        }
        uint64_t pass_start = getticks();
        while (pending > 0) {
            /* The stamp is taken on receipt, before the handler runs. Only an
             * event that changes the damage list is queued: an event that
             * paints nothing has no first frame to be attributed to. */
            uint64_t received = getticks();
            uint32_t damage_before = damage.count;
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
                    } else if ((event.code & 4u) != 0 && event.pressed != 0) {
                        /* The middle button has no job in this desktop, so it
                         * reports the pointer instead: the serial log is the
                         * only way a test harness outside the machine can ask
                         * where the cursor actually is. */
                        printf("GfxServer  : pointer (%d,%d)\n", cursor_x,
                               cursor_y);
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
            /* Arrival is the driver's stamp, receipt is this instant: the
             * difference is how long the event waited to be picked up. */
            if (damage.count != damage_before) {
                note_input(event.tick, received);
            } else {
                latency_record(&queue_wait, tick_gap(event.tick, received));
                latency_unpainted++;
            }
            pending = input_poll(&event);
        }

        struct echos_msg raw;
        int handled = 0;
        while (msg_recv(&raw) > 0) {
            handled++;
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
        if (!woke_with_event) {
            if (handled > 0) {
                wait_messages++;
            } else {
                wait_timeouts++;
            }
        }

        if (stress_client && !stress_started && desktop_pid != 0) {
            stress_started = true;
            stress = fork();
            if (stress == 0) {
                char *const stress_argv[] = {"STRESSTEST.ELF", "4",
                                            (char *)stress_mode, NULL};
                int failed = execv("/BIN/STRESSTEST.ELF", stress_argv);
                printf("GfxServer  : could not start the stress client "
                       "(execve %d)\n",
                       failed);
                exit(127);
            }
            printf("GfxServer  : stress client forked as pid %d\n", stress);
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
            if (stress > 0) {
                int reaped = waitpid_flags(stress, &status, ECHOS_WNOHANG);
                if (reaped == stress) {
                    printf("GfxServer  : stress client exited, status %llu\n",
                           status);
                    stress = -1;
                }
            }
        }

        uint64_t pass_end = getticks();
        if (pass_end >= pass_start) {
            uint64_t spent = pass_end - pass_start;
            busy_ticks += spent;
            busy_passes++;
            if (spent > busy_worst) {
                busy_worst = spent;
            }
        }

    }
}
