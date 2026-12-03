/*
 * EchOS — desktop environment (Milestone 19).
 *
 * The desktop owns the screen and composes every frame itself:
 *
 *   wallpaper (a pure vertical gradient, so any rectangle can be repainted
 *   from scratch without keeping a saved copy)
 *   + the window manager's windows, in z-order
 *   + the panel (start button, one button per running application, a network
 *     indicator and the boot uptime)
 *   + the launcher, while it is open
 *   + the mouse cursor, drawn with save-under so it never leaves a trail
 *
 * Applications draw into their own client surface with the gfx primitives;
 * the desktop never draws into a client and an application never draws into
 * the frame, so no application can paint over another window's decorations.
 *
 * Everything displayed is read from the kernel at the moment it is drawn:
 * uptime and ticks from the PIT, heap and allocator counters, the process
 * and thread counters, the process table and the real VFS directory, and
 * the link state of the emulated network device. Nothing here invents a
 * number.
 */

#include <echos/desktop.h>
#include <echos/gfx.h>
#include <echos/wm.h>
#include <echos/heap.h>
#include <echos/kprintf.h>
#include <echos/console.h>
#include <echos/ps2.h>
#include <echos/pit.h>
#include <echos/clock.h>
#include <echos/process.h>
#include <echos/thread.h>
#include <echos/scheduler.h>
#include <echos/vfs.h>
#include <echos/pmm.h>
#include <echos/syscall.h>
#include <echos/net.h>
#include <echos/bootinfo.h>
#include <limine.h>

#define PANEL_HEIGHT        32
#define PANEL_START_X       6
#define PANEL_START_W       80
#define PANEL_BUTTON_X      94
#define PANEL_BUTTON_W      150
#define PANEL_BUTTON_GAP    6
#define LAUNCHER_WIDTH      280
#define LAUNCHER_PAD        8
#define LAUNCHER_ITEM_H     32
#define APP_COUNT           3
#define CURSOR_W            12
#define CURSOR_H            18
#define MAX_ROW_TEXT        64

#define COLOR_WALL_TOP      0x0C1220u
#define COLOR_WALL_BOTTOM   0x1A2C42u
#define COLOR_PANEL         0x0E151Du
#define COLOR_PANEL_EDGE    0x1B2634u
#define COLOR_ACCENT        0x4C8DFFu
#define COLOR_TEXT          0xE6EDF3u
#define COLOR_TEXT_DIM      0x8C9AABu
#define COLOR_BUTTON        0x18222Eu
#define COLOR_BUTTON_ACTIVE 0x22344Au
#define COLOR_LAUNCHER      0x121B25u
#define COLOR_LAUNCHER_HOT  0x1E2C3Cu
#define COLOR_MONITOR_BG    0x121A24u
#define COLOR_FILES_BG      0x161E2Au
#define COLOR_ABOUT_BG      0x141C28u
#define COLOR_APP_HEADER    0x1B2838u
#define COLOR_LINK_UP       0x3FA659u
#define COLOR_LINK_DOWN     0x5A6472u

struct desktop_app {
    const char *title;
    struct wm_window *window;
    int32_t x;
    int32_t y;
    int32_t client_w;
    int32_t client_h;
};

struct desktop {
    struct wm wm;
    struct gfx_surface screen;
    struct desktop_app apps[APP_COUNT];
    int32_t width;
    int32_t height;
    int32_t cursor_x;
    int32_t cursor_y;
    int32_t hover; /* launcher item under the pointer, -1 for none */
    bool launcher_open;
    bool full_redraw;
    bool need_present;
    bool left_down;
    struct wm_window *dragging;
    int32_t drag_dx;
    int32_t drag_dy;
    uint64_t last_second;
    uint64_t frames;
    uint64_t input_events;
    uint64_t clicks;
};

static struct desktop desk;

/* ---- small string helpers (the kernel has no libc) ---------------------- */

static char *put_text(char *out, const char *text) {
    while (*text != '\0') *out++ = *text++;
    return out;
}

static char *put_u64(char *out, uint64_t value) {
    char digits[20];
    int count = 0;

    if (value == 0) digits[count++] = '0';
    while (value != 0) {
        digits[count++] = (char)('0' + (value % 10));
        value /= 10;
    }
    while (count > 0) *out++ = digits[--count];
    return out;
}

static char *put_u64_pad3(char *out, uint64_t value) {
    if (value < 100) *out++ = '0';
    if (value < 10) *out++ = '0';
    return put_u64(out, value);
}

static char *put_end(char *out) {
    *out = '\0';
    return out;
}

/* ---- geometry ---------------------------------------------------------- */

static struct gfx_rect screen_rect(void) {
    struct gfx_rect r = {0, 0, desk.width, desk.height};
    return r;
}

static struct gfx_rect panel_button_rect(uint32_t index) {
    struct gfx_rect r;
    r.x = PANEL_BUTTON_X + (int32_t)index * (PANEL_BUTTON_W + PANEL_BUTTON_GAP);
    r.y = 4;
    r.w = PANEL_BUTTON_W;
    r.h = PANEL_HEIGHT - 8;
    return r;
}

static struct gfx_rect launcher_box(void) {
    struct gfx_rect r;
    r.x = PANEL_START_X;
    r.y = PANEL_HEIGHT + 6;
    r.w = LAUNCHER_WIDTH;
    r.h = LAUNCHER_PAD * 2 + APP_COUNT * LAUNCHER_ITEM_H;
    return r;
}

static struct gfx_rect launcher_item_rect(uint32_t index) {
    struct gfx_rect box = launcher_box();
    struct gfx_rect item;
    item.x = box.x + LAUNCHER_PAD;
    item.y = box.y + LAUNCHER_PAD + (int32_t)index * LAUNCHER_ITEM_H;
    item.w = box.w - 2 * LAUNCHER_PAD;
    item.h = LAUNCHER_ITEM_H - 4;
    return item;
}

