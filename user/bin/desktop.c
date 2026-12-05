/*
 * EchOS — the desktop shell (Aurora edition).
 *
 * This is a ring 3 program, and it draws only into its own windows: the menu
 * bar, the dock, the launcher, the dropdown menus, the Control Centre, the
 * tooltip and the notification card. It cannot paint on an application's
 * window and an application cannot paint on the dock, because each one draws
 * into the shared surface the graphics server gave it.
 *
 *   menubar    a persistent translucent bar: the EchOS mark, the active
 *              application's name, File/Edit/View/Window menus, the live
 *              network state, memory in use and the session clock
 *   menu       a real dropdown window, opened under the menu it belongs to;
 *              every enabled row performs an action, and a row whose
 *              subsystem does not exist says so instead of pretending
 *   dock       a floating glass bar with the EchOS launcher, one designed
 *              icon per application, hover enlargement, a tooltip and a
 *              running indicator
 *   launcher   a searchable panel above the dock, which grows and shrinks to
 *              the number of matching applications
 *   control    the Control Centre: real network, appearance, accent, display
 *              and system information plus an explicit "unavailable" state
 *              for the hardware this kernel does not drive
 *   toast      a notification card for a launch, an exit or a force quit
 *   session    the shell starts every application with fork/exec and collects
 *              it with waitpid(WNOHANG), so a tile's indicator disappears
 *              when the program it belongs to is gone
 *
 * The shell never fakes a control: the appearance switches and accent colours
 * change the session and are written to /SETTINGS.CFG, the network and memory
 * numbers come from the kernel, and sound and brightness are reported as
 * unavailable because this build has no audio driver and no backlight.
 */

#include <echos/gui.h>
#include <echos/unistd.h>
#include <echos/errno.h>
#include <echos/runtime.h>

#define MENUBAR_H     DS_MENUBAR_H
#define DOCK_H        DS_DOCK_HEIGHT
#define ITEM          DS_DOCK_ITEM
#define HOVER         DS_DOCK_HOVER
#define GAP           DS_DOCK_GAP
#define PAD           DS_DOCK_PAD
#define MARGIN        DS_DOCK_MARGIN
/* Room around the dock for its shadow: the surface is larger than the glass
 * so the shadow can fall away from the rounded corners instead of being cut
 * square by the window's edge. */
#define DOCK_PAD      16
#define LAUNCHER_W    DS_LAUNCHER_W
#define LAUNCHER_HEAD 84
#define ROW_H         DS_LAUNCHER_ROW
#define LAUNCHER_FOOT 38
#define SEARCH_H      DS_SEARCH_H
#define SEARCH_MAX    16
#define TOAST_MS      DS_TOAST_MS
#define TIP_H         DS_DOCK_TIP_H
#define MENU_W        DS_MENU_W
#define MENU_ITEM_H   DS_MENU_ITEM_H
#define CC_W          DS_CC_W
#define CC_H          DS_CC_H

enum dock_kind {
    DOCK_LOGO = 0,
    DOCK_SEPARATOR,
    DOCK_APP,
};

struct dock_slot {
    enum dock_kind kind;
    int32_t x;
    int32_t width;
    int32_t app;
};

struct desktop_app {
    const char *title;
    const char *path;
    enum gx_icon_kind icon;
    int32_t pid;
};

static struct desktop_app apps[] = {
    {"Files", "/BIN/FILES.ELF", GX_ICON_FOLDER, 0},
    {"Settings", "/BIN/SETTINGS.ELF", GX_ICON_GEAR, 0},
    {"System Monitor", "/BIN/MONITOR.ELF", GX_ICON_ACTIVITY, 0},
    {"Terminal", "/BIN/TERMINAL.ELF", GX_ICON_TERMINAL, 0},
    {"Calculator", "/BIN/CALCULATOR.ELF", GX_ICON_CALC, 0},
    {"Text Editor", "/BIN/EDITOR.ELF", GX_ICON_EDITOR, 0},
};

#define APP_COUNT ((int32_t)(sizeof(apps) / sizeof(apps[0])))

/* ---- menus --------------------------------------------------------------- */

enum menu_kind {
    MENU_NONE = 0,
    MENU_LOGO,
    MENU_FILE,
    MENU_EDIT,
    MENU_VIEW,
    MENU_WINDOW,
};

enum action {
    ACT_NONE = 0,
    ACT_ABOUT_SESSION,
    ACT_SETTINGS,
    ACT_CONTROL_CENTRE,
    ACT_NEW_FILES,
    ACT_CLOSE,
    ACT_MINIMISE,
    ACT_ZOOM,
    ACT_FORCE_QUIT,
    ACT_APPEARANCE,
    ACT_LAUNCHER,
    ACT_MONITOR,
    ACT_RAISE_ALL,
    ACT_UNAVAILABLE_CLIPBOARD,
    ACT_UNAVAILABLE_UNDO,
};

struct menu_item {
    const char *label;
    const char *shortcut;
    enum action action;
    bool enabled;
};

static const struct menu_item menu_logo[] = {
    {"About EchOS", "", ACT_ABOUT_SESSION, true},
    {"System Settings…", "", ACT_SETTINGS, true},
    {"Control Centre", "", ACT_CONTROL_CENTRE, true},
    {"Session Information", "", ACT_ABOUT_SESSION, true},
};

static const struct menu_item menu_file[] = {
    {"New Finder Window", "CMD N", ACT_NEW_FILES, true},
    {"Close Window", "CMD W", ACT_CLOSE, true},
    {"Force Quit Application", "", ACT_FORCE_QUIT, true},
};

static const struct menu_item menu_edit[] = {
    {"Undo", "CMD Z", ACT_UNAVAILABLE_UNDO, false},
    {"Cut", "CMD X", ACT_UNAVAILABLE_CLIPBOARD, false},
    {"Copy", "CMD C", ACT_UNAVAILABLE_CLIPBOARD, false},
    {"Paste", "CMD V", ACT_UNAVAILABLE_CLIPBOARD, false},
};

static const struct menu_item menu_view[] = {
    {"Toggle Appearance", "CMD T", ACT_APPEARANCE, true},
    {"Show Launcher", "", ACT_LAUNCHER, true},
    {"Show Control Centre", "", ACT_CONTROL_CENTRE, true},
    {"Show System Monitor", "", ACT_MONITOR, true},
};

static const struct menu_item menu_window_items[] = {
    {"Minimise", "CMD M", ACT_MINIMISE, true},
    {"Zoom", "", ACT_ZOOM, true},
    {"Bring All to Front", "", ACT_RAISE_ALL, true},
    {"System Settings", "", ACT_SETTINGS, true},
};

struct menu_def {
    enum menu_kind kind;
    const char *title;
    const struct menu_item *items;
    int32_t count;
    int32_t x;
    int32_t width;
};

static struct menu_def menus[] = {
    {MENU_LOGO, "", menu_logo, 4, 0, 0},
    {MENU_FILE, "File", menu_file, 3, 0, 0},
    {MENU_EDIT, "Edit", menu_edit, 4, 0, 0},
    {MENU_VIEW, "View", menu_view, 4, 0, 0},
    {MENU_WINDOW, "Window", menu_window_items, 4, 0, 0},
};

#define MENU_COUNT ((int32_t)(sizeof(menus) / sizeof(menus[0])))

/* ---- state --------------------------------------------------------------- */

static struct gx_window *menubar;
static struct gx_window *dock;
static struct gx_window *launcher;
static struct gx_window *tooltip;
static struct gx_window *control;
static struct gx_window *menu_window;
static struct gx_window *toast;

static const struct gx_theme *theme = &gx_dark;
static struct gx_prefs prefs;

