/*
 * EchOS — the native GUI toolkit (Design edition).
 *
 * An application is an ordinary ring 3 program. It connects to the graphics
 * server, asks for a window, receives a shared pixel buffer, draws into it
 * with the surface primitives from <echos/gfx.h>, presents it, and receives
 * input events for it. Nothing in this header calls into the kernel beyond
 * the syscalls wrapped in <echos/unistd.h>, and no application needs a
 * kernel change to open a window.
 *
 * Every widget below takes its colours from a `struct gx_theme`, and every
 * theme is built from the tokens in <echos/design.h>: applications do not
 * invent colours, so the whole session looks like one operating system.
 *
 * The widgets are deliberately small and stateless: an application draws a
 * button, and on the next event checks the same rectangle for a click. That
 * keeps the toolkit free of hidden state while still giving every EchOS
 * program the same visual language.
 */
#ifndef ECHOS_USER_GUI_H
#define ECHOS_USER_GUI_H

#include <echos/types.h>
#include <echos/gfx.h>
#include <echos/abi.h>
#include <echos/design.h>
#include <echos/wallpaper.h>

#define GX_MAX_WINDOWS 10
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
    uint8_t corner_radius; /* Undecorated shell panels only. */
    uint32_t id;
    uint32_t shm_id;
    uint64_t shm_bytes;
    struct gfx_surface surface;
    int32_t width;
    int32_t height;
    /* Where the server put the window on the screen (the client area's
     * top left corner), reported in CREATED and after every move, so a
     * floating panel can sample the wallpaper that sits behind it. */
    int32_t x;
    int32_t y;
    char title[GX_TITLE_MAX];
};

/*
 * The shared theme. The first group is the original toolkit palette, kept
 * because every application already speaks it; the second group is the
 * design system's own surfaces, so a new screen does not have to derive a
 * floating card from a window colour.
 */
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
    /* Design-system surfaces. */
    uint32_t surface;
    uint32_t window;
    uint32_t floating;
    uint32_t accent_bright;
    uint32_t cyan;
    uint32_t violet;
    uint32_t warn;
    uint32_t shadow;
    uint32_t scrim;
    /* Glass and the supporting mint hue. */
    uint32_t glass;
    uint32_t glass_edge;
    uint32_t mint;
};

extern const struct gx_theme gx_dark;
extern const struct gx_theme gx_light;

/* ---- preferences --------------------------------------------------------- */

/*
 * What the Settings application persists in /SETTINGS.CFG. The format is
 * deliberately line based and forgiving: a line this build does not know is
 * ignored, not an error, so an older file still loads.
 */
struct gx_prefs {
    bool light;      /* light surfaces instead of the dark identity */
    uint32_t accent; /* one of the accent tokens                    */
};

struct gx_theme gx_theme_for(const struct gx_prefs *prefs);
void gx_prefs_defaults(struct gx_prefs *prefs);
int gx_prefs_load(struct gx_prefs *prefs);           /* 0, or -1 with errno */
int gx_prefs_save(const struct gx_prefs *prefs);      /* 0, or -1 with errno */

/* ---- connection and windows -------------------------------------------- */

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

/*
 * Open a chrome window: a bar of the desktop itself (the menu bar, the
 * dock). The server keeps chrome above application windows, never focuses
 * it for the keyboard and never lets an application cover it.
 */
struct gx_window *gx_open_chrome(const char *title, int32_t width,
                                 int32_t height);

void gx_close(struct gx_window *window);

/* Tell the server the buffer changed (a full present; the server composes it
 * exactly once per message). */
void gx_present(struct gx_window *window);
void gx_present_rect(struct gx_window *window, struct gfx_rect area);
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

/*
 * The desktop shell's view of the focused application: the server reports
 * every focus change as the owning process and the window title, so the menu
 * bar can name the active application and send it a window action. Returns
 * 1 and fills both when something changed, 0 when nothing is waiting.
 */
int gx_active_poll(uint32_t *pid, char *title, uint32_t capacity);

/* Ask the server to minimise, zoom or close the focused application's
 * window. Only the desktop shell may send it, and the server validates
 * that (`action` is one of ECHOS_GFX_WA_*). */
#define ECHOS_GFX_WA_MINIMISE 1u
#define ECHOS_GFX_WA_ZOOM     2u
#define ECHOS_GFX_WA_CLOSE    3u
void gx_window_action(uint32_t pid, uint32_t action);

/* An event the server reported for the desktop background (a click that hit
 * no window at all). Only the desktop shell receives these. */
int gx_background_poll(struct gx_event *event);