static int32_t launcher_item_at(int32_t x, int32_t y) {
    for (uint32_t i = 0; i < APP_COUNT; i++) {
        if (gfx_rect_contains(launcher_item_rect(i), x, y)) return (int32_t)i;
    }
    return -1;
}

/* ---- wallpaper --------------------------------------------------------- */

/*
 * The wallpaper is a pure function of y, so any rectangle can be repainted
 * without a saved copy: moving a window repaints the area it left with the
 * same gradient it would have had at boot.
 *
 * The interpolation runs across the whole surface height, not across the
 * rectangle being repaired, which is exactly what makes a repair produce
 * the same pixels as the original full paint. Computing it from the
 * rectangle's own height (the first version did) gave a different gradient
 * for every repair.
 */
static void wallpaper_into(struct gfx_surface *surface, int32_t height,
                           struct gfx_rect region) {
    if (surface == NULL || height < 2) return;

    struct gfx_rect clipped = gfx_intersect(region, (struct gfx_rect){0, 0,
                                                                     surface->width,
                                                                     surface->height});
    if (gfx_rect_empty(clipped)) return;

    for (int32_t row = 0; row < clipped.h; row++) {
        int32_t y = clipped.y + row;
        uint32_t alpha = (uint32_t)(((int64_t)y * 255) / (height - 1));
        struct gfx_rect line = {clipped.x, y, clipped.w, 1};
        gfx_fill_rect(surface, line,
                      gfx_blend(COLOR_WALL_TOP, COLOR_WALL_BOTTOM, alpha));
    }
}

static void wallpaper_region(struct gfx_rect r) {
    wallpaper_into(&desk.wm.back, desk.height, r);
}

/* ---- applications ------------------------------------------------------ */

static void draw_row(struct gfx_surface *surface, int32_t *y, const char *line) {
    gfx_text(surface, 10, *y, line, 1, COLOR_TEXT);
    *y += 14;
}

static void app_monitor_draw(struct wm_window *window) {
    struct gfx_surface *surface = &window->client;
    char line[MAX_ROW_TEXT];
    char *p;
    int32_t y = 34;

    gfx_surface_fill(surface, COLOR_MONITOR_BG);
    gfx_fill_rect(surface, (struct gfx_rect){0, 0, surface->width, 24}, COLOR_APP_HEADER);
    gfx_text(surface, 10, 8, "system monitor", 1, COLOR_TEXT);

    uint64_t ms = timer_uptime_ms();

    p = put_text(line, "uptime    ");
    p = put_u64(p, ms / 1000);
    p = put_text(p, ".");
    p = put_u64_pad3(p, ms % 1000);
    p = put_text(p, " s");
    put_end(p);
    draw_row(surface, &y, line);

    p = put_text(line, "ticks     ");
    p = put_u64(p, timer_ticks());
    put_end(p);
    draw_row(surface, &y, line);

    p = put_text(line, "heap      ");
    p = put_u64(p, heap_used_bytes() / 1024);
    p = put_text(p, " KiB used, ");
    p = put_u64(p, heap_free_bytes() / 1024);
    p = put_text(p, " KiB free");
    put_end(p);
    draw_row(surface, &y, line);

    p = put_text(line, "processes ");
    p = put_u64(p, process_count());
    p = put_text(p, " created, ");
    p = put_u64(p, thread_count());
    p = put_text(p, " threads");
    put_end(p);
    draw_row(surface, &y, line);

    p = put_text(line, "memory    ");
    p = put_u64(p, pmm_free_frame_count() * 4);
    p = put_text(p, " KiB frames free");
    put_end(p);
    draw_row(surface, &y, line);

    p = put_text(line, "syscalls  ");
    p = put_u64(p, syscall_count());
    p = put_text(p, " calls");
    put_end(p);
    draw_row(surface, &y, line);
}

static void app_files_draw(struct wm_window *window) {
    struct gfx_surface *surface = &window->client;
    char line[MAX_ROW_TEXT];

    gfx_surface_fill(surface, COLOR_FILES_BG);
    gfx_fill_rect(surface, (struct gfx_rect){0, 0, surface->width, 24}, COLOR_APP_HEADER);
    gfx_text(surface, 10, 8, "files  /", 1, COLOR_TEXT);

    struct vfs_node root;
    if (!vfs_lookup("/", &root)) {
        gfx_text(surface, 10, 40, "no filesystem is mounted", 1, COLOR_TEXT_DIM);
        return;
    }

    int32_t y = 34;
    for (uint64_t i = 0; i < 14; i++) {
        struct vfs_dirent entry;
        if (!vfs_readdir(&root, i, &entry)) break;

        char name[VFS_NAME_MAX];
        uint32_t length = 0;
        while (entry.name[length] != '\0' && length + 1 < sizeof(name)) {
            name[length] = entry.name[length];
            length++;
        }
        if (length > 34) length = 34;
        name[length] = '\0';

        char *p = line;
        p = put_text(p, entry.type == VFS_NODE_DIRECTORY ? "<dir> " : "      ");
        p = put_text(p, name);
        if (entry.type != VFS_NODE_DIRECTORY) {
            p = put_text(p, "  ");
            p = put_u64(p, entry.size);
            p = put_text(p, " B");
        }
        put_end(p);
        draw_row(surface, &y, line);
    }
}

