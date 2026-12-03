/*
 * EchOS — window manager (Milestone 19).
 *
 * The window manager is a software compositor. Every window has its own
 * client surface; `wm_compose` draws the wallpaper-free frame (border, title
 * bar, buttons, shadow) into the composition buffer in z-order and blits the
 * client surface into the client rectangle. `wm_present` copies only the
 * damaged rectangle to the screen, so moving a small window does not push a
 * whole 1280x800 frame to the framebuffer.
 *
 * Nothing here is a placeholder: the client surface is real pixel memory
 * owned by the heap, and the caller (the desktop) draws into it with the
 * primitives from surface.c.
 */

#include <echos/wm.h>
#include <echos/gfx.h>
#include <echos/heap.h>
#include <echos/kprintf.h>

#define WM_COLOR_BORDER        0x070B10u
#define WM_COLOR_TITLE         0x1E2B3Bu
#define WM_COLOR_TITLE_FOCUS   0x2A4C7Au
#define WM_COLOR_TITLE_TEXT    0xE6EDF3u
#define WM_COLOR_TITLE_DIM     0x9AA8B8u
#define WM_COLOR_BUTTON        0x33445Au
#define WM_COLOR_BUTTON_CLOSE  0xC34A4Au
#define WM_COLOR_CLIENT_EMPTY  0x101720u

