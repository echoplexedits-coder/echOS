/*
 * EchOS — the native GUI toolkit (Milestone 20).
 *
 * An application is an ordinary ring 3 program. It connects to the graphics
 * server, asks for a window, receives a shared pixel buffer, draws into it
 * with the surface primitives from <echos/gfx.h>, presents it, and receives
 * input events for it. Nothing in this header calls into the kernel beyond
 * the syscalls wrapped in <echos/unistd.h>, and no application needs a
 * kernel change to open a window.
 *
 * The widgets below are deliberately small and stateless: an application
 * draws a button, and on the next event checks the same rectangle for a
 * click. That keeps the toolkit free of hidden state while still giving
 * every EchOS program the same visual language.
 */
#ifndef ECHOS_USER_GUI_H
#define ECHOS_USER_GUI_H

#include <echos/types.h>
#include <echos/gfx.h>
#include <echos/abi.h>

#define GX_MAX_WINDOWS 8
#define GX_TITLE_MAX   48
#define GX_INBOX       16

/* One input event, already routed to this window by the server. */
struct gx_event {
    uint32_t type;    /* ECHOS_GFX_EV_*                           */
    uint32_t key;     /* scancode for a key event                  */
    uint32_t mods;    /* PS/2 modifier bits, or buttons for a mouse*/
    uint32_t pressed; /* 1 for a press, 0 for a release             */
    int32_t x, y;     /* cursor position in the window's client area*/
    uint32_t character; /* printable ASCII, or 0                    */
};

struct gx_window {
    bool used;
    uint32_t id;
    uint32_t shm_id;
    uint64_t shm_bytes;
    struct gfx_surface surface;
    int32_t width;
    int32_t height;
    char title[GX_TITLE_MAX];
};

/* A tiny theme, so every application can share one look. */
struct gx_theme {
    uint32_t back;
    uint32_t panel;
    uint32_t header;
    uint32_t text;
    uint32_t dim;
    uint32_t accent;
    uint32_t button;
    uint32_t hot;
    uint32_t border;
    uint32_t good;
    uint32_t bad;
};

extern const struct gx_theme gx_dark;
extern const struct gx_theme gx_light;

/* Connect to the graphics server: 0, or -1 with errno (ENOENT with no
 * graphics session, ETIMEDOUT when the server does not answer). */
int gx_connect(void);

/* The server's pid, or 0. */
int gx_server_pid(void);

/* The screen size, known once gx_connect() has succeeded. */
int32_t gx_screen_width(void);
int32_t gx_screen_height(void);

/* Open a window of `width` x `height` client pixels, or NULL with errno. */
struct gx_window *gx_open(const char *title, int32_t width, int32_t height);

void gx_close(struct gx_window *window);

/* Tell the server the buffer changed (a full present; the server composes it
 * exactly once per message). */
void gx_present(struct gx_window *window);
void gx_set_title(struct gx_window *window, const char *title);
void gx_move(struct gx_window *window, int32_t x, int32_t y);
void gx_resize(struct gx_window *window, int32_t width, int32_t height);
void gx_raise(struct gx_window *window);

/* Show or hide a window (the launcher uses this instead of closing and
 * creating a window for every click). A hidden window keeps its surface and
 * its events are still queued. */
void gx_show(struct gx_window *window, bool visible);

/* One queued event for `window`: 1, 0 when none is waiting (-1 on error). */
int gx_poll(struct gx_window *window, struct gx_event *event);

/* Wait up to `timeout_ms` for an event: 1, 0 on timeout, -1 on error. Uses
 * sleep, never a busy loop. */
int gx_wait(struct gx_window *window, struct gx_event *event,
            uint64_t timeout_ms);

/* ---- widgets ------------------------------------------------------------ */

void gx_panel(struct gfx_surface *surface, struct gfx_rect r, uint32_t color);
void gx_label(struct gfx_surface *surface, int32_t x, int32_t y,
              const char *text, uint8_t scale, uint32_t color);
void gx_label_right(struct gfx_surface *surface, struct gfx_rect r,
                    const char *text, uint8_t scale, uint32_t color);
void gx_heading(struct gfx_surface *surface, int32_t x, int32_t y,
                const char *text, uint32_t color);
void gx_button(struct gfx_surface *surface, struct gfx_rect r,
               const char *label, bool hot, bool active,
               const struct gx_theme *theme);
bool gx_hit(struct gfx_rect r, int32_t x, int32_t y);
void gx_row(struct gfx_surface *surface, struct gfx_rect r, const char *label,
            bool selected, bool hot, const struct gx_theme *theme);
void gx_checkbox(struct gfx_surface *surface, int32_t x, int32_t y,
                 bool checked, const char *label,
                 const struct gx_theme *theme);
void gx_progress(struct gfx_surface *surface, struct gfx_rect r,
                 uint32_t permille, const struct gx_theme *theme);
void gx_scrollbar(struct gfx_surface *surface, struct gfx_rect r,
                  uint32_t position, uint32_t visible, uint32_t total,
                  const struct gx_theme *theme);
void gx_tab(struct gfx_surface *surface, struct gfx_rect r, const char *label,
            bool active, const struct gx_theme *theme);
void gx_separator(struct gfx_surface *surface, int32_t x, int32_t y,
                  int32_t width, const struct gx_theme *theme);

#endif /* ECHOS_USER_GUI_H */