static void app_about_draw(struct wm_window *window) {
    struct gfx_surface *surface = &window->client;
    char line[MAX_ROW_TEXT];
    char *p;
    int32_t y = 58;

    gfx_surface_fill(surface, COLOR_ABOUT_BG);
    gfx_fill_rect(surface, (struct gfx_rect){0, 0, surface->width, 24}, COLOR_APP_HEADER);
    gfx_text(surface, 10, 8, "about", 1, COLOR_TEXT);

    /* The 2x title is 16 px tall, so the rows below start at 58. */
    gfx_text(surface, 14, 32, "EchOS v0.1", 2, COLOR_TEXT);

    p = put_text(line, "x86_64, freestanding C17 and assembly");
    put_end(p);
    gfx_text(surface, 14, y, line, 1, COLOR_TEXT_DIM);
    y += 14;

    p = put_text(line, "screen    ");
    p = put_u64(p, (uint64_t)desk.width);
    p = put_text(p, "x");
    p = put_u64(p, (uint64_t)desk.height);
    put_end(p);
    gfx_text(surface, 14, y, line, 1, COLOR_TEXT_DIM);
    y += 14;

    p = put_text(line, "back buffer ");
    p = put_u64(p, ((uint64_t)desk.width * (uint64_t)desk.height * 4u) / 1024);
    p = put_text(p, " KiB");
    put_end(p);
    gfx_text(surface, 14, y, line, 1, COLOR_TEXT_DIM);
    y += 14;

    gfx_text(surface, 14, y, "software compositor, no GPU driver", 1,
             COLOR_TEXT_DIM);
}

static void app_draw(uint32_t index) {
    if (index >= APP_COUNT) return;
    struct wm_window *window = desk.apps[index].window;
    if (window == NULL || !window->visible) return;

    switch (index) {
        case 0: app_monitor_draw(window); break;
        case 1: app_files_draw(window); break;
        default: app_about_draw(window); break;
    }
}

/* ---- panel and launcher ------------------------------------------------ */

static void panel_uptime_text(char *out) {
    uint64_t seconds = timer_uptime_ms() / 1000;
    char *p = put_text(out, "UP ");
    p = put_u64(p, seconds);
    p = put_text(p, " s");
    put_end(p);
}

static void desktop_paint_panel(void) {
    struct gfx_surface *back = &desk.wm.back;
    struct gfx_rect panel = {0, 0, desk.width, PANEL_HEIGHT};

    gfx_fill_rect(back, panel, COLOR_PANEL);
    gfx_fill_rect(back, (struct gfx_rect){0, PANEL_HEIGHT - 1, desk.width, 1},
                  COLOR_PANEL_EDGE);

    struct gfx_rect start = {PANEL_START_X, 4, PANEL_START_W, PANEL_HEIGHT - 8};
    gfx_round_rect(back, start, 6, desk.launcher_open ? COLOR_ACCENT : COLOR_BUTTON);
    gfx_text(back, start.x + (start.w - gfx_text_width("EchOS", 1)) / 2,
             start.y + (start.h - 8) / 2, "EchOS", 1, COLOR_TEXT);

    for (uint32_t i = 0; i < APP_COUNT; i++) {
        struct gfx_rect button = panel_button_rect(i);
        struct wm_window *window = desk.apps[i].window;
        bool active = window != NULL && window->visible && window->focused;

        gfx_round_rect(back, button, 6, active ? COLOR_BUTTON_ACTIVE : COLOR_BUTTON);
        if (active) gfx_outline(back, button, 1, COLOR_ACCENT);
        gfx_text(back, button.x + 10, button.y + (button.h - 8) / 2,
                 desk.apps[i].title, 1, active ? COLOR_TEXT : COLOR_TEXT_DIM);
    }

    bool link = net_link_up() && net_dhcp_bound();
    int32_t indicator_x = desk.width - 170;
    gfx_fill_rect(back, (struct gfx_rect){indicator_x, 12, 8, 8},
                  link ? COLOR_LINK_UP : COLOR_LINK_DOWN);
    gfx_text(back, indicator_x + 14, 12, link ? "NET" : "NO NET", 1, COLOR_TEXT_DIM);

    char uptime[MAX_ROW_TEXT];
    panel_uptime_text(uptime);
    gfx_text(back, desk.width - 12 - gfx_text_width(uptime, 1), 12, uptime, 1,
             COLOR_TEXT);

    wm_damage(&desk.wm, panel);
}

static void desktop_paint_launcher(void) {
    struct wm *wm = &desk.wm;
    struct gfx_rect box = launcher_box();
    struct gfx_rect shadow = {box.x + 4, box.y + 4, box.w, box.h};

    gfx_fill_rect_alpha(&wm->back, shadow, 0x000000u, 110);
    gfx_round_rect(&wm->back, box, 8, COLOR_LAUNCHER);
    gfx_outline(&wm->back, box, 1, COLOR_PANEL_EDGE);

    for (uint32_t i = 0; i < APP_COUNT; i++) {
        struct gfx_rect item = launcher_item_rect(i);
        if ((int32_t)i == desk.hover) {
            gfx_round_rect(&wm->back, item, 5, COLOR_LAUNCHER_HOT);
        }
        gfx_text(&wm->back, item.x + 10, item.y + (item.h - 8) / 2,
                 desk.apps[i].title, 1, COLOR_TEXT);
    }

    struct gfx_rect damage = {box.x - 4, box.y - 4, box.w + 8, box.h + 8};
    wm_damage(wm, damage);
}

/* ---- cursor ------------------------------------------------------------ */

static const uint8_t cursor_shape[CURSOR_H] = {
    12, 12, 12, 12, 12, 12, 12, 12, 12, 11, 10, 9, 7, 5, 3, 2, 1, 1,
};

static uint32_t cursor_under[CURSOR_W * CURSOR_H];
static bool cursor_saved;
static int32_t cursor_saved_x;
static int32_t cursor_saved_y;