static void wm_string_copy(char *dst, const char *src, size_t max) {
    size_t i = 0;
    if (max == 0) return;
    while (src[i] != '\0' && i + 1 < max) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static bool wm_slot_in_order(const struct wm *wm, int32_t slot, uint32_t *index) {
    for (uint32_t i = 0; i < wm->order_count; i++) {
        if (wm->order[i] == slot) {
            if (index != NULL) *index = i;
            return true;
        }
    }
    return false;
}

static void wm_order_remove(struct wm *wm, int32_t slot) {
    for (uint32_t i = 0; i < wm->order_count; i++) {
        if (wm->order[i] == slot) {
            for (uint32_t j = i + 1; j < wm->order_count; j++) {
                wm->order[j - 1] = wm->order[j];
            }
            wm->order_count--;
            return;
        }
    }
}

static void wm_order_push(struct wm *wm, int32_t slot) {
    if (wm->order_count >= WM_MAX_WINDOWS) return;
    wm->order[wm->order_count++] = slot;
}

static struct wm_window *wm_from_slot(struct wm *wm, int32_t slot) {
    if (slot < 0 || slot >= WM_MAX_WINDOWS) return NULL;
    return &wm->windows[slot];
}

static void wm_recompute_frame(struct wm_window *window) {
    window->frame.w = window->client.width + 2 * WM_BORDER;
    window->frame.h = window->client.height + 2 * WM_BORDER + WM_TITLE_HEIGHT;
}

static void wm_damage_window(struct wm *wm, struct wm_window *window) {
    struct gfx_rect outer = window->frame;
    outer.x -= WM_SHADOW;
    outer.y -= WM_SHADOW;
    outer.w += WM_SHADOW;
    outer.h += WM_SHADOW;
    wm_damage(wm, outer);
}

struct gfx_rect wm_client_rect(const struct wm_window *window) {
    struct gfx_rect r = {0, 0, 0, 0};
    if (window == NULL) return r;
    r.x = window->frame.x + WM_BORDER;
    r.y = window->frame.y + WM_BORDER + WM_TITLE_HEIGHT;
    r.w = window->client.width;
    r.h = window->client.height;
    return r;
}

/* ---- lifetime ---------------------------------------------------------- */

bool wm_init(struct wm *wm, int32_t width, int32_t height, int32_t work_top) {
    if (wm == NULL) return false;
    if (!gfx_surface_create(&wm->back, width, height)) return false;

    wm->width = width;
    wm->height = height;
    wm->work_top = work_top;
    wm->order_count = 0;
    wm->next_id = 1;
    wm->frames = 0;
    wm->presented_pixels = 0;
    wm->has_damage = true;
    wm->damage.x = 0;
    wm->damage.y = 0;
    wm->damage.w = width;
    wm->damage.h = height;

    for (int i = 0; i < WM_MAX_WINDOWS; i++) {
        wm->windows[i].wm = wm;
        wm->windows[i].visible = false;
        wm->windows[i].mapped = false;
        wm->windows[i].maximized = false;
        wm->windows[i].focused = false;
        wm->windows[i].client.pixels = NULL;
        wm->windows[i].client.owned = false;
    }
    return true;
}

void wm_shutdown(struct wm *wm) {
    if (wm == NULL) return;
    for (int i = 0; i < WM_MAX_WINDOWS; i++) {
        if (wm->windows[i].visible) {
            gfx_surface_destroy(&wm->windows[i].client);
            wm->windows[i].visible = false;
        }
    }
    gfx_surface_destroy(&wm->back);
    wm->order_count = 0;
}

struct wm_window *wm_open(struct wm *wm, const char *title, int32_t x, int32_t y,
                          int32_t client_width, int32_t client_height) {
    if (wm == NULL || title == NULL) return NULL;

    int32_t slot = -1;
    for (int i = 0; i < WM_MAX_WINDOWS; i++) {
        if (!wm->windows[i].visible) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        kprintf("WM           : refused a window, %u already open\n",
                WM_MAX_WINDOWS);
        return NULL;
    }

    struct wm_window *window = &wm->windows[slot];
    if (!gfx_surface_create(&window->client, client_width, client_height)) {
        kprintf("WM           : could not allocate a %dx%d client surface\n",
                client_width, client_height);
        return NULL;
    }

    window->wm = wm;
    window->id = wm->next_id++;
    wm_string_copy(window->title, title, sizeof(window->title));
    window->frame.x = x;
    window->frame.y = y;
    wm_recompute_frame(window);
    window->restore = window->frame;
    window->visible = true;
    window->mapped = true;
    window->maximized = false;
    window->focused = false;

    gfx_surface_fill(&window->client, WM_COLOR_CLIENT_EMPTY);
    wm_order_push(wm, slot);
    wm_focus(wm, window);
    return window;
}

void wm_close(struct wm *wm, struct wm_window *window) {
    if (wm == NULL || window == NULL || !window->visible) return;

    int32_t slot = (int32_t)(window - wm->windows);
    bool was_focused = window->focused;

    wm_damage_window(wm, window);
    gfx_surface_destroy(&window->client);
    window->visible = false;
    window->mapped = false;
    window->maximized = false;
    window->focused = false;
    wm_order_remove(wm, slot);

    if (was_focused && wm->order_count > 0) {
        struct wm_window *next = NULL;
        for (int i = (int)wm->order_count - 1; i >= 0; i--) {
            struct wm_window *candidate = wm_from_slot(wm, wm->order[i]);
            if (candidate != NULL && candidate->mapped) {
                next = candidate;
                break;
            }
        }
        if (next != NULL) wm_focus(wm, next);
    }
}

/* ---- damage ------------------------------------------------------------ */

void wm_damage(struct wm *wm, struct gfx_rect r) {
    if (wm == NULL) return;
    struct gfx_rect bounds = {0, 0, wm->width, wm->height};
    struct gfx_rect clipped = gfx_intersect(r, bounds);
    if (gfx_rect_empty(clipped)) return;

    if (!wm->has_damage) {
        wm->damage = clipped;
        wm->has_damage = true;
        return;
    }

    int32_t x1 = wm->damage.x + wm->damage.w;
    int32_t y1 = wm->damage.y + wm->damage.h;
    int32_t cx1 = clipped.x + clipped.w;
    int32_t cy1 = clipped.y + clipped.h;

    int32_t x = wm->damage.x < clipped.x ? wm->damage.x : clipped.x;
    int32_t y = wm->damage.y < clipped.y ? wm->damage.y : clipped.y;
    if (x1 < cx1) x1 = cx1;
    if (y1 < cy1) y1 = cy1;
    wm->damage.x = x;
    wm->damage.y = y;
    wm->damage.w = x1 - x;
    wm->damage.h = y1 - y;
}

/* ---- z-order and focus -------------------------------------------------- */

void wm_raise(struct wm *wm, struct wm_window *window) {
    if (wm == NULL || window == NULL || !window->visible) return;
    int32_t slot = (int32_t)(window - wm->windows);
    uint32_t index = 0;

    if (!wm_slot_in_order(wm, slot, &index)) return;
    if (index + 1 == wm->order_count) return; /* already on top */

    wm_order_remove(wm, slot);
    wm_order_push(wm, slot);
    wm_damage_window(wm, window);
}

void wm_focus(struct wm *wm, struct wm_window *window) {
    if (wm == NULL || window == NULL || !window->visible) return;

    bool changed = false;
    for (int i = 0; i < WM_MAX_WINDOWS; i++) {
        struct wm_window *other = &wm->windows[i];
        if (other != window && other->visible && other->focused) {
            other->focused = false;
            wm_damage_window(wm, other);
            changed = true;
        }
    }
    if (!window->focused) {
        window->focused = true;
        changed = true;
    }
    if (changed) {
        wm_raise(wm, window);
        wm_damage_window(wm, window);
    }
}

void wm_focus_next(struct wm *wm) {
    if (wm == NULL || wm->order_count < 2) return;

    struct wm_window *current = wm_focused(wm);
    int32_t slot = current != NULL ? (int32_t)(current - wm->windows) : -1;
    uint32_t index = 0;
    if (slot >= 0 && wm_slot_in_order(wm, slot, &index)) {
        for (uint32_t step = 1; step < wm->order_count; step++) {
            uint32_t next = (index + step) % wm->order_count;
            struct wm_window *candidate = wm_from_slot(wm, wm->order[next]);
            if (candidate != NULL && candidate->mapped) {
                wm_focus(wm, candidate);
                return;
            }
        }
        return;
    }

    for (uint32_t i = 0; i < wm->order_count; i++) {
        struct wm_window *candidate = wm_from_slot(wm, wm->order[i]);
        if (candidate != NULL && candidate->mapped) {
            wm_focus(wm, candidate);
            return;
        }
    }
}

struct wm_window *wm_focused(struct wm *wm) {
    if (wm == NULL) return NULL;
    for (int i = 0; i < WM_MAX_WINDOWS; i++) {
        if (wm->windows[i].visible && wm->windows[i].focused) {
            return &wm->windows[i];
        }
    }
    return NULL;
}

/* ---- geometry ---------------------------------------------------------- */

void wm_move(struct wm *wm, struct wm_window *window, int32_t x, int32_t y) {
    if (wm == NULL || window == NULL || !window->visible) return;

    int32_t max_x = wm->width - window->frame.w;
    int32_t max_y = wm->height - window->frame.h;
    if (max_x < 0) max_x = 0;
    if (max_y < wm->work_top) max_y = wm->work_top;
    if (x > max_x) x = max_x;
    if (y > max_y) y = max_y;
    if (x < 0) x = 0;
    if (y < wm->work_top) y = wm->work_top;

    if (window->frame.x == x && window->frame.y == y) return;

    wm_damage_window(wm, window);
    window->frame.x = x;
    window->frame.y = y;
    if (!window->maximized) window->restore = window->frame;
    wm_damage_window(wm, window);
}

void wm_resize(struct wm *wm, struct wm_window *window, int32_t client_width,
               int32_t client_height) {
    if (wm == NULL || window == NULL || !window->visible) return;

    struct gfx_surface replacement;
    if (!gfx_surface_create(&replacement, client_width, client_height)) return;

    wm_damage_window(wm, window);
    gfx_surface_destroy(&window->client);
    window->client = replacement;
    gfx_surface_fill(&window->client, WM_COLOR_CLIENT_EMPTY);
    wm_recompute_frame(window);
    wm_damage_window(wm, window);
}

void wm_minimize(struct wm *wm, struct wm_window *window) {
    if (wm == NULL || window == NULL || !window->visible || !window->mapped) return;

    bool was_focused = window->focused;
    window->mapped = false;
    window->focused = false;
    wm_damage_window(wm, window);

    if (was_focused && wm->order_count > 1) {
        for (int i = (int)wm->order_count - 1; i >= 0; i--) {
            struct wm_window *candidate = wm_from_slot(wm, wm->order[i]);
            if (candidate != NULL && candidate != window && candidate->mapped) {
                wm_focus(wm, candidate);
                break;
            }
        }
    }
}

void wm_unminimize(struct wm *wm, struct wm_window *window) {
    if (wm == NULL || window == NULL || !window->visible || window->mapped) return;
    window->mapped = true;
    wm_focus(wm, window);
    wm_damage_window(wm, window);
}

void wm_maximize(struct wm *wm, struct wm_window *window) {
    if (wm == NULL || window == NULL || !window->visible) return;
    if (window->maximized) return;

    window->restore = window->frame;
    window->maximized = true;

    int32_t client_w = wm->width - 2 * WM_BORDER;
    int32_t client_h = wm->height - wm->work_top - 2 * WM_BORDER - WM_TITLE_HEIGHT;
    wm_resize(wm, window, client_w, client_h);
    window->frame.x = 0;
    window->frame.y = wm->work_top;
    wm_focus(wm, window);
    wm_damage(wm, (struct gfx_rect){0, wm->work_top, wm->width, wm->height - wm->work_top});
}

void wm_unmaximize(struct wm *wm, struct wm_window *window) {
    if (wm == NULL || window == NULL || !window->visible || !window->maximized) return;

    window->maximized = false;
    int32_t client_w = window->restore.w - 2 * WM_BORDER;
    int32_t client_h = window->restore.h - 2 * WM_BORDER - WM_TITLE_HEIGHT;
    wm_resize(wm, window, client_w, client_h);
    wm_move(wm, window, window->restore.x, window->restore.y);
    wm_focus(wm, window);
}

/* ---- hit testing ------------------------------------------------------- */

struct wm_window *wm_at(struct wm *wm, int32_t x, int32_t y) {
    if (wm == NULL) return NULL;
    for (int i = (int)wm->order_count - 1; i >= 0; i--) {
        struct wm_window *window = wm_from_slot(wm, wm->order[i]);
        if (window == NULL || !window->visible || !window->mapped) continue;
        if (gfx_rect_contains(window->frame, x, y)) return window;
    }
    return NULL;
}

bool wm_title_at(struct wm *wm, int32_t x, int32_t y, struct wm_window **window) {
    struct wm_window *hit = wm_at(wm, x, y);
    if (hit == NULL) return false;
    if (y < hit->frame.y + WM_BORDER) return false;
    if (y >= hit->frame.y + WM_BORDER + WM_TITLE_HEIGHT) return false;
    if (window != NULL) *window = hit;
    return true;
}

static bool wm_button_box(const struct wm_window *window, int32_t index,
                          struct gfx_rect *box) {
    int32_t right = window->frame.x + window->frame.w - WM_BORDER - WM_BUTTON_SIZE;
    int32_t top = window->frame.y + WM_BORDER + (WM_TITLE_HEIGHT - WM_BUTTON_SIZE) / 2;
    box->x = right - index * (WM_BUTTON_SIZE + 4);
    box->y = top;
    box->w = WM_BUTTON_SIZE;
    box->h = WM_BUTTON_SIZE;
    return true;
}

bool wm_close_button_at(struct wm *wm, int32_t x, int32_t y, struct wm_window **window) {
    struct wm_window *hit = wm_at(wm, x, y);
    struct gfx_rect box;
    if (hit == NULL) return false;
    wm_button_box(hit, 0, &box);
    if (!gfx_rect_contains(box, x, y)) return false;
    if (window != NULL) *window = hit;
    return true;
}

bool wm_maximize_button_at(struct wm *wm, int32_t x, int32_t y,
                           struct wm_window **window) {
    struct wm_window *hit = wm_at(wm, x, y);
    struct gfx_rect box;
    if (hit == NULL) return false;
    wm_button_box(hit, 1, &box);
    if (!gfx_rect_contains(box, x, y)) return false;
    if (window != NULL) *window = hit;
    return true;
}

/* ---- composition ------------------------------------------------------- */

static void wm_draw_window(struct wm *wm, struct wm_window *window) {
    struct gfx_rect frame = window->frame;

    /* Drop shadow: alpha, so whatever is underneath still shows through. */
    struct gfx_rect shadow = {frame.x + WM_SHADOW, frame.y + WM_SHADOW,
                              frame.w, frame.h};
    gfx_fill_rect_alpha(&wm->back, shadow, 0x000000u, 96);

    /* Border and title bar. */
    gfx_fill_rect(&wm->back, frame, WM_COLOR_BORDER);
    struct gfx_rect title = {frame.x + WM_BORDER, frame.y + WM_BORDER,
                             frame.w - 2 * WM_BORDER, WM_TITLE_HEIGHT};
    gfx_fill_rect(&wm->back, title,
                  window->focused ? WM_COLOR_TITLE_FOCUS : WM_COLOR_TITLE);

    /* Title text, dimmed while unfocused. */
    int32_t text_height = 8;
    gfx_text(&wm->back, frame.x + WM_BORDER + 6,
             title.y + (WM_TITLE_HEIGHT - text_height) / 2, window->title, 1,
             window->focused ? WM_COLOR_TITLE_TEXT : WM_COLOR_TITLE_DIM);

    /* Close then maximise, from the right edge inwards. */
    struct gfx_rect box;
    wm_button_box(window, 0, &box);
    gfx_round_rect(&wm->back, box, 3, WM_COLOR_BUTTON_CLOSE);
    wm_button_box(window, 1, &box);
    gfx_round_rect(&wm->back, box, 3, WM_COLOR_BUTTON);

    /* Client content, exactly where wm_client_rect() reports it. */
    gfx_blit(&wm->back, frame.x + WM_BORDER, frame.y + WM_BORDER + WM_TITLE_HEIGHT,
             &window->client);
}

void wm_compose(struct wm *wm) {
    if (wm == NULL || wm->back.pixels == NULL) return;
    if (!wm->has_damage) return;

    struct gfx_rect dmg = wm->damage;
    dmg = gfx_intersect(dmg, (struct gfx_rect){0, 0, wm->width, wm->height});
    if (gfx_rect_empty(dmg)) {
        wm->has_damage = false;
        return;
    }

    for (uint32_t i = 0; i < wm->order_count; i++) {
        struct wm_window *window = wm_from_slot(wm, wm->order[i]);
        if (window == NULL || !window->visible || !window->mapped) continue;

        struct gfx_rect outer = {window->frame.x - WM_SHADOW,
                                 window->frame.y - WM_SHADOW,
                                 window->frame.w + WM_SHADOW,
                                 window->frame.h + WM_SHADOW};
        if (!gfx_rect_overlap(outer, dmg)) continue;
        wm_draw_window(wm, window);
    }
    wm->frames++;
}

void wm_present(struct wm *wm, struct gfx_surface *screen) {
    if (wm == NULL || screen == NULL || !wm->has_damage) return;

    struct gfx_rect d = gfx_intersect(wm->damage, (struct gfx_rect){0, 0, wm->width, wm->height});
    if (gfx_rect_empty(d)) {
        wm->has_damage = false;
        return;
    }

    gfx_set_clip(screen, d);
    gfx_blit_region(screen, d.x, d.y, &wm->back, d.x, d.y, d.w, d.h);
    gfx_clear_clip(screen);

    wm->presented_pixels += (uint64_t)(uint32_t)d.w * (uint64_t)(uint32_t)d.h;
    wm->has_damage = false;
}

uint32_t wm_window_count(const struct wm *wm) {
    if (wm == NULL) return 0;
    uint32_t count = 0;
    for (int i = 0; i < WM_MAX_WINDOWS; i++) {
        if (wm->windows[i].visible) count++;
    }
    return count;
}

struct gfx_surface *wm_back(struct wm *wm) {
    return wm == NULL ? NULL : &wm->back;
}