/* Wait up to `timeout_ms` for an event: 1, 0 on timeout, -1 on error. Uses
 * sleep, never a busy loop. */
int gx_wait(struct gx_window *window, struct gx_event *event,
            uint64_t timeout_ms);

/* ---- the design system -------------------------------------------------- */

/* A rounded fill, a rounded blended fill and a soft shadow, in screen or
 * surface coordinates as the caller chooses. */
void gx_round(struct gfx_surface *surface, struct gfx_rect r, int32_t radius,
              uint32_t rgb);
void gx_round_alpha(struct gfx_surface *surface, struct gfx_rect r,
                    int32_t radius, uint32_t rgb, uint8_t alpha);
void gx_shadow(struct gfx_surface *surface, struct gfx_rect r, int32_t radius,
               int32_t spread, uint8_t alpha);
void gx_round_outline(struct gfx_surface *surface, struct gfx_rect r,
                      int32_t radius, uint32_t rgb);

/* Icons from the one geometric set; `kind` is a `enum gx_icon_kind`. */
enum gx_icon_kind {
    GX_ICON_APPS = 0,
    GX_ICON_FOLDER,
    GX_ICON_FILE,
    GX_ICON_GEAR,
    GX_ICON_ACTIVITY,
    GX_ICON_TERMINAL,
    GX_ICON_SEARCH,
    GX_ICON_HOME,
    GX_ICON_DISK,
    GX_ICON_NETWORK,
    GX_ICON_POWER,
    GX_ICON_CHEVRON,
    GX_ICON_CLOCK,
    GX_ICON_LEAF,
    GX_ICON_WIFI,
    GX_ICON_SLIDERS,
    GX_ICON_PLUS,
    GX_ICON_TRASH,
    GX_ICON_BACK,
    GX_ICON_GRID,
    GX_ICON_LIST,
    GX_ICON_INFO,
    GX_ICON_CALC,
    GX_ICON_EDITOR,
    GX_ICON_BRIGHTNESS,
    GX_ICON_VOLUME,
};
void gx_icon(struct gfx_surface *surface, int32_t x, int32_t y, int32_t size,
             enum gx_icon_kind kind, uint32_t rgb);

/* Proportional desktop labels. Scale 1 is body, 2 is heading. */
int32_t gx_text_width(const char *text, uint8_t scale);
int32_t gx_bold_width(const char *text);
void gx_text(struct gfx_surface *s, int32_t x, int32_t y, const char *text,
             uint8_t scale, uint32_t ink);
void gx_bold(struct gfx_surface *s, int32_t x, int32_t y, const char *text,
             uint32_t ink);
/* Fixed eight-pixel cells for terminal commands and editable text. */
void gx_mono(struct gfx_surface *s, int32_t x, int32_t y, const char *text,
             uint32_t ink);
/* Fit a label to a pixel width, reserving an ellipsis when truncated. */
void gx_text_fit(struct gfx_surface *surface, int32_t x, int32_t y,
                 int32_t width, const char *text, uint8_t scale,
                 uint32_t rgb);

/*
 * A pane of glass: a soft shadow, a translucent rounded tint that lets the
 * wallpaper through, a one pixel highlight along the top edge and a hairline
 * border. This is the one surface a floating panel is built from, so the
 * dock, the menu, the launcher and the Control Centre cannot disagree about
 * what glass looks like.
 */
void gx_glass(struct gfx_surface *surface, struct gfx_rect r, int32_t radius,
              uint8_t alpha, const struct gx_theme *theme);

/*
 * The EchOS application icon: a rounded tile with a two-tone body and the
 * app's geometric glyph, drawn inside `size` x `size` pixels. Every icon in
 * the session is this one component, so the dock and the launcher share the
 * exact pixels.
 */
void gx_app_icon(struct gfx_surface *surface, int32_t x, int32_t y,
                 int32_t size, enum gx_icon_kind kind);

/* One row of a menu: a label, an optional shortcut, an enabled state and
 * the hot highlight. A row that cannot act is drawn dim, never silently
 * ignored. */
void gx_menu_row(struct gfx_surface *surface, struct gfx_rect r,
                 const char *label, const char *shortcut, bool enabled,
                 bool hot, const struct gx_theme *theme);

/* A segment of a segmented control (Light / Dark, List / Grid). */
void gx_segment(struct gfx_surface *surface, struct gfx_rect r,
                const char *label, bool active, bool hot,
                const struct gx_theme *theme);

/* A card: soft shadow, rounded surface, a hairline border, and a header
 * strip with a title and an optional subtitle. */