static uint32_t cursor_read(int32_t x, int32_t y) {
    if (x < 0 || y < 0 || x >= desk.width || y >= desk.height) return 0;
    return desk.wm.back.pixels[(int64_t)y * desk.wm.back.stride + x] & 0xFFFFFFu;
}

static void cursor_restore(void) {
    if (!cursor_saved) return;

    for (uint32_t row = 0; row < CURSOR_H; row++) {
        for (uint32_t col = 0; col < CURSOR_W; col++) {
            gfx_fill_rect(&desk.wm.back,
                          (struct gfx_rect){cursor_saved_x + (int32_t)col,
                                            cursor_saved_y + (int32_t)row, 1, 1},
                          cursor_under[row * CURSOR_W + col]);
        }
    }
    wm_damage(&desk.wm, (struct gfx_rect){cursor_saved_x, cursor_saved_y,
                                          CURSOR_W, CURSOR_H});
    cursor_saved = false;
}

static void cursor_paint(void) {
    cursor_restore();

    for (uint32_t row = 0; row < CURSOR_H; row++) {
        for (uint32_t col = 0; col < CURSOR_W; col++) {
            int32_t x = desk.cursor_x + (int32_t)col;
            int32_t y = desk.cursor_y + (int32_t)row;
            cursor_under[row * CURSOR_W + col] = cursor_read(x, y);
        }
    }
    cursor_saved_x = desk.cursor_x;
    cursor_saved_y = desk.cursor_y;
    cursor_saved = true;

    for (uint32_t row = 0; row < CURSOR_H; row++) {
        uint32_t width = cursor_shape[row];
        if (width > CURSOR_W) width = CURSOR_W;
        for (uint32_t col = 0; col < width; col++) {
            bool edge = col == 0 || col + 1 == width || row == 0 ||
                        row + 1 == CURSOR_H;
            gfx_fill_rect(&desk.wm.back,
                          (struct gfx_rect){desk.cursor_x + (int32_t)col,
                                            desk.cursor_y + (int32_t)row, 1, 1},
                          edge ? 0x000000u : 0xFFFFFFu);
        }
    }
    wm_damage(&desk.wm, (struct gfx_rect){desk.cursor_x, desk.cursor_y,
                                          CURSOR_W, CURSOR_H});
}

/* ---- drawing driver ---------------------------------------------------- */

static void desktop_mark(struct gfx_rect region) {
    struct gfx_rect clipped = gfx_intersect(region, screen_rect());
    if (gfx_rect_empty(clipped)) return;
    wallpaper_region(clipped);
    wm_damage(&desk.wm, clipped);
}

static void desktop_mark_window(struct wm_window *window) {
    if (window == NULL) return;
    struct gfx_rect outer = window->frame;
    outer.x -= WM_SHADOW;
    outer.y -= WM_SHADOW;
    outer.w += WM_SHADOW;
    outer.h += WM_SHADOW;
    desktop_mark(outer);
}

static void desktop_present(void) {
    struct wm *wm = &desk.wm;

    cursor_restore();

    if (desk.full_redraw) {
        desktop_mark(screen_rect());
        desk.full_redraw = false;
    }

    wm_compose(wm);
    desktop_paint_panel();
    if (desk.launcher_open) desktop_paint_launcher();
    cursor_paint();
    wm_present(wm, &desk.screen);

    desk.frames++;
}

/* ---- input ------------------------------------------------------------- */

static void desktop_launch(uint32_t index) {
    if (index >= APP_COUNT) return;

    desk.launcher_open = false;
    desktop_mark(launcher_box());

    struct wm_window *window = desk.apps[index].window;
    if (window == NULL || !window->visible) {
        kprintf("Desktop    : no window for '%s'\n", desk.apps[index].title);
        return;
    }
    app_draw(index);
    wm_damage(&desk.wm, wm_client_rect(window));
    wm_unminimize(&desk.wm, window);
    wm_focus(&desk.wm, window);
    kprintf("Desktop    : launcher -> '%s'\n", desk.apps[index].title);
    desk.need_present = true;
}

static void desktop_toggle_launcher(void) {
    if (desk.launcher_open) {
        desk.launcher_open = false;
        desk.hover = -1;
        desktop_mark(launcher_box());
        kprintf("Desktop    : launcher closed\n");
    } else {
        desk.launcher_open = true;
        kprintf("Desktop    : launcher opened\n");
    }
    desk.need_present = true;
}

