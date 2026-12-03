/* EchOS — window manager: windows, z-order, focus and composition (Milestone 19) */
#ifndef ECHOS_WM_H
#define ECHOS_WM_H

#include <echos/types.h>
#include <echos/gfx.h>

#define WM_MAX_WINDOWS  8
#define WM_TITLE_HEIGHT 26
#define WM_BORDER       1
#define WM_SHADOW       4
#define WM_TITLE_MAX    40
#define WM_BUTTON_SIZE  14

struct wm;

/*
 * A window owns its client surface (`client`), which the application draws
 * into with the gfx primitives. The window manager owns the decorations:
 * a 1-pixel border, a title bar with a title and two buttons, and a drop
 * shadow drawn with alpha blending. `frame` includes the decorations;
 * `client` is drawn at (frame.x + WM_BORDER, frame.y + WM_BORDER +
 * WM_TITLE_HEIGHT).
 *
 * The window manager never draws into the client surface and the
 * application never draws into the frame, so a client cannot paint over
 * another window's title bar.
 */
struct wm_window {
    struct wm *wm;
    uint32_t id;
    char title[WM_TITLE_MAX];
    struct gfx_surface client;
    struct gfx_rect frame;
    struct gfx_rect restore; /* the frame to restore after maximise */
    bool visible;
    bool mapped;   /* false while minimised */
    bool maximized;
    bool focused;
};

struct wm {
    struct gfx_surface back; /* the composition buffer */
    struct wm_window windows[WM_MAX_WINDOWS];
    int32_t order[WM_MAX_WINDOWS]; /* slot indexes, bottom to top */
    uint32_t order_count;
    uint32_t next_id;
    int32_t width;
    int32_t height;
    int32_t work_top; /* window tops never go above this band */
    struct gfx_rect damage;
    bool has_damage;
    uint64_t frames;
    uint64_t presented_pixels;
};

bool wm_init(struct wm *wm, int32_t width, int32_t height, int32_t work_top);
void wm_shutdown(struct wm *wm);

struct wm_window *wm_open(struct wm *wm, const char *title, int32_t x, int32_t y,
                          int32_t client_width, int32_t client_height);
void wm_close(struct wm *wm, struct wm_window *window);

/* Accumulate a rectangle that must be recomposed and presented. */
void wm_damage(struct wm *wm, struct gfx_rect r);

void wm_raise(struct wm *wm, struct wm_window *window);
void wm_focus(struct wm *wm, struct wm_window *window);
void wm_focus_next(struct wm *wm);
struct wm_window *wm_focused(struct wm *wm);

void wm_move(struct wm *wm, struct wm_window *window, int32_t x, int32_t y);
void wm_resize(struct wm *wm, struct wm_window *window, int32_t client_width,
               int32_t client_height);
void wm_minimize(struct wm *wm, struct wm_window *window);
void wm_unminimize(struct wm *wm, struct wm_window *window);
void wm_maximize(struct wm *wm, struct wm_window *window);
void wm_unmaximize(struct wm *wm, struct wm_window *window);

/* Topmost mapped window under a point, and its parts. */
struct wm_window *wm_at(struct wm *wm, int32_t x, int32_t y);
bool wm_title_at(struct wm *wm, int32_t x, int32_t y, struct wm_window **window);
bool wm_close_button_at(struct wm *wm, int32_t x, int32_t y, struct wm_window **window);
bool wm_maximize_button_at(struct wm *wm, int32_t x, int32_t y, struct wm_window **window);

/* Client area of a window, in screen coordinates. */
struct gfx_rect wm_client_rect(const struct wm_window *window);

/* Draw every window that intersects the damage; then blit the damage. */
void wm_compose(struct wm *wm);
void wm_present(struct wm *wm, struct gfx_surface *screen);

uint32_t wm_window_count(const struct wm *wm);
struct gfx_surface *wm_back(struct wm *wm);

#endif /* ECHOS_WM_H */