void gx_card(struct gfx_surface *surface, struct gfx_rect r,
             const struct gx_theme *theme);
void gx_card_header(struct gfx_surface *surface, struct gfx_rect r,
                    const char *title, const char *subtitle,
                    const struct gx_theme *theme);

/* A status dot: a small filled disc plus a halo, for running indicators. */
void gx_status_dot(struct gfx_surface *surface, int32_t cx, int32_t cy,
                   int32_t radius, uint32_t rgb);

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
void gx_icon_button(struct gfx_surface *surface, struct gfx_rect r,
                    enum gx_icon_kind kind, bool hot, bool active,
                    const struct gx_theme *theme);
bool gx_hit(struct gfx_rect r, int32_t x, int32_t y);
void gx_row(struct gfx_surface *surface, struct gfx_rect r, const char *label,
            bool selected, bool hot, const struct gx_theme *theme);
void gx_list_row(struct gfx_surface *surface, struct gfx_rect r,
                 enum gx_icon_kind icon, const char *label, const char *tail,
                 bool selected, bool hot, const struct gx_theme *theme);
void gx_sidebar_item(struct gfx_surface *surface, struct gfx_rect r,
                     enum gx_icon_kind icon, const char *label,
                     bool selected, bool hot, const struct gx_theme *theme);
void gx_checkbox(struct gfx_surface *surface, int32_t x, int32_t y,
                 bool checked, const char *label,
                 const struct gx_theme *theme);
void gx_toggle(struct gfx_surface *surface, struct gfx_rect r, bool on,
               const char *label, const struct gx_theme *theme);
void gx_progress(struct gfx_surface *surface, struct gfx_rect r,
                 uint32_t permille, const struct gx_theme *theme);
void gx_scrollbar(struct gfx_surface *surface, struct gfx_rect r,
                  uint32_t position, uint32_t visible, uint32_t total,
                  const struct gx_theme *theme);
void gx_tab(struct gfx_surface *surface, struct gfx_rect r, const char *label,
            bool active, const struct gx_theme *theme);
void gx_tab_icon(struct gfx_surface *surface, struct gfx_rect r,
                 enum gx_icon_kind icon, const char *label, bool active,
                 const struct gx_theme *theme);
void gx_separator(struct gfx_surface *surface, int32_t x, int32_t y,
                  int32_t width, const struct gx_theme *theme);
void gx_search_field(struct gfx_surface *surface, struct gfx_rect r,
                     const char *text, const char *hint, bool active,
                     const struct gx_theme *theme);
void gx_breadcrumb(struct gfx_surface *surface, struct gfx_rect r,
                   const char *path, const struct gx_theme *theme);
void gx_tooltip(struct gfx_surface *surface, int32_t x, int32_t y,
                const char *text, const struct gx_theme *theme);

/* Dialogs: a dimmed scrim over the whole surface, a card with a title, a
 * body and two buttons. The caller draws the scrim, then the card, then
 * checks the returned button rectangles for a click. */
void gx_scrim(struct gfx_surface *surface, const struct gx_theme *theme);
void gx_dialog(struct gfx_surface *surface, struct gfx_rect r, const char *title,
               const char *line1, const char *line2,
               const struct gx_theme *theme);
void gx_dialog_button(struct gfx_surface *surface, struct gfx_rect r,
                      const char *label, bool primary, bool hot,
                      const struct gx_theme *theme);

/* Cards from the dashboard: a label, a value, an accent bar and an optional
 * proportion bar (permille, or 1001 for none). */
void gx_stat_card(struct gfx_surface *surface, struct gfx_rect r,
                  const char *label, const char *value, uint32_t accent,
                  uint32_t permille, const struct gx_theme *theme);

/* A live sparkline from real samples; `values` are scaled to `maximum`. */
void gx_sparkline(struct gfx_surface *surface, struct gfx_rect r,
                  const uint32_t *values, uint32_t count, uint32_t maximum,
                  uint32_t accent, const struct gx_theme *theme);

/* A notification card: an accent bar, an icon, a title and a body. */
void gx_notification(struct gfx_surface *surface, struct gfx_rect r,
                     enum gx_icon_kind icon, const char *title,
                     const char *body, const struct gx_theme *theme);

/* Fill a floating window's whole surface with the wallpaper underneath it,
 * so its rounded corners sit on the pixels the server actually painted. */
void gx_wallpaper_under(struct gx_window *window, int32_t screen_w,
                        int32_t screen_h);

#endif /* ECHOS_USER_GUI_H */