static void desktop_click(int32_t x, int32_t y) {
    desk.clicks++;

    if (desk.launcher_open) {
        int32_t item = launcher_item_at(x, y);
        if (item >= 0) {
            kprintf("Desktop    : click at (%d,%d) -> launcher item '%s'\n", x, y,
                    desk.apps[item].title);
            desktop_launch((uint32_t)item);
            return;
        }
        desk.launcher_open = false;
        desk.hover = -1;
        desktop_mark(launcher_box());
        kprintf("Desktop    : click at (%d,%d) -> launcher closed\n", x, y);
        desk.need_present = true;
        return;
    }

    if (y < PANEL_HEIGHT) {
        if (x >= PANEL_START_X && x < PANEL_START_X + PANEL_START_W) {
            kprintf("Desktop    : click at (%d,%d) -> start button\n", x, y);
            desktop_toggle_launcher();
            return;
        }
        for (uint32_t i = 0; i < APP_COUNT; i++) {
            if (!gfx_rect_contains(panel_button_rect(i), x, y)) continue;

            struct wm_window *window = desk.apps[i].window;
            kprintf("Desktop    : click at (%d,%d) -> taskbar '%s'\n", x, y,
                    desk.apps[i].title);
            if (window == NULL || !window->visible) return;

            if (!window->mapped) {
                wm_unminimize(&desk.wm, window);
            } else {
                wm_focus(&desk.wm, window);
            }
            kprintf("Desktop    : focus -> '%s'\n", desk.apps[i].title);
            desk.need_present = true;
            return;
        }
        return;
    }

    struct wm_window *window = NULL;
    if (wm_close_button_at(&desk.wm, x, y, &window)) {
        desktop_mark_window(window);
        kprintf("Desktop    : click at (%d,%d) -> close '%s'\n", x, y,
                window->title);
        wm_close(&desk.wm, window);
        kprintf("Desktop    : window closed, %u window(s) left\n",
                wm_window_count(&desk.wm));
        desk.need_present = true;
        return;
    }
    if (wm_maximize_button_at(&desk.wm, x, y, &window)) {
        desktop_mark_window(window);
        if (window->maximized) {
            wm_unmaximize(&desk.wm, window);
        } else {
            wm_maximize(&desk.wm, window);
        }
        kprintf("Desktop    : click at (%d,%d) -> %s '%s'\n", x, y,
                window->maximized ? "maximized" : "restored", window->title);
        desk.need_present = true;
        return;
    }
    if (wm_title_at(&desk.wm, x, y, &window)) {
        desk.dragging = window;
        desk.drag_dx = x - window->frame.x;
        desk.drag_dy = y - window->frame.y;
        wm_focus(&desk.wm, window);
        kprintf("Desktop    : click at (%d,%d) -> title '%s'\n", x, y,
                window->title);
        kprintf("Desktop    : focus -> '%s'\n", window->title);
        desk.need_present = true;
        return;
    }

    window = wm_at(&desk.wm, x, y);
    if (window != NULL) {
        wm_focus(&desk.wm, window);
        kprintf("Desktop    : click at (%d,%d) -> client of '%s'\n", x, y,
                window->title);
        kprintf("Desktop    : focus -> '%s'\n", window->title);
        desk.need_present = true;
        return;
    }

    kprintf("Desktop    : click at (%d,%d) -> wallpaper\n", x, y);
}

static int32_t clamp_axis(int32_t value, int32_t limit) {
    if (value < 0) return 0;
    if (value > limit - 1) return limit - 1;
    return value;
}

static void desktop_mouse(const struct ps2_mouse_event *event) {
    desk.input_events++;

    if (!event->overflow) {
        int32_t x = clamp_axis(desk.cursor_x + event->dx, desk.width);
        int32_t y = clamp_axis(desk.cursor_y - event->dy, desk.height);
        if (x != desk.cursor_x || y != desk.cursor_y) {
            desk.cursor_x = x;
            desk.cursor_y = y;
            desk.need_present = true;
        }
    }

    if (desk.dragging != NULL && (event->buttons & 1u) != 0) {
        wm_move(&desk.wm, desk.dragging, desk.cursor_x - desk.drag_dx,
                desk.cursor_y - desk.drag_dy);
        desk.need_present = true;
    }

    if (desk.launcher_open) {
        int32_t hover = launcher_item_at(desk.cursor_x, desk.cursor_y);
        if (hover != desk.hover) {
            desk.hover = hover;
            desk.need_present = true;
        }
    }

    bool pressed = (event->buttons & 1u) != 0;
    if (pressed && !desk.left_down) {
        desk.left_down = true;
        desktop_click(desk.cursor_x, desk.cursor_y);
    } else if (!pressed && desk.left_down) {
        desk.left_down = false;
        desk.dragging = NULL;
    }
}

static void desktop_key(const struct ps2_key_event *event) {
    if (!event->pressed) return;
    desk.input_events++;

    switch (event->scancode) {
        case 0x01: /* Escape */
            if (desk.launcher_open) {
                desk.launcher_open = false;
                desk.hover = -1;
                desktop_mark(launcher_box());
                kprintf("Desktop    : key Escape -> launcher closed\n");
                desk.need_present = true;
            }
            return;
        case 0x0F: { /* Tab */
            struct wm_window *before = wm_focused(&desk.wm);
            wm_focus_next(&desk.wm);
            struct wm_window *after = wm_focused(&desk.wm);
            if (after != NULL && after != before) {
                kprintf("Desktop    : key Tab -> focus '%s'\n", after->title);
            } else {
                kprintf("Desktop    : key Tab -> focus unchanged\n");
            }
            desk.need_present = true;
            return;
        }
        default:
            return;
    }
}

/* ---- startup ----------------------------------------------------------- */