static bool launcher_open;
static bool control_open;
static int32_t launcher_hot;
static int32_t launcher_reveal;
static int32_t control_reveal;
static int32_t control_settle;
static int32_t dock_hot;
static int32_t menu_hot;
static enum menu_kind menu_open;
static int32_t menu_x;
static int32_t menu_y;
static int32_t menu_height;

static uint32_t ticks_since_reap;
static uint32_t last_clock;
static int32_t dock_x;
static int32_t dock_y;
static int32_t dock_width;
static struct dock_slot slots[16];
static int32_t slot_count;
static struct gfx_rect menubar_menu_rect[MENU_COUNT];
static struct gfx_rect menubar_cc_rect;

static char search[SEARCH_MAX + 1];
static int32_t search_length;
static int32_t selected_row;

static char toast_title[48];
static char toast_body[72];
static enum gx_icon_kind toast_icon;
static uint64_t toast_deadline;

static uint32_t active_pid;
static char active_title[48];

static bool tip_visible;
static char tip_text[48];

/* ---- small helpers ------------------------------------------------------- */

static void zero(void *data, uint64_t length) {
    uint8_t *bytes = data;
    for (uint64_t index = 0; index < length; index++) {
        bytes[index] = 0;
    }
}

static int32_t text_length(const char *text) {
    int32_t length = 0;
    while (text[length] != '\0') {
        length++;
    }
    return length;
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

/* Semibold is a second pass one pixel to the right: the session has one
 * bitmap face, and this is the honest way to give the menu bar's app name a
 * little more weight without a second font. */
static void text_bold(struct gfx_surface *surface, int32_t x, int32_t y,
                      const char *text, uint32_t rgb) {
    gfx_text(surface, x, y, text, 1, rgb);
    gfx_text(surface, x + 1, y, text, 1, rgb);
}

static void format_uptime(char *out, uint32_t capacity) {
    uint32_t seconds = (uint32_t)(getticks() / ECHOS_TIMER_HZ);
    uint32_t hours = (seconds / 3600) % 100;
    uint32_t minutes = (seconds / 60) % 60;
    char digits[8];
    digits[0] = (char)('0' + (hours / 10) % 10);
    digits[1] = (char)('0' + hours % 10);
    digits[2] = ':';
    digits[3] = (char)('0' + (minutes / 10) % 10);
    digits[4] = (char)('0' + minutes % 10);
    uint32_t length = 0;
    while (length < 5 && length + 1 < capacity) {
        out[length] = digits[length];
        length++;
    }
    out[length] = '\0';
}

static void format_uptime_long(char *out, uint32_t capacity) {
    uint32_t seconds = (uint32_t)(getticks() / ECHOS_TIMER_HZ);
    uint32_t hours = seconds / 3600;
    uint32_t minutes = (seconds / 60) % 60;
    uint32_t secs = seconds % 60;
    char digits[16];
    int32_t at = 0;
    digits[at++] = (char)('0' + (hours / 10) % 10);
    digits[at++] = (char)('0' + hours % 10);
    digits[at++] = ':';
    digits[at++] = (char)('0' + (minutes / 10) % 10);
    digits[at++] = (char)('0' + minutes % 10);
    digits[at++] = ':';
    digits[at++] = (char)('0' + (secs / 10) % 10);
    digits[at++] = (char)('0' + secs % 10);
    int32_t length = 0;
    while (length < at && length + 1 < (int32_t)capacity) {
        out[length] = digits[length];
        length++;
    }
    out[length] = '\0';
}

static void format_number(char *out, uint32_t capacity, uint32_t value) {
    char digits[12];
    int32_t at = 0;
    if (value == 0) {
        digits[at++] = '0';
    }
    while (value != 0 && at < 10) {
        digits[at++] = (char)('0' + value % 10);
        value /= 10;
    }
    uint32_t length = 0;
    while (at > 0 && length + 1 < capacity) {
        out[length++] = digits[--at];
    }
    out[length] = '\0';
}

static void format_ip(char *out, uint32_t capacity, uint32_t ip) {
    if (ip == 0) {
        copy_text(out, capacity, "no address");
        return;
    }
    uint32_t at = 0;
    for (int part = 3; part >= 0; part--) {
        uint32_t value = (ip >> (8 * part)) & 0xFFu;
        char digits[4];
        int32_t count = 0;
        if (value == 0) {
            digits[count++] = '0';
        }
        while (value != 0) {
            digits[count++] = (char)('0' + value % 10);
            value /= 10;
        }
        while (count > 0 && at + 1 < capacity) {
            out[at++] = digits[--count];
        }
        if (part > 0 && at + 1 < capacity) {
            out[at++] = '.';
        }
    }
    out[at] = '\0';
}

static uint32_t memory_percent(void) {
    struct echos_meminfo info;
    zero(&info, sizeof(info));
    if (meminfo(&info) != 0 || info.frames_total == 0) {
        return 0;
    }
    return (uint32_t)((info.frames_total - info.frames_free) * 100 /
                      info.frames_total);
}

/* ---- the EchOS mark ------------------------------------------------------ */

/*
 * The EchOS mark: an open ring around a solid core, with a short notch at the
 * top. It is geometry, not artwork: four primitives, so it is crisp at every
 * size and can be drawn in any colour the interface needs.
 */
static void draw_mark(struct gfx_surface *surface, int32_t cx, int32_t cy,
                      int32_t size, uint32_t rgb) {
    int32_t radius = size / 2;
    int32_t thickness = size / 7;
    if (thickness < 1) {
        thickness = 1;
    }
    gfx_ring(surface, cx, cy, radius, thickness, rgb, 1);
    gfx_disc(surface, cx, cy, size / 5, rgb);
    /* The notch's two ends are squared off by the ring's exclusion, so a
     * small accent dot marks the opening instead of a gap with soft ends. */
    gfx_disc(surface, cx, cy - radius, thickness / 2 + 1, rgb);
}

/* ---- notifications ------------------------------------------------------ */

static void notify(enum gx_icon_kind icon, const char *title,
                   const char *body) {
    if (toast != NULL) {
        gx_close(toast);
        toast = NULL;
    }
    copy_text(toast_title, sizeof(toast_title), title);
    copy_text(toast_body, sizeof(toast_body), body);
    toast_icon = icon;

    toast = gx_open("Notification", DS_TOAST_W, DS_TOAST_H);
    if (toast == NULL) {
        printf("Desktop    : could not create the notification card\n");
        toast_deadline = 0;
        return;
    }
    gx_move(toast, gx_screen_width() - DS_TOAST_W - DS_TOAST_MARGIN,
            MENUBAR_H + DS_TOAST_MARGIN);
    toast_deadline = getticks() + (uint64_t)TOAST_MS * ECHOS_TIMER_HZ / 1000;
    printf("Desktop    : notification '%s' (%s)\n", toast_title, toast_body);
}

/* ---- dock layout -------------------------------------------------------- */

static void layout_dock(void) {
    slot_count = 0;
    int32_t x = PAD;
    slots[slot_count++] = (struct dock_slot){DOCK_LOGO, x, ITEM, -1};
    x += ITEM + GAP + 6;
    slots[slot_count++] = (struct dock_slot){DOCK_SEPARATOR, x, 1, -1};
    x += 1 + GAP + 6;
    for (int32_t index = 0; index < APP_COUNT; index++) {
        slots[slot_count++] = (struct dock_slot){DOCK_APP, x, ITEM, index};
        x += ITEM + GAP;
    }
    x += PAD - GAP;
    dock_width = x;
}

static const struct dock_slot *dock_at(int32_t x) {
    x -= DOCK_PAD;
    for (int32_t index = 0; index < slot_count; index++) {
        if (x >= slots[index].x &&
            x < slots[index].x + slots[index].width) {
            return &slots[index];
        }
    }
    return NULL;
}

/* ---- drawing: the menu bar ---------------------------------------------- */

static uint32_t network_state(bool *configured, char *address,
                              uint32_t capacity) {
    struct echos_netinfo net;
    zero(&net, sizeof(net));
    if (netinfo(&net) != 0) {
        *configured = false;
        copy_text(address, capacity, "no network device");
        return DS_TEXT_MUTED;
    }
    *configured = net.configured != 0;
    format_ip(address, capacity, net.ip);
    if (net.link_up == 0) {
        return DS_TEXT_MUTED;
    }
    return net.configured != 0 ? DS_SUCCESS : DS_WARNING;
}

static void draw_menubar(void) {
    struct gfx_surface *surface = &menubar->surface;
    int32_t width = menubar->width;

    gx_wallpaper_under(menubar, gx_screen_width(), gx_screen_height());
    gfx_fill_rect_alpha(surface, (struct gfx_rect){0, 0, width, MENUBAR_H},
                        DS_MENU_BG, 216);
    gfx_fill_rect_alpha(surface, (struct gfx_rect){0, MENUBAR_H - 1, width, 1},
                        DS_GLASS_EDGE, 44);

    draw_mark(surface, 20, MENUBAR_H / 2, 18, theme->accent_bright);

    /* The menu titles, laid out from the mark. */
    int32_t x = 44;
    if (active_title[0] != '\0') {
        text_bold(surface, x, (MENUBAR_H - 8) / 2, active_title, DS_TEXT);
        x += gfx_text_width(active_title, 1) + 22;
    } else {
        text_bold(surface, x, (MENUBAR_H - 8) / 2, "EchOS", DS_TEXT);
        x += gfx_text_width("EchOS", 1) + 22;
    }
    for (int32_t index = 1; index < MENU_COUNT; index++) {
        int32_t room = gfx_text_width(menus[index].title, 1);
        menubar_menu_rect[index] =
            (struct gfx_rect){x - 10, 0, room + 20, MENUBAR_H};
        if (menu_open == menus[index].kind) {
            gx_round(surface, (struct gfx_rect){x - 10, 4, room + 20,
                                                MENUBAR_H - 8},
                     7, DS_MENU_HOVER);
        }
        gfx_text(surface, x, (MENUBAR_H - 8) / 2, menus[index].title, 1,
                 DS_MENU_TEXT);
        x += room + 24;
    }
    menubar_menu_rect[0] = (struct gfx_rect){8, 0, 28, MENUBAR_H};

    /* The right side: network, memory, Control Centre and the clock. */
    int32_t right = width - 14;
    char clock[8];
    format_uptime(clock, sizeof(clock));
    int32_t clock_width = gfx_text_width(clock, 1);
    right -= clock_width;
    gfx_text(surface, right, (MENUBAR_H - 8) / 2, clock, 1, DS_MENU_TEXT);
    gfx_text(surface, right - 4, (MENUBAR_H - 6) / 2, "", 1, DS_TEXT_MUTED);
    right -= 22;

    menubar_cc_rect = (struct gfx_rect){right - 20, 3, 24, MENUBAR_H - 6};
    if (control_open) {
        gx_round(surface, menubar_cc_rect, 6, DS_MENU_HOVER);
    }
    gx_icon(surface, right - 18, (MENUBAR_H - 16) / 2, 16, GX_ICON_SLIDERS,
            control_open ? theme->accent_bright : DS_MENU_TEXT);
    right -= 28;

    char memory[16];
    format_number(memory, sizeof(memory), memory_percent());
    int32_t at = text_length(memory);
    memory[at] = '%';
    memory[at + 1] = '\0';
    int32_t memory_width = gfx_text_width(memory, 1);
    right -= memory_width;
    gfx_text(surface, right, (MENUBAR_H - 8) / 2, memory, 1, DS_TEXT_MUTED);
    right -= 24;
    /* Three small bars stand for the memory figure: the proportion of
     * physical frames in use, not a battery and not a decoration. */
    uint32_t used = memory_percent();
    for (int32_t bar = 0; bar < 3; bar++) {
        int32_t bar_h = 4 + bar * 3;
        bool on = used >= (uint32_t)(40 + bar * 30);
        gfx_fill_rect(surface,
                      (struct gfx_rect){right + bar * 4,
                                        MENUBAR_H - 8 - bar_h, 2, bar_h},
                      on ? theme->accent_bright : DS_TEXT_MUTED);
    }
    right -= 22;

    bool configured = false;
    char address[24];
    uint32_t state = network_state(&configured, address, sizeof(address));
    gx_icon(surface, right - 16, (MENUBAR_H - 16) / 2, 16, GX_ICON_WIFI,
            state == DS_TEXT_MUTED ? DS_TEXT_MUTED : state);
    gx_present(menubar);
}

/* ---- drawing: the dock -------------------------------------------------- */

static void draw_tooltip(void) {
    if (tooltip == NULL) {
        return;
    }
    struct gfx_surface *surface = &tooltip->surface;
    gx_wallpaper_under(tooltip, gx_screen_width(), gx_screen_height());
    gx_glass(surface, (struct gfx_rect){0, 0, tooltip->width, tooltip->height},
             8, 225, theme);
    int32_t width = gfx_text_width(tip_text, 1);
    gfx_text(surface, (tooltip->width - width) / 2,
             (tooltip->height - 8) / 2, tip_text, 1, theme->text);
    gx_present(tooltip);
}

static void set_tooltip(const char *text) {
    if (tooltip == NULL) {
        return;
    }
    if (text == NULL) {
        if (tip_visible) {
            gx_show(tooltip, false);
            tip_visible = false;
            printf("Desktop    : tooltip hidden\n");
        }
        return;
    }
    if (tip_visible && text_length(text) == text_length(tip_text) &&
        gfx_text_width(text, 1) == gfx_text_width(tip_text, 1)) {
        bool same = true;
        for (int32_t index = 0; text[index] != '\0'; index++) {
            if (text[index] != tip_text[index]) {
                same = false;
                break;
            }
        }
        if (same) {
            return;
        }
    }
    copy_text(tip_text, sizeof(tip_text), text);
    int32_t width = gfx_text_width(tip_text, 1) + 24;
    if (width < 56) {
        width = 56;
    }
    if (width > tooltip->width) {
        gx_resize(tooltip, width, TIP_H);
    }
    gx_move(tooltip, dock_x + dock_width / 2 - width / 2,
            dock_y - TIP_H - 8);
    draw_tooltip();
    if (!tip_visible) {
        gx_show(tooltip, true);
        tip_visible = true;
    }
    gx_raise(tooltip);
    printf("Desktop    : tooltip '%s'\n", tip_text);
}

static void draw_dock(void) {
    struct gfx_surface *surface = &dock->surface;
    int32_t width = dock->width - 2 * DOCK_PAD;
    int32_t height = dock->height - 2 * DOCK_PAD;

    gx_wallpaper_under(dock, gx_screen_width(), gx_screen_height());
    /* Everything below is drawn in panel coordinates one padding step inside
     * the surface, so the glass shadow has somewhere to fall. */
    struct gfx_surface panel = *surface;
    panel.pixels = surface->pixels + (uint64_t)DOCK_PAD * (uint64_t)surface->stride + DOCK_PAD;
    panel.width = width;
    panel.height = height;
    gx_glass(&panel, (struct gfx_rect){0, 0, width, height}, DS_DOCK_RADIUS, 232,
             theme);

    for (int32_t index = 0; index < slot_count; index++) {
        const struct dock_slot *slot = &slots[index];
        if (slot->kind == DOCK_SEPARATOR) {
            gfx_fill_rect(&panel,
                          (struct gfx_rect){slot->x, (height - 30) / 2, 1, 30},
                          gfx_blend(DS_GLASS_EDGE, DS_GLASS, 90));
            continue;
        }
        bool hot = dock_hot == index;
        int32_t size = hot ? HOVER : ITEM;
        int32_t top = (height - size) / 2 - (hot ? 5 : 0);

        if (slot->kind == DOCK_LOGO) {
            if (hot) {
                gx_round_alpha(&panel,
                               (struct gfx_rect){slot->x - 4, top - 4,
                                                 size + 8, size + 8},
                               12, DS_GLASS_EDGE, 40);
            }
            draw_mark(&panel, slot->x + ITEM / 2, top + size / 2, size - 6,
                      hot ? theme->accent_bright : theme->accent);
            continue;
        }
        if (slot->kind == DOCK_APP) {
            int32_t left = slot->x - (size - ITEM) / 2;
            if (hot) {
                gx_round_alpha(&panel,
                               (struct gfx_rect){left - 3, top - 3, size + 6,
                                                 size + 6},
                               13, DS_GLASS_EDGE, 40);
            }
            gx_app_icon(&panel, left, top, size, apps[slot->app].icon);
            if (apps[slot->app].pid > 0) {
                gfx_disc(&panel, slot->x + ITEM / 2, height - 8, 2,
                         theme->accent_bright);
            }
        }
    }
    gx_present(dock);
}

/* ---- drawing: the launcher ---------------------------------------------- */

static bool matches(const struct desktop_app *app) {
    if (search_length == 0) {
        return true;
    }
    const char *text = app->title;
    for (int32_t at = 0; text[at] != '\0'; at++) {
        bool same = true;
        for (int32_t index = 0; index < search_length; index++) {
            char left = text[at + index];
            if (left == '\0') {
                same = false;
                break;
            }
            if (left >= 'A' && left <= 'Z') {
                left = (char)(left - 'A' + 'a');
            }
            if (left != search[index]) {
                same = false;
                break;
            }
        }
        if (same) {
            return true;
        }
    }
    return false;
}

static int32_t visible_rows(void) {
    int32_t rows = 0;
    for (int32_t index = 0; index < APP_COUNT; index++) {
        if (matches(&apps[index])) {
            rows++;
        }
    }
    return rows;
}

static int32_t row_app(int32_t row) {
    int32_t seen = 0;
    for (int32_t index = 0; index < APP_COUNT; index++) {
        if (!matches(&apps[index])) {
            continue;
        }
        if (seen == row) {
            return index;
        }
        seen++;
    }
    return -1;
}

static int32_t launcher_height(void) {
    int32_t rows = visible_rows();
    if (rows < 1) {
        rows = 1;
    }
    return LAUNCHER_HEAD + rows * ROW_H + LAUNCHER_FOOT;
}

/* The panel grows and shrinks with the number of matches, anchored to the
 * dock: a search that finds one application leaves a small panel, not a tall
 * one with a hole in it. */
static void launcher_resize(void) {
    if (launcher == NULL) {
        return;
    }
    int32_t height = launcher_height();
    gx_resize(launcher, LAUNCHER_W, height);
    gx_move(launcher, dock_x + (dock_width - LAUNCHER_W) / 2,
            dock_y - DS_LAUNCHER_GAP - height);
}

static void draw_launcher(void) {
    struct gfx_surface *surface = &launcher->surface;
    int32_t width = launcher->width;
    int32_t height = launcher->height;

    gx_wallpaper_under(launcher, gx_screen_width(), gx_screen_height());
    uint32_t reveal = (uint32_t)launcher_reveal * 255u / DS_ANIM_FRAMES;
    if (reveal > 255) {
        reveal = 255;
    }
    gx_glass(surface, (struct gfx_rect){0, 0, width, height},
             DS_RADIUS_PANEL, (uint8_t)(220 * reveal / 255), theme);

    draw_mark(surface, 26, 26, 18, theme->accent_bright);
    text_bold(surface, 44, 18, "EchOS", DS_TEXT);
    gfx_text_tracked(surface, 44, 34, "APPLICATIONS", 1, 2, DS_TEXT_MUTED);

    gx_search_field(surface,
                    (struct gfx_rect){16, 52, width - 32, SEARCH_H},
                    search, true, theme);

    int32_t rows = visible_rows();
    int32_t y = LAUNCHER_HEAD;
    for (int32_t row = 0; row < rows; row++) {
        int32_t app = row_app(row);
        if (app < 0) {
            continue;
        }
        struct gfx_rect area = {10, y, width - 20, ROW_H - 6};
        bool selected = row == selected_row;
        if (selected) {
            gx_round(surface, area, 10,
                     gfx_blend(theme->accent, theme->glass, 70));
        } else if (row == launcher_hot) {
            gx_round(surface, area, 10, theme->hot);
        }
        gx_app_icon(surface, area.x + 10, area.y + 6, 36, apps[app].icon);
        text_bold(surface, area.x + 58, area.y + 13, apps[app].title,
                  theme->text);
        gfx_text(surface, area.x + 58, area.y + 27, apps[app].path, 1,
                 DS_TEXT_MUTED);
        if (apps[app].pid > 0) {
            gfx_text(surface, area.x + area.w - 62, area.y + 19, "running", 1,
                     theme->accent_bright);
        }
        y += ROW_H;
    }
    if (rows == 0) {
        gfx_text(surface, 24, LAUNCHER_HEAD + 16,
                 "No application matches that name", 1, theme->bad);
    }

    gfx_fill_rect(surface,
                  (struct gfx_rect){16, height - LAUNCHER_FOOT, width - 32, 1},
                  gfx_blend(theme->border, theme->glass, 90));
    gfx_text(surface, 22, height - 24,
             "Enter to open    Esc to close    Type to search", 1,
             DS_TEXT_MUTED);
    gx_present(launcher);
}

static void open_launcher(void) {
    if (launcher_open) {
        return;
    }
    launcher_open = true;
    launcher_hot = -1;
    selected_row = 0;
    launcher_reveal = 0;
    search_length = 0;
    search[0] = '\0';
    launcher_resize();
    gx_show(launcher, true);
    gx_raise(launcher);
    printf("Desktop    : launcher opened\n");
}

static void close_launcher(void) {
    if (!launcher_open) {
        return;
    }
    launcher_open = false;
    gx_show(launcher, false);
    printf("Desktop    : launcher closed\n");
}

/* ---- drawing: the Control Centre ---------------------------------------- */

static void draw_control(void) {
    /*
     * The panel is composed off screen and copied into the shared surface in
     * one pass. The compositor reads that surface whenever it likes, so
     * drawing into it directly let a frame be composed halfway through a
     * draw: a panel made of glass with no content. A private canvas means the
     * server only ever sees a finished panel.
     */
    static uint32_t canvas_pixels[CC_W * CC_H];
    static struct gfx_surface canvas;
    int32_t width = control->width;
    int32_t height = control->height;
    if (width > CC_W) {
        width = CC_W;
    }
    if (height > CC_H) {
        height = CC_H;
    }

    canvas = control->surface;
    canvas.pixels = canvas_pixels;
    canvas.width = width;
    canvas.height = height;
    canvas.stride = width;
    canvas.clipped = false;
    canvas.clip = (struct gfx_rect){0, 0, width, height};
    struct gfx_surface *surface = &canvas;

    wallpaper_sample(surface, control->x, control->y, gx_screen_width(),
                     gx_screen_height());
    uint32_t reveal = (uint32_t)control_reveal * 255u / DS_ANIM_FRAMES;
    if (reveal > 255) {
        reveal = 255;
    }
    gx_glass(surface, (struct gfx_rect){0, 0, width, height},
             DS_CC_RADIUS, (uint8_t)(226 * reveal / 255), theme);

    text_bold(surface, 20, 18, "Control Centre", DS_TEXT);
    gx_icon(surface, width - 36, 16, 18, GX_ICON_SLIDERS,
             theme->accent_bright);

    /* Network: the live state of the one device this kernel drives. */
    struct gfx_rect net = {16, 48, width - 32, DS_CC_TILE_H};
    gx_round(surface, net, DS_RADIUS_CARD, gfx_blend(theme->glass,
                                                     0xFFFFFFu, 18));
    bool configured = false;
    char address[24];
    uint32_t state = network_state(&configured, address, sizeof(address));
    gx_icon(surface, net.x + 14, net.y + 12, 20, GX_ICON_WIFI, state);
    text_bold(surface, net.x + 44, net.y + 12, "Ethernet (VirtIO)", DS_TEXT);
    gfx_text(surface, net.x + 44, net.y + 28,
             configured ? "Connected" : "No link", 1,
             state == DS_SUCCESS ? theme->good : theme->dim);
    gx_text_fit(surface, net.x + 44, net.y + 42, net.w - 60, address, 1,
                 DS_TEXT_MUTED);
    gfx_disc(surface, net.x + net.w - 18, net.y + 20, 4,
             configured ? theme->good : theme->dim);

    /* Appearance: a real switch, applied and persisted. */
    gfx_text_tracked(surface, 20, 124, "APPEARANCE", 1, 2, DS_TEXT_MUTED);
    struct gfx_rect light = {16, 142, 104, 34};
    struct gfx_rect dark = {126, 142, 104, 34};
    gx_segment(surface, light, "Light", !prefs.light, false, theme);
    gx_segment(surface, dark, "Dark", prefs.light, false, theme);

    gfx_text_tracked(surface, 20, 190, "ACCENT", 1, 2, DS_TEXT_MUTED);
    static const uint32_t accent_values[3] = {DS_ACCENT, DS_CYAN, DS_VIOLET};
    static const char *accent_names[3] = {"Azure", "Cyan", "Violet"};
    for (int32_t index = 0; index < 3; index++) {
        struct gfx_rect swatch = {16 + index * 44, 208, 34, 34};
        gx_round(surface, swatch, 10, accent_values[index]);
        if (prefs.accent == accent_values[index]) {
            gx_round_outline(surface,
                             (struct gfx_rect){swatch.x - 3, swatch.y - 3,
                                               swatch.w + 6, swatch.h + 6},
                             12, theme->text);
        }
        gfx_text(surface, swatch.x, swatch.y + 40, accent_names[index], 1,
                 DS_TEXT_MUTED);
    }

    /* Display: read from the server's screen information. */
    struct echos_screeninfo display;
    zero(&display, sizeof(display));
    (void)screen_info(&display);
    gfx_text_tracked(surface, 20, 266, "DISPLAY", 1, 2, DS_TEXT_MUTED);
    struct gfx_rect disp = {16, 282, width - 32, 52};
    gx_round(surface, disp, DS_RADIUS_CARD, gfx_blend(theme->glass,
                                                      0xFFFFFFu, 18));
    char resolution[24];
    format_number(resolution, sizeof(resolution), display.width);
    int32_t at = text_length(resolution);
    resolution[at++] = ' ';
    resolution[at++] = 'x';
    resolution[at++] = ' ';
    char height_text[12];
    format_number(height_text, sizeof(height_text), display.height);
    for (int32_t index = 0; height_text[index] != '\0' && at < 22; index++) {
        resolution[at++] = height_text[index];
    }
    resolution[at] = '\0';
    gfx_text(surface, disp.x + 14, disp.y + 10, resolution, 1, theme->text);
    gfx_text(surface, disp.x + 14, disp.y + 26, "32-bit direct colour", 1,
             DS_TEXT_MUTED);
    gfx_text(surface, disp.x + disp.w - 118, disp.y + 18, "not adjustable",
             1, DS_TEXT_MUTED);

    /* System: real memory and the session clock. */
    gfx_text_tracked(surface, 20, 350, "SYSTEM", 1, 2, DS_TEXT_MUTED);
    struct echos_meminfo memory;
    zero(&memory, sizeof(memory));
    (void)meminfo(&memory);
    uint32_t used = memory.frames_total == 0
                        ? 0
                        : (uint32_t)((memory.frames_total - memory.frames_free) *
                                     100 / memory.frames_total);
    char memory_text[24];
    format_number(memory_text, sizeof(memory_text), used);
    at = text_length(memory_text);
    memory_text[at++] = '%';
    memory_text[at++] = ' ';
    memory_text[at++] = 'o';
    memory_text[at++] = 'f';
    memory_text[at++] = ' ';
    memory_text[at++] = 'R';
    memory_text[at++] = 'A';
    memory_text[at++] = 'M';
    memory_text[at] = '\0';
    gfx_text(surface, 20, 368, memory_text, 1, theme->text);
    gx_progress(surface, (struct gfx_rect){20, 388, width - 40, 6}, used * 10,
                theme);

    char uptime[16];
    format_uptime_long(uptime, sizeof(uptime));
    gfx_text(surface, 20, 404, "Session uptime", 1, DS_TEXT_MUTED);
    gfx_text(surface, width - 20 - gfx_text_width(uptime, 1), 404, uptime, 1,
             theme->text);

    /* What this machine cannot do is stated, not simulated. */
    gfx_fill_rect(surface,
                  (struct gfx_rect){16, 428, width - 32, 1},
                  gfx_blend(theme->border, theme->glass, 100));
    gx_icon(surface, 18, 438, 14, GX_ICON_VOLUME, DS_TEXT_MUTED);
    gfx_text(surface, 40, 441, "Audio: no driver", 1, DS_TEXT_MUTED);
    gx_icon(surface, 190, 438, 14, GX_ICON_BRIGHTNESS, DS_TEXT_MUTED);
    gfx_text(surface, 212, 441, "Brightness: none", 1, DS_TEXT_MUTED);

    for (int32_t row = 0; row < height; row++) {
        uint32_t *target = control->surface.pixels +
                           (uint64_t)row * (uint64_t)control->surface.stride;
        const uint32_t *source = canvas_pixels + (uint64_t)row * (uint64_t)width;
        for (int32_t column = 0; column < width; column++) {
            target[column] = source[column];
        }
    }
    gx_present(control);
}

static void open_control(void) {
    control_open = true;
    control_reveal = 0;
    control_settle = 0;
    gx_show(control, true);
    gx_raise(control);
    printf("Desktop    : control centre opened at (%d,%d) %dx%d\n",
           control->x, control->y, control->width, control->height);
}

static void close_control(void) {
    if (!control_open) {
        return;
    }
    control_open = false;
    gx_show(control, false);
    printf("Desktop    : control centre closed\n");
}

/* ---- menus -------------------------------------------------------------- */

static const struct menu_def *menu_by_kind(enum menu_kind kind) {
    for (int32_t index = 0; index < MENU_COUNT; index++) {
        if (menus[index].kind == kind) {
            return &menus[index];
        }
    }
    return NULL;
}

static void close_menu(void) {
    if (menu_window != NULL) {
        gx_close(menu_window);
        menu_window = NULL;
    }
    if (menu_open != MENU_NONE) {
        menu_open = MENU_NONE;
        menu_hot = -1;
        printf("Desktop    : menu closed\n");
        draw_menubar();
    }
}

static void draw_menu(void) {
    if (menu_window == NULL) {
        return;
    }
    const struct menu_def *def = menu_by_kind(menu_open);
    if (def == NULL) {
        return;
    }
    struct gfx_surface *surface = &menu_window->surface;
    int32_t width = menu_window->width;
    int32_t height = menu_window->height;

    gx_wallpaper_under(menu_window, gx_screen_width(), gx_screen_height());
    gx_glass(surface, (struct gfx_rect){0, 0, width, height},
             DS_RADIUS_CARD, 244, theme);
    int32_t y = 6;
    for (int32_t index = 0; index < def->count; index++) {
        struct gfx_rect row = {6, y, width - 12, MENU_ITEM_H - 2};
        gx_menu_row(surface, row, def->items[index].label,
                    def->items[index].shortcut, def->items[index].enabled,
                    menu_hot == index, theme);
        y += MENU_ITEM_H;
    }
    gx_present(menu_window);
}

static void open_menu(enum menu_kind kind, int32_t x) {
    close_menu();
    const struct menu_def *def = menu_by_kind(kind);
    if (def == NULL) {
        return;
    }
    int32_t height = def->count * MENU_ITEM_H + 12;
    menu_x = x;
    menu_y = MENUBAR_H + 4;
    menu_height = height;
    if (menu_x + MENU_W > gx_screen_width() - 8) {
        menu_x = gx_screen_width() - MENU_W - 8;
    }
    menu_window = gx_open("Menu", MENU_W, height);
    if (menu_window == NULL) {
        printf("Desktop    : could not open the %s menu\n", def->title);
        return;
    }
    gx_move(menu_window, menu_x, menu_y);
    menu_open = kind;
    menu_hot = -1;
    printf("Desktop    : menu %s opened at (%d,%d) %dx%d\n",
           kind == MENU_LOGO ? "EchOS" : def->title, menu_x, menu_y, MENU_W,
           height);
    draw_menu();
    gx_show(menu_window, true);
    gx_raise(menu_window);
    draw_menubar();
}

/* ---- drawing: the notification ----------------------------------------- */

static void draw_toast(void) {
    if (toast == NULL) {
        return;
    }
    struct gfx_surface *surface = &toast->surface;
    gx_wallpaper_under(toast, gx_screen_width(), gx_screen_height());
    gx_notification(surface,
                    (struct gfx_rect){0, 0, toast->width, toast->height},
                    toast_icon, toast_title, toast_body, theme);
    gx_raise(toast);
    gx_present(toast);
}

/* ---- session ------------------------------------------------------------ */

static void activate(int32_t app) {
    struct echos_gfx_msg message;
    zero(&message, sizeof(message));
    message.type = ECHOS_GFX_ACTIVATE;
    message.window = (uint32_t)apps[app].pid;
    (void)msg_send(gx_server_pid(), &message, sizeof(message));
    printf("Desktop    : activate '%s' pid %d\n", apps[app].title,
           apps[app].pid);
}

static void launch(int32_t index) {
    if (index < 0 || index >= APP_COUNT) {
        return;
    }
    close_launcher();
    if (apps[index].pid > 0) {
        activate(index);
        return;
    }
    int child = fork();
    if (child == 0) {
        char *const argv[] = {(char *)apps[index].path, NULL};
        execv(apps[index].path, argv);
        printf("Desktop    : could not start %s\n", apps[index].path);
        exit(127);
    }
    if (child < 0) {
        printf("Desktop    : fork failed for %s\n", apps[index].path);
        return;
    }
    apps[index].pid = child;
    active_pid = (uint32_t)child;
    copy_text(active_title, sizeof(active_title), apps[index].title);
    printf("Desktop    : started '%s' pid %d\n", apps[index].title, child);
    notify(apps[index].icon, apps[index].title, "started");
    draw_dock();
    draw_menubar();
    if (toast != NULL) {
        draw_toast();
    }
}

static void force_quit(int32_t index) {
    if (index < 0 || index >= APP_COUNT || apps[index].pid <= 0) {
        return;
    }
    int pid = apps[index].pid;
    printf("Desktop    : force quit '%s' pid %d\n", apps[index].title, pid);
    (void)kill(pid, SIGKILL);
    notify(GX_ICON_POWER, apps[index].title, "was force quit");
    if (toast != NULL) {
        draw_toast();
    }
}

static int32_t app_by_pid(uint32_t pid) {
    for (int32_t index = 0; index < APP_COUNT; index++) {
        if ((uint32_t)apps[index].pid == pid) {
            return index;
        }
    }
    return -1;
}

static void reap(void) {
    for (int32_t index = 0; index < APP_COUNT; index++) {
        if (apps[index].pid <= 0) {
            continue;
        }
        uint64_t status = 0;
        int reaped = waitpid_flags(apps[index].pid, &status, ECHOS_WNOHANG);
        if (reaped == apps[index].pid) {
            char body[64];
            int at = 0;
            const char *prefix = "exited, status ";
            for (int32_t ch = 0; prefix[ch] != '\0' && at < 34; ch++) {
                body[at++] = prefix[ch];
            }
            uint64_t value = ECHOS_WEXITED(status)
                                 ? (uint64_t)ECHOS_WEXITSTATUS(status)
                                 : status;
            char digits[24];
            int digits_at = 0;
            if (value == 0) {
                digits[digits_at++] = '0';
            }
            while (value != 0 && digits_at < 22) {
                digits[digits_at++] = (char)('0' + value % 10);
                value /= 10;
            }
            while (digits_at > 0 && at < 60) {
                body[at++] = digits[--digits_at];
            }
            body[at] = '\0';
            printf("Desktop    : '%s' %s\n", apps[index].title, body);
            notify(apps[index].icon, apps[index].title, body);
            apps[index].pid = 0;
            if (active_pid == (uint32_t)reaped) {
                active_pid = 0;
                active_title[0] = '\0';
            }
            draw_dock();
            draw_menubar();
        }
    }
}

/* ---- actions ------------------------------------------------------------ */

static void set_appearance(void) {
    prefs.light = !prefs.light;
    theme = prefs.light ? &gx_light : &gx_dark;
    (void)gx_prefs_save(&prefs);
    printf("Desktop    : appearance %s saved\n", prefs.light ? "light" : "dark");
    draw_menubar();
    draw_dock();
    if (launcher_open) {
        draw_launcher();
    }
    if (control_open) {
        draw_control();
    }
    notify(GX_ICON_LEAF, "Appearance",
           prefs.light ? "Light mode, saved to /SETTINGS.CFG"
                       : "Dark mode, saved to /SETTINGS.CFG");
    if (toast != NULL) {
        draw_toast();
    }
}

static void run_action(enum action action) {
    switch (action) {
        case ACT_ABOUT_SESSION: {
            char body[72];
            copy_text(body, sizeof(body), "EchOS graphics session, ");
            format_uptime_long(body + text_length(body),
                               sizeof(body) - (uint32_t)text_length(body));
            notify(GX_ICON_LEAF, "EchOS", body);
            break;
        }
        case ACT_SETTINGS:
        case ACT_NEW_FILES:
        case ACT_MONITOR: {
            int32_t index = 0;
            if (action == ACT_SETTINGS) {
                index = 1;
            } else if (action == ACT_NEW_FILES) {
                index = 0;
            } else {
                index = 2;
            }
            launch(index);
            break;
        }
        case ACT_CONTROL_CENTRE:
            if (control_open) {
                close_control();
            } else {
                close_launcher();
                open_control();
                draw_control();
            }
            break;
        case ACT_LAUNCHER:
            open_launcher();
            launcher_resize();
            draw_launcher();
            break;
        case ACT_APPEARANCE:
            set_appearance();
            break;
        case ACT_CLOSE:
            if (active_pid != 0) {
                gx_window_action(active_pid, ECHOS_GFX_WA_CLOSE);
                printf("Desktop    : window action close for pid %u\n",
                       active_pid);
            }
            break;
        case ACT_MINIMISE:
            if (active_pid != 0) {
                gx_window_action(active_pid, ECHOS_GFX_WA_MINIMISE);
                printf("Desktop    : window action minimise for pid %u\n",
                       active_pid);
            }
            break;
        case ACT_ZOOM:
            if (active_pid != 0) {
                gx_window_action(active_pid, ECHOS_GFX_WA_ZOOM);
                printf("Desktop    : window action zoom for pid %u\n",
                       active_pid);
            }
            break;
        case ACT_FORCE_QUIT: {
            int32_t index = app_by_pid(active_pid);
            if (index >= 0) {
                force_quit(index);
            } else {
                notify(GX_ICON_INFO, "Force Quit", "no running application");
            }
            break;
        }
        case ACT_RAISE_ALL: {
            /* The server raises each application when it is asked to
             * activate it, so a "bring all to front" walks the dock. */
            for (int32_t index = 0; index < APP_COUNT; index++) {
                if (apps[index].pid > 0) {
                    activate(index);
                }
            }
            break;
        }
        case ACT_UNAVAILABLE_CLIPBOARD:
            notify(GX_ICON_INFO, "Clipboard",
                   "no clipboard service in this build");
            break;
        case ACT_UNAVAILABLE_UNDO:
            notify(GX_ICON_INFO, "Undo", "applications keep no undo history");
            break;
        case ACT_NONE:
        default:
            break;
    }
    if (toast != NULL) {
        draw_toast();
    }
}

/* ---- input: menu bar ---------------------------------------------------- */

static void handle_menubar_event(const struct gx_event *event) {
    if (event->type != ECHOS_GFX_EV_BUTTON || !event->pressed) {
        return;
    }
    /* The menu bar acts on the primary button only: a middle or secondary
     * click on a title must not open a menu behind the user's back. */
    if (event->key != 1) {
        return;
    }
    if (gfx_rect_contains(menubar_menu_rect[0], event->x, event->y)) {
        if (menu_open == MENU_LOGO) {
            close_menu();
        } else {
            open_menu(MENU_LOGO, 8);
        }
        return;
    }
    for (int32_t index = 1; index < MENU_COUNT; index++) {
        if (!gfx_rect_contains(menubar_menu_rect[index], event->x, event->y)) {
            continue;
        }
        close_launcher();
        if (menu_open == menus[index].kind) {
            close_menu();
        } else {
            open_menu(menus[index].kind, menubar_menu_rect[index].x);
        }
        return;
    }
    if (gfx_rect_contains(menubar_cc_rect, event->x, event->y)) {
        close_menu();
        close_launcher();
        if (control_open) {
            close_control();
        } else {
            open_control();
            draw_control();
        }
        return;
    }
    close_menu();
}

/* ---- input: dock -------------------------------------------------------- */

static void handle_dock_event(const struct gx_event *event) {
    if (event->type == ECHOS_GFX_EV_MOVE) {
        int32_t hot = -1;
        const struct dock_slot *slot = dock_at(event->x);
        if (slot != NULL) {
            for (int32_t index = 0; index < slot_count; index++) {
                if (&slots[index] == slot) {
                    hot = index;
                    break;
                }
            }
        }
        if (hot != dock_hot) {
            dock_hot = hot;
            draw_dock();
            if (hot >= 0 && slots[hot].kind == DOCK_APP) {
                set_tooltip(apps[slots[hot].app].title);
            } else if (hot >= 0 && slots[hot].kind == DOCK_LOGO) {
                set_tooltip("Launchpad");
            } else {
                set_tooltip(NULL);
            }
        }
        return;
    }
    if (event->type != ECHOS_GFX_EV_BUTTON || !event->pressed) {
        return;
    }
    if (event->key != 1 && event->key != 2) {
        return;
    }
    const struct dock_slot *slot = dock_at(event->x);
    if (slot == NULL) {
        return;
    }
    bool right = event->key == 2;
    if (slot->kind == DOCK_LOGO) {
        if (launcher_open) {
            close_launcher();
        } else {
            close_menu();
            close_control();
            open_launcher();
            launcher_resize();
            draw_launcher();
        }
        return;
    }
    if (slot->kind == DOCK_APP) {
        if (right) {
            force_quit(slot->app);
            return;
        }
        printf("Desktop    : dock click -> '%s'\n", apps[slot->app].title);
        launch(slot->app);
        return;
    }
}

/* ---- input: launcher ---------------------------------------------------- */

static void search_backspace(void) {
    if (search_length > 0) {
        search_length--;
        search[search_length] = '\0';
    }
}

static void handle_launcher_event(const struct gx_event *event) {
    if (event->type == ECHOS_GFX_EV_MOVE) {
        int32_t hot = -1;
        int32_t rows = visible_rows();
        if (event->y >= LAUNCHER_HEAD) {
            int32_t row = (event->y - LAUNCHER_HEAD) / ROW_H;
            if (row >= 0 && row < rows) {
                hot = row;
            }
        }
        if (hot != launcher_hot) {
            launcher_hot = hot;
            if (hot >= 0) {
                selected_row = hot;
            }
            draw_launcher();
        }
        return;
    }

    if (event->type == ECHOS_GFX_EV_BUTTON && event->pressed) {
        if (event->y >= 52 && event->y < 52 + SEARCH_H) {
            return;
        }
        int32_t rows = visible_rows();
        int32_t row = -1;
        if (event->y >= LAUNCHER_HEAD) {
            row = (event->y - LAUNCHER_HEAD) / ROW_H;
        }
        if (row >= 0 && row < rows) {
            int32_t app = row_app(row);
            launch(app);
        } else {
            close_launcher();
        }
        return;
    }

    if (event->type != ECHOS_GFX_EV_KEY || !event->pressed) {
        return;
    }
    if (event->key == 0x01) {
        close_launcher();
        return;
    }
    if (event->key == 0x0E) {
        search_backspace();
        selected_row = 0;
        launcher_resize();
        draw_launcher();
        return;
    }
    if (event->key == 0x1C) {
        int32_t rows = visible_rows();
        if (selected_row >= rows) {
            selected_row = rows > 0 ? rows - 1 : 0;
        }
        int32_t app = row_app(selected_row);
        if (app >= 0) {
            launch(app);
        }
        return;
    }
    if (event->key == 0x48) {
        if (selected_row > 0) {
            selected_row--;
            launcher_hot = selected_row;
            draw_launcher();
        }
        return;
    }
    if (event->key == 0x50) {
        int32_t rows = visible_rows();
        if (selected_row + 1 < rows) {
            selected_row++;
            launcher_hot = selected_row;
            draw_launcher();
        }
        return;
    }
    char character = (char)event->character;
    if (character >= 32 && character < 127) {
        if (search_length < SEARCH_MAX) {
            char lower = character;
            if (lower >= 'A' && lower <= 'Z') {
                lower = (char)(lower - 'A' + 'a');
            }
            search[search_length++] = lower;
            search[search_length] = '\0';
            selected_row = 0;
            launcher_hot = -1;
            printf("Desktop    : launcher search '%s', %d of %d applications\n",
                   search, visible_rows(), APP_COUNT);
            launcher_resize();
            draw_launcher();
        }
    }
}

/* ---- input: menu and Control Centre ------------------------------------ */

static void handle_menu_event(const struct gx_event *event) {
    const struct menu_def *def = menu_by_kind(menu_open);
    if (def == NULL) {
        return;
    }
    if (event->type == ECHOS_GFX_EV_MOVE) {
        int32_t hot = -1;
        if (event->y >= 6) {
            int32_t row = (event->y - 6) / MENU_ITEM_H;
            if (row >= 0 && row < def->count) {
                hot = row;
            }
        }
        if (hot != menu_hot) {
            menu_hot = hot;
            draw_menu();
        }
        return;
    }
    if (event->type != ECHOS_GFX_EV_BUTTON || !event->pressed) {
        return;
    }
    int32_t row = event->y >= 6 ? (event->y - 6) / MENU_ITEM_H : -1;
    if (row < 0 || row >= def->count) {
        close_menu();
        return;
    }
    enum action action = def->items[row].action;
    printf("Desktop    : menu item '%s'\n", def->items[row].label);
    close_menu();
    run_action(action);
}

static void handle_control_event(const struct gx_event *event) {
    if (event->type != ECHOS_GFX_EV_BUTTON || !event->pressed) {
        return;
    }
    if (event->x >= 16 && event->x < 120 && event->y >= 142 &&
        event->y < 176) {
        if (prefs.light) {
            prefs.light = false;
            theme = &gx_dark;
            (void)gx_prefs_save(&prefs);
            printf("Desktop    : appearance dark, accent %06x saved\n",
                   prefs.accent);
            draw_menubar();
            draw_dock();
            draw_control();
        }
        return;
    }
    if (event->x >= 126 && event->x < 230 && event->y >= 142 &&
        event->y < 176) {
        if (!prefs.light) {
            prefs.light = true;
            theme = &gx_light;
            (void)gx_prefs_save(&prefs);
            printf("Desktop    : appearance light, accent %06x saved\n",
                   prefs.accent);
            draw_menubar();
            draw_dock();
            draw_control();
        }
        return;
    }
    static const uint32_t accent_values[3] = {DS_ACCENT, DS_CYAN, DS_VIOLET};
    for (int32_t index = 0; index < 3; index++) {
        if (event->x >= 16 + index * 44 && event->x < 46 + index * 44 &&
            event->y >= 208 && event->y < 242) {
            prefs.accent = accent_values[index];
            (void)gx_prefs_save(&prefs);
            printf("Desktop    : accent %06x saved\n", prefs.accent);
            draw_control();
            draw_dock();
            notify(GX_ICON_LEAF, "Appearance",
                   "accent saved to /SETTINGS.CFG");
            if (toast != NULL) {
                draw_toast();
            }
            return;
        }
    }
}

/* ---- main --------------------------------------------------------------- */

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;
    if (gx_connect() != 0) {
        printf("Desktop    : no graphics server (%d)\n", errno);
        return 1;
    }

    (void)gx_prefs_load(&prefs);
    if (prefs.light) {
        theme = &gx_light;
    }

    int32_t screen_width = gx_screen_width();
    int32_t screen_height = gx_screen_height();
    if (screen_width < 320) {
        screen_width = 320;
    }

    layout_dock();
    dock_x = (screen_width - dock_width) / 2;
    dock_y = screen_height - DOCK_H - MARGIN;

    menubar = gx_open_chrome("MenuBar", screen_width, MENUBAR_H);
    if (menubar == NULL) {
        printf("Desktop    : could not create the menu bar\n");
        return 1;
    }
    gx_move(menubar, 0, 0);

    dock = gx_open_chrome("Dock", dock_width + 2 * DOCK_PAD, DOCK_H + 2 * DOCK_PAD);
    if (dock == NULL) {
        printf("Desktop    : could not create the dock\n");
        return 1;
    }
    gx_move(dock, dock_x - DOCK_PAD, dock_y - DOCK_PAD);

    launcher = gx_open("Launcher", LAUNCHER_W,
                       LAUNCHER_HEAD + APP_COUNT * ROW_H + LAUNCHER_FOOT);
    if (launcher == NULL) {
        printf("Desktop    : could not create the launcher\n");
        return 1;
    }
    launcher_resize();
    gx_show(launcher, false);
    launcher_open = false;

    tooltip = gx_open("ToolTip", 180, TIP_H);
    if (tooltip == NULL) {
        printf("Desktop    : could not create the tooltip\n");
        return 1;
    }
    gx_show(tooltip, false);
    tip_visible = false;

    control = gx_open("Control", CC_W, CC_H);
    if (control == NULL) {
        printf("Desktop    : could not create the Control Centre\n");
        return 1;
    }
    gx_move(control, screen_width - CC_W - DS_CC_MARGIN,
            MENUBAR_H + DS_CC_MARGIN);
    gx_show(control, false);
    control_open = false;

    printf("Desktop    : user-space shell pid %d on a %dx%d screen\n", getpid(),
           gx_screen_width(), gx_screen_height());
    printf("Desktop    : menubar at (0,0) %dx%d, File/Edit/View/Window\n",
           screen_width, MENUBAR_H);
    printf("Desktop    : dock at (%d,%d) %dx%d, %d applications\n", dock_x,
           dock_y, dock_width, DOCK_H, APP_COUNT);
    for (int32_t index = 0; index < slot_count; index++) {
        if (slots[index].kind != DOCK_APP) {
            continue;
        }
        printf("Desktop    : tile %d '%s' at (%d,%d) %dx%d\n", slots[index].app,
               apps[slots[index].app].title, dock_x + slots[index].x,
               dock_y + (DOCK_H - ITEM) / 2, ITEM, ITEM);
    }
    printf("Desktop    : launcher at (%d,%d) %dx%d\n", launcher->x,
           launcher->y, LAUNCHER_W,
           LAUNCHER_HEAD + APP_COUNT * ROW_H + LAUNCHER_FOOT);

    draw_menubar();
    draw_dock();
    for (int32_t index = 1; index < MENU_COUNT; index++) {
        printf("Desktop    : menubar menu '%s' at (%d,%d) %dx%d\n",
               menus[index].title, menubar_menu_rect[index].x,
               menubar_menu_rect[index].y, menubar_menu_rect[index].w,
               menubar_menu_rect[index].h);
    }
    printf("Desktop    : menubar control centre at (%d,%d) %dx%d\n",
           menubar_cc_rect.x, menubar_cc_rect.y, menubar_cc_rect.w,
           menubar_cc_rect.h);

    for (;;) {
        struct gx_event event;
        while (gx_poll(menubar, &event) > 0) {
            handle_menubar_event(&event);
        }
        while (gx_poll(dock, &event) > 0) {
            handle_dock_event(&event);
        }
        while (gx_poll(launcher, &event) > 0) {
            handle_launcher_event(&event);
        }
        if (control != NULL) {
            while (gx_poll(control, &event) > 0) {
                handle_control_event(&event);
            }
        }
        if (menu_window != NULL) {
            while (gx_poll(menu_window, &event) > 0) {
                handle_menu_event(&event);
            }
        }

        struct gx_event background;
        while (gx_background_poll(&background) > 0) {
            if (background.type == ECHOS_GFX_EV_BUTTON && background.pressed) {
                close_launcher();
                close_menu();
                close_control();
            }
        }

        uint32_t pid = 0;
        char title[48];
        if (gx_active_poll(&pid, title, sizeof(title)) > 0) {
            active_pid = pid;
            copy_text(active_title, sizeof(active_title), title);
            printf("Desktop    : active app '%s' pid %u\n", active_title,
                   active_pid);
            draw_menubar();
        }

        if (launcher_open && launcher_reveal < DS_ANIM_FRAMES) {
            launcher_reveal++;
            draw_launcher();
        }
        if (control_open && control_reveal < DS_ANIM_FRAMES) {
            control_reveal++;
            draw_control();
        } else if (control_open && control_settle < 2) {
            /* The compositor reads the surface while the shell draws it: the
             * last frame of the reveal can be composed halfway through. Two
             * presents of the finished, untouched surface make the final
             * composition complete before the panel is left alone. */
            control_settle++;
            gx_present(control);
        }

        if (toast_deadline != 0 && getticks() >= toast_deadline) {
            toast_deadline = 0;
            gx_close(toast);
            toast = NULL;
            printf("Desktop    : notification dismissed\n");
        }

        char clock[8];
        format_uptime(clock, sizeof(clock));
        uint32_t stamp = (uint32_t)(clock[0] << 24) | ((uint32_t)clock[1] << 16) |
                         ((uint32_t)clock[3] << 8) | (uint32_t)clock[4];
        if (stamp != last_clock) {
            last_clock = stamp;
            draw_menubar();
        }

        if (++ticks_since_reap >= 40) {
            ticks_since_reap = 0;
            reap();
            if (toast_deadline != 0) {
                draw_toast();
            }
        }

        sleep_ms(5);
    }
}