static bool desktop_start(void) {
    if (framebuffer_request.response == NULL ||
        framebuffer_request.response->framebuffer_count == 0) {
        return false;
    }

    const struct limine_framebuffer *fb = framebuffer_request.response->framebuffers[0];
    if (fb == NULL || fb->address == NULL) return false;
    if (fb->bpp != 32 || fb->memory_model != LIMINE_FRAMEBUFFER_RGB) return false;
    if (fb->red_mask_shift != 16 || fb->green_mask_shift != 8 ||
        fb->blue_mask_shift != 0) {
        kprintf("Desktop    : unsupported channel layout (R %u G %u B %u)\n",
                (unsigned)fb->red_mask_shift, (unsigned)fb->green_mask_shift,
                (unsigned)fb->blue_mask_shift);
        return false;
    }
    if (fb->width < 640 || fb->height < 480) return false;

    gfx_surface_wrap(&desk.screen, fb->address, (int32_t)fb->width,
                     (int32_t)fb->height, (int32_t)(fb->pitch / 4));
    desk.width = (int32_t)fb->width;
    desk.height = (int32_t)fb->height;

    if (!wm_init(&desk.wm, desk.width, desk.height, PANEL_HEIGHT)) {
        kprintf("Desktop    : could not allocate a %dx%d back buffer\n",
                desk.width, desk.height);
        return false;
    }

    /*
     * The compositor and the text console both write to the framebuffer, so
     * the desktop detaches the console before it paints its first frame.
     * Kernel logging continues on COM1 and never paints over the desktop.
     */
    console_detach_framebuffer();

    desk.apps[0].title = "System Monitor";
    desk.apps[0].x = 80;
    desk.apps[0].y = 96;
    desk.apps[0].client_w = 460;
    desk.apps[0].client_h = 240;

    desk.apps[1].title = "Files";
    desk.apps[1].x = 300;
    desk.apps[1].y = 250;
    desk.apps[1].client_w = 520;
    desk.apps[1].client_h = 300;

    desk.apps[2].title = "About EchOS";
    desk.apps[2].x = 880;
    desk.apps[2].y = 120;
    desk.apps[2].client_w = 340;
    desk.apps[2].client_h = 170;

    for (uint32_t i = 0; i < APP_COUNT; i++) {
        desk.apps[i].window = wm_open(&desk.wm, desk.apps[i].title,
                                      desk.apps[i].x, desk.apps[i].y,
                                      desk.apps[i].client_w, desk.apps[i].client_h);
        if (desk.apps[i].window == NULL) {
            kprintf("Desktop    : FAILED to open '%s'\n", desk.apps[i].title);
            wm_shutdown(&desk.wm);
            return false;
        }
        app_draw(i);
    }
    /* The Files window is the last one opened, so it is the focused one. */
    wm_focus(&desk.wm, desk.apps[1].window);

    desk.cursor_x = desk.width / 2;
    desk.cursor_y = desk.height / 2;
    desk.hover = -1;
    desk.last_second = timer_uptime_ms() / 1000;
    desk.full_redraw = true;
    desk.need_present = false;
    desktop_present();

    kprintf("Desktop    : screen %dx%d, %u windows, back buffer %llu KiB\n",
            desk.width, desk.height, wm_window_count(&desk.wm),
            ((uint64_t)desk.width * (uint64_t)desk.height * 4u) / 1024);
    kprintf("Desktop    : ready, cursor at (%d,%d), panel %d px\n",
            desk.cursor_x, desk.cursor_y, PANEL_HEIGHT);
    return true;
}

void desktop_run(void) {
    if (!desktop_start()) {
        kprintf("Desktop    : FAILED to start, the kernel stays idle\n");
        for (;;) {
            __asm__ volatile("hlt");
            thread_yield();
            scheduler_reap_all();
        }
    }

    for (;;) {
        struct ps2_mouse_event mouse;
        while (ps2_poll_mouse(&mouse)) desktop_mouse(&mouse);

        struct ps2_key_event key;
        while (ps2_poll_key(&key)) desktop_key(&key);

        uint64_t second = timer_uptime_ms() / 1000;
        if (second != desk.last_second) {
            desk.last_second = second;
            app_draw(0);
            wm_damage(&desk.wm, wm_client_rect(desk.apps[0].window));
            wm_damage(&desk.wm, (struct gfx_rect){desk.width - 120, 0, 120,
                                                  PANEL_HEIGHT});
            desk.need_present = true;
        }

        if (desk.need_present) {
            desk.need_present = false;
            desktop_present();
        }

        __asm__ volatile("hlt");
        thread_yield();
        scheduler_reap_all();
    }
}

/* ---- boot-time verification -------------------------------------------- */

enum { TEST_W = 64, TEST_H = 48 };

struct test_canvas {
    struct gfx_surface surface;
    uint32_t pixels[TEST_W * TEST_H];
};

/*
 * Every check prints the line it failed on, so a regression names the
 * primitive instead of only failing the boot.
 */
#define TEST_CHECK(condition)                                                 \
    do {                                                                      \
        if (!(condition)) {                                                   \
            kprintf("SELFTEST    : graphics check failed at line %u\n",         \
                    (unsigned)__LINE__);                                      \
            ok = false;                                                       \
        }                                                                     \
    } while (0)

static void test_clear(struct test_canvas *canvas) {
    for (int i = 0; i < TEST_W * TEST_H; i++) canvas->pixels[i] = 0;
}

static uint32_t test_pixel(const struct test_canvas *canvas, int32_t x, int32_t y) {
    if (x < 0 || y < 0 || x >= TEST_W || y >= TEST_H) return 0xFFFFFFFFu;
    return canvas->pixels[y * TEST_W + x] & 0xFFFFFFu;
}

bool desktop_self_test(void) {
    uint64_t heap_before = heap_used_bytes();
    bool ok = true;

    static struct test_canvas canvas;
    gfx_surface_wrap(&canvas.surface, canvas.pixels, TEST_W, TEST_H, TEST_W);

    /*
     * Blend: half of red over blue keeps half of the blue as well, so the
     * midpoint is 0x80007F -- rounding to nearest, not to 0x80.
     */
    TEST_CHECK(gfx_blend(0x0000FFu, 0xFF0000u, 128) == 0x80007Fu);
    TEST_CHECK(gfx_blend(0x123456u, 0xABCDEFu, 0) == 0x123456u);
    TEST_CHECK(gfx_blend(0x123456u, 0xABCDEFu, 255) == 0xABCDEFu);
    TEST_CHECK(gfx_blend(0x000000u, 0xFFFFFFu, 128) == 0x808080u);

    /* Clipping: a full-surface fill only lands inside the clip. */
    test_clear(&canvas);
    gfx_set_clip(&canvas.surface, (struct gfx_rect){8, 8, 16, 16});
    gfx_fill_rect(&canvas.surface, (struct gfx_rect){0, 0, TEST_W, TEST_H}, 0xFF0000u);
    TEST_CHECK(test_pixel(&canvas, 8, 8) == 0xFF0000u);
    TEST_CHECK(test_pixel(&canvas, 23, 23) == 0xFF0000u);
    TEST_CHECK(test_pixel(&canvas, 7, 8) == 0x000000u);
    TEST_CHECK(test_pixel(&canvas, 24, 23) == 0x000000u);
    TEST_CHECK(test_pixel(&canvas, 8, 24) == 0x000000u);
    gfx_clear_clip(&canvas.surface);

    /* Negative origins are clipped, not wrapped. */
    test_clear(&canvas);
    gfx_fill_rect(&canvas.surface, (struct gfx_rect){-4, -4, 10, 10}, 0x00FF00u);
    TEST_CHECK(test_pixel(&canvas, 0, 0) == 0x00FF00u);
    TEST_CHECK(test_pixel(&canvas, 5, 5) == 0x00FF00u);
    TEST_CHECK(test_pixel(&canvas, 6, 5) == 0x000000u);

    /* Gradient: both ends exact, the middle strictly between them. */
    test_clear(&canvas);
    gfx_gradient_vertical(&canvas.surface, (struct gfx_rect){0, 0, 10, 10},
                          0x000000u, 0xFFFFFFu);
    TEST_CHECK(test_pixel(&canvas, 0, 0) == 0x000000u);
    TEST_CHECK(test_pixel(&canvas, 9, 9) == 0xFFFFFFu);
    uint32_t middle = test_pixel(&canvas, 0, 5);
    TEST_CHECK(middle != 0x000000u && middle != 0xFFFFFFu);
    TEST_CHECK(test_pixel(&canvas, 5, 5) == middle); /* constant per row */

    /* Rounded corners: cut at the corner, full width in the middle. */
    test_clear(&canvas);
    gfx_round_rect(&canvas.surface, (struct gfx_rect){10, 10, 20, 20}, 4, 0x00FF00u);
    TEST_CHECK(test_pixel(&canvas, 10, 10) == 0x000000u);
    TEST_CHECK(test_pixel(&canvas, 13, 10) == 0x000000u);
    TEST_CHECK(test_pixel(&canvas, 14, 10) == 0x00FF00u);
    TEST_CHECK(test_pixel(&canvas, 25, 10) == 0x00FF00u);
    TEST_CHECK(test_pixel(&canvas, 26, 10) == 0x000000u);
    TEST_CHECK(test_pixel(&canvas, 10, 20) == 0x00FF00u);
    TEST_CHECK(test_pixel(&canvas, 29, 20) == 0x00FF00u);
    TEST_CHECK(test_pixel(&canvas, 19, 29) == 0x00FF00u);
    TEST_CHECK(test_pixel(&canvas, 10, 29) == 0x000000u);
    TEST_CHECK(test_pixel(&canvas, 10, 30) == 0x000000u);

    /* Disc: the four cardinal points, and nothing outside the radius. */
    test_clear(&canvas);
    gfx_disc(&canvas.surface, 32, 24, 10, 0xABCDEFu);
    TEST_CHECK(test_pixel(&canvas, 42, 24) == 0xABCDEFu);
    TEST_CHECK(test_pixel(&canvas, 22, 24) == 0xABCDEFu);
    TEST_CHECK(test_pixel(&canvas, 32, 14) == 0xABCDEFu);
    TEST_CHECK(test_pixel(&canvas, 32, 34) == 0xABCDEFu);
    TEST_CHECK(test_pixel(&canvas, 43, 24) == 0x000000u);
    TEST_CHECK(test_pixel(&canvas, 32, 13) == 0x000000u);

    /* Alpha rectangle over a known background. */
    test_clear(&canvas);
    gfx_fill_rect(&canvas.surface, (struct gfx_rect){0, 0, 8, 8}, 0x000000u);
    gfx_fill_rect_alpha(&canvas.surface, (struct gfx_rect){0, 0, 8, 8},
                        0xFFFFFFu, 128);
    TEST_CHECK(test_pixel(&canvas, 0, 0) == 0x808080u);
    TEST_CHECK(test_pixel(&canvas, 7, 7) == 0x808080u);
    TEST_CHECK(test_pixel(&canvas, 8, 0) == 0x000000u);

    /* Text: the leftmost column of 'A' is clear, its second is set. */
    test_clear(&canvas);
    gfx_text(&canvas.surface, 0, 0, "A", 1, 0xFFFFFFu);
    TEST_CHECK(test_pixel(&canvas, 0, 0) == 0x000000u);
    TEST_CHECK(test_pixel(&canvas, 2, 0) == 0xFFFFFFu);
    TEST_CHECK(test_pixel(&canvas, 1, 1) == 0xFFFFFFu);
    TEST_CHECK(gfx_text_width("AB", 2) == 32);

    /*
     * Wallpaper: a repair of a strip must reproduce the pixels of a full
     * paint, because the gradient is a function of the surface row only.
     */
    static struct test_canvas full;
    static struct test_canvas strip;
    gfx_surface_wrap(&full.surface, full.pixels, TEST_W, TEST_H, TEST_W);
    gfx_surface_wrap(&strip.surface, strip.pixels, TEST_W, TEST_H, TEST_W);
    test_clear(&full);
    test_clear(&strip);
    wallpaper_into(&full.surface, TEST_H,
                    (struct gfx_rect){0, 0, TEST_W, TEST_H});
    wallpaper_into(&strip.surface, TEST_H, (struct gfx_rect){0, 20, TEST_W, 10});
    TEST_CHECK(test_pixel(&full, 0, 0) == 0x0C1220u);
    TEST_CHECK(test_pixel(&full, 0, TEST_H - 1) == 0x1A2C42u);
    TEST_CHECK(test_pixel(&strip, 0, 20) == test_pixel(&full, 0, 20));
    TEST_CHECK(test_pixel(&strip, 0, 29) == test_pixel(&full, 0, 29));
    TEST_CHECK(test_pixel(&full, 0, 20) != test_pixel(&full, 0, 29));
    TEST_CHECK(test_pixel(&strip, 0, 19) == 0x000000u);
    TEST_CHECK(test_pixel(&strip, 0, 30) == 0x000000u);

    /* Blit region: only the copied area changes. */
    test_clear(&canvas);
    static struct test_canvas source;
    gfx_surface_wrap(&source.surface, source.pixels, TEST_W, TEST_H, TEST_W);
    for (int i = 0; i < TEST_W * TEST_H; i++) source.pixels[i] = 0x0A0B0Cu;
    gfx_blit_region(&canvas.surface, 4, 4, &source.surface, 0, 0, 10, 10);
    TEST_CHECK(test_pixel(&canvas, 4, 4) == 0x0A0B0Cu);
    TEST_CHECK(test_pixel(&canvas, 13, 13) == 0x0A0B0Cu);
    TEST_CHECK(test_pixel(&canvas, 14, 13) == 0x000000u);
    TEST_CHECK(test_pixel(&canvas, 3, 4) == 0x000000u);

    /*
     * Windows. Two overlapping windows: the second one is on top until the
     * first is focused, and focusing moves it above the second. Their client
     * colours differ, so the overlap pixel proves the z-order.
     */
    static struct wm manager;
    static uint32_t screen_pixels[200 * 120];
    static struct gfx_surface screen;

    TEST_CHECK(wm_init(&manager, 200, 120, 20));
    gfx_surface_fill(&manager.back, 0x000010u);
    gfx_surface_wrap(&screen, screen_pixels, 200, 120, 200);
    gfx_surface_fill(&screen, 0xFFFFFFu);

    struct wm_window *first = wm_open(&manager, "first", 10, 30, 60, 40);
    struct wm_window *second = wm_open(&manager, "second", 40, 50, 60, 40);
    TEST_CHECK(first != NULL && second != NULL);

    if (first != NULL && second != NULL) {
        gfx_surface_fill(&first->client, 0x111111u);
        gfx_surface_fill(&second->client, 0x222222u);

        wm_compose(&manager);
        TEST_CHECK(manager.back.pixels[85 * 200 + 50] == 0x222222u);

        wm_focus(&manager, first);
        wm_compose(&manager);
        TEST_CHECK(manager.back.pixels[85 * 200 + 50] == 0x111111u);

        wm_focus_next(&manager);
        wm_compose(&manager);
        TEST_CHECK(wm_focused(&manager) == second);
        TEST_CHECK(manager.back.pixels[85 * 200 + 50] == 0x222222u);

        wm_move(&manager, second, 40, 20);
        TEST_CHECK(second->frame.y == 20);
        wm_move(&manager, second, 40, -100);
        TEST_CHECK(second->frame.y == 20);
        wm_move(&manager, second, 40, 50);

        TEST_CHECK(wm_at(&manager, 45, 55) == second);
        TEST_CHECK(wm_at(&manager, 200, 200) == NULL);

        wm_minimize(&manager, second);
        wm_compose(&manager);
        TEST_CHECK(wm_focused(&manager) == first);
        TEST_CHECK(manager.back.pixels[85 * 200 + 50] == 0x111111u);
        wm_unminimize(&manager, second);
        wm_compose(&manager);
        TEST_CHECK(wm_focused(&manager) == second);

        /*
         * The window manager never erases a closed window's pixels: the
         * desktop repaints the vacated area (desktop_mark does that in the
         * real shell) and the manager then recomposes the windows above it.
         */
        struct gfx_rect vacated = first->frame;
        wm_close(&manager, first);
        gfx_fill_rect(&manager.back, vacated, 0x000010u);
        wm_compose(&manager);
        TEST_CHECK(wm_window_count(&manager) == 1);
        TEST_CHECK(manager.back.pixels[80 * 200 + 20] == 0x000010u);

        /*
         * Presentation copies exactly the damaged rectangle and leaves every
         * pixel outside it untouched. Flush the damage accumulated by the
         * window operations first, then damage one 10x10 rectangle and prove
         * that is all that reaches the screen.
         */
        wm_present(&manager, &screen);
        gfx_surface_fill(&screen, 0xFFFFFFu);

        wm_damage(&manager, (struct gfx_rect){0, 0, 10, 10});
        struct gfx_rect damage = manager.damage;
        TEST_CHECK(damage.x == 0 && damage.y == 0);
        TEST_CHECK(damage.w == 10 && damage.h == 10);

        uint64_t pixels_before = manager.presented_pixels;
        wm_present(&manager, &screen);
        TEST_CHECK(manager.presented_pixels == pixels_before + 100);
        TEST_CHECK(screen.pixels[5 * 200 + 5] == 0x000010u);
        TEST_CHECK(screen.pixels[10 * 200 + 10] == 0xFFFFFFu);
        TEST_CHECK(screen.pixels[119 * 200 + 199] == 0xFFFFFFu);

        /* A second present with no damage draws nothing at all. */
        wm_present(&manager, &screen);
        TEST_CHECK(manager.presented_pixels == pixels_before + 100);
    }

    wm_shutdown(&manager);

    if (heap_used_bytes() != heap_before) {
        kprintf("SELFTEST    : graphics self-test leaked heap\n");
        ok = false;
    }
    if (!ok) return false;

    kprintf("SELFTEST    : gfx, blending, clipping, text and windows ok\n");
    return true;
}
