/*
 * EchOS — the desktop shell (Design edition).
 *
 * This is a ring 3 program, and it draws only into its own windows: the
 * floating dock, the launcher and the notification card. It cannot paint on
 * an application's window and an application cannot paint on the dock,
 * because each one draws into the shared surface the graphics server gave it.
 *
 *   dock       a floating, centred bar: the EchOS launcher button, one tile
 *              per application with a running indicator, the network state
 *              and the session clock, all read from the kernel at the
 *              moment they are drawn
 *   launcher   a floating panel above the dock with a search field, one row
 *              per installed application, keyboard navigation and a fade-in
 *   toast      a notification card for a launch, an exit or a force quit
 *   session    the shell starts every application with fork/exec and collects
 *              it with waitpid(WNOHANG), so a tile's indicator disappears
 *              when the program it belongs to is gone
 *
 * A click on the wallpaper is delivered by the graphics server as a
 * background event (window 0); that is what closes the launcher, so the
 * shell does not need to cover the screen with a window of its own.
 *
 * The shell does not know how a window is decorated: the graphics server
 * owns the rounded frame, the title bar, the controls and the z-order.
 * Minimising is a server action, and clicking a tile here sends the
 * server's activate message, which restores the window too.
 */

#include <echos/gui.h>
#include <echos/unistd.h>
#include <echos/errno.h>
#include <echos/runtime.h>

#define DOCK_H        DS_DOCK_HEIGHT
#define ITEM          DS_DOCK_ITEM
#define GAP           DS_DOCK_GAP
#define PAD           DS_DOCK_PAD
#define MARGIN        DS_DOCK_MARGIN
#define SEPARATOR     1
#define NET_DOT       16
#define CLOCK_CHIP    56
#define LAUNCHER_W    DS_LAUNCHER_W
#define LAUNCHER_HEAD DS_LAUNCHER_HEAD
#define LAUNCHER_ROW  DS_LAUNCHER_ROW
#define LAUNCHER_FOOT 34
#define SEARCH_H      36
#define SEARCH_MAX    14
#define TOAST_MS      DS_TOAST_MS

enum dock_kind {
    DOCK_LOGO = 0,
    DOCK_SEPARATOR,
    DOCK_APP,
    DOCK_NET,
    DOCK_CLOCK,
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
    {"System Monitor", "/BIN/MONITOR.ELF", GX_ICON_ACTIVITY, 0},
    {"Files", "/BIN/FILES.ELF", GX_ICON_FOLDER, 0},
    {"Settings", "/BIN/SETTINGS.ELF", GX_ICON_GEAR, 0},
};

#define APP_COUNT ((int32_t)(sizeof(apps) / sizeof(apps[0])))

static struct gx_window *dock;
static struct gx_window *launcher;
static struct gx_window *toast;
static const struct gx_theme *theme = &gx_dark;
static struct gx_prefs prefs;
static bool launcher_open;
static int32_t launcher_hot = -1;
static int32_t dock_hot = -1;
static int32_t dock_selected;
static bool dock_click_was_right;
static uint32_t ticks_since_reap;
static uint32_t last_clock;
static int32_t dock_x;
static int32_t dock_y;
static int32_t dock_width;
static struct dock_slot slots[16];
static int32_t slot_count;
static char search[SEARCH_MAX + 1];
static int32_t search_length;
static int32_t selected_row;
static int32_t launcher_reveal;
static char toast_title[48];
static char toast_body[64];
static enum gx_icon_kind toast_icon;
static uint64_t toast_deadline;

static void draw_dock(void);
static void draw_launcher(void);
static void draw_toast(void);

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

static void format_clock(char *out, uint32_t capacity) {
    uint32_t seconds = (uint32_t)(getticks() / ECHOS_TIMER_HZ);
    uint32_t hours = (seconds / 3600) % 24;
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

/* ---- notifications ------------------------------------------------------ */

/*
 * A notification is its own short-lived window: it is created already
 * carrying its text, drawn and then shown, and destroyed when it expires.
 * Creating it per notification (rather than hiding and reusing one) is what
 * makes the text the composited pixels: a window that was hidden before
 * it ever drew is shown with the surface it had at that moment.
 */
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
            DS_TOAST_MARGIN);
    toast_deadline = getticks() + (uint64_t)TOAST_MS * ECHOS_TIMER_HZ / 1000;
    printf("Desktop    : notification '%s' (%s)\n", toast_title, toast_body);
    draw_toast();
    gx_show(toast, true);
    gx_raise(toast);
}

/* ---- dock layout -------------------------------------------------------- */

static void layout_dock(void) {
    slot_count = 0;
    int32_t x = PAD;
    slots[slot_count++] = (struct dock_slot){DOCK_LOGO, x, ITEM, -1};
    x += ITEM + GAP + 4;
    slots[slot_count++] = (struct dock_slot){DOCK_SEPARATOR, x, SEPARATOR, -1};
    x += SEPARATOR + GAP + 4;
    for (int32_t index = 0; index < APP_COUNT; index++) {
        slots[slot_count++] = (struct dock_slot){DOCK_APP, x, ITEM, index};
        x += ITEM + GAP;
    }
    x += 2;
    slots[slot_count++] = (struct dock_slot){DOCK_SEPARATOR, x, SEPARATOR, -1};
    x += SEPARATOR + GAP + 6;
    slots[slot_count++] = (struct dock_slot){DOCK_NET, x, NET_DOT, -1};
    x += NET_DOT + GAP + 6;
    slots[slot_count++] = (struct dock_slot){DOCK_CLOCK, x, CLOCK_CHIP, -1};
    x += CLOCK_CHIP + PAD;
    dock_width = x;
}

static const struct dock_slot *dock_at(int32_t x) {
    for (int32_t index = 0; index < slot_count; index++) {
        if (x >= slots[index].x &&
            x < slots[index].x + slots[index].width) {
            return &slots[index];
        }
    }
    return NULL;
}

/* ---- drawing: the dock -------------------------------------------------- */

static void draw_dock(void) {
    struct gfx_surface *surface = &dock->surface;
    int32_t width = dock->width;
    int32_t height = dock->height;

    gx_wallpaper_under(dock, gx_screen_width(), gx_screen_height());
    gx_shadow(surface, (struct gfx_rect){6, 2, width - 12, height - 8}, 16, 6,
              120);
    gx_round_alpha(surface, (struct gfx_rect){0, 0, width, height},
                   DS_RADIUS_PANEL, DS_FLOATING, 238);
    gx_round_outline(surface, (struct gfx_rect){0, 0, width, height},
                     DS_RADIUS_PANEL, 0x2C4260u);

    for (int32_t index = 0; index < slot_count; index++) {
        const struct dock_slot *slot = &slots[index];
        struct gfx_rect area = {slot->x, (height - ITEM) / 2, slot->width,
                                ITEM};
        if (slot->kind == DOCK_SEPARATOR) {
            gfx_fill_rect(surface,
                          (struct gfx_rect){slot->x,
                                            (height - 26) / 2, 1, 26},
                          theme->border);
            continue;
        }
        if (slot->kind == DOCK_LOGO) {
            if (dock_hot == index) {
                gx_round(surface, area, 11, theme->hot);
            }
            gx_icon(surface, slot->x + 10, (height - 24) / 2, 24,
                    GX_ICON_LEAF, theme->accent_bright);
            continue;
        }
        if (slot->kind == DOCK_APP) {
            bool running = apps[slot->app].pid > 0;
            if (dock_hot == index) {
                gx_round(surface, area, 11, theme->hot);
            }
            gx_icon(surface, slot->x + 12, (height - 22) / 2, 22,
                    apps[slot->app].icon,
                    running ? theme->accent_bright : theme->dim);
            if (running) {
                gfx_fill_rect(surface,
                              (struct gfx_rect){slot->x + ITEM / 2 - 2,
                                                height - 8, 4, 2},
                              theme->cyan);
            }
            continue;
        }
        if (slot->kind == DOCK_NET) {
            struct echos_netinfo net;
            bool link = false;
            if (netinfo(&net) == 0) {
                link = net.link_up != 0;
            }
            gx_status_dot(surface, slot->x + NET_DOT / 2, height / 2, 4,
                          link ? theme->good : theme->dim);
            continue;
        }
        if (slot->kind == DOCK_CLOCK) {
            char clock[8];
            format_clock(clock, sizeof(clock));
            gfx_text(surface, slot->x + (CLOCK_CHIP - text_length(clock) * 8) / 2,
                     (height - 16) / 2 + 3, clock, 1, theme->text);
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
            if (left >= 'A' && left <= 'Z') {
                left = (char)(left - 'A' + 'a');
            }
            if (left != search[index] || left == '\0') {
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

static void draw_launcher(void) {
    struct gfx_surface *surface = &launcher->surface;
    int32_t width = launcher->width;
    int32_t height = launcher->height;

    gx_wallpaper_under(launcher, gx_screen_width(), gx_screen_height());
    uint8_t reveal = (uint8_t)(255 * launcher_reveal / DS_ANIM_FRAMES);
    gx_shadow(surface, (struct gfx_rect){8, 4, width - 16, height - 10}, 16, 8,
              110);
    gx_round_alpha(surface, (struct gfx_rect){0, 0, width, height},
                   DS_RADIUS_PANEL, DS_FLOATING, reveal);
    gx_round_outline(surface, (struct gfx_rect){0, 0, width, height},
                     DS_RADIUS_PANEL, 0x2C4260u);

    gfx_text_tracked(surface, 20, 18, "APPLICATIONS", 1, 2, theme->dim);
    gx_icon(surface, width - 40, 16, 16, GX_ICON_APPS, theme->accent_bright);

    gx_search_field(surface, (struct gfx_rect){16, LAUNCHER_HEAD - 12,
                                              width - 32, SEARCH_H},
                    search, true, theme);

    int32_t rows = visible_rows();
    int32_t y = LAUNCHER_HEAD + SEARCH_H - 2;
    for (int32_t row = 0; row < rows; row++) {
        int32_t app = row_app(row);
        if (app < 0) {
            continue;
        }
        struct gfx_rect area = {12, y, width - 24, LAUNCHER_ROW - 4};
        gx_list_row(surface, area, apps[app].icon, apps[app].title,
                    apps[app].pid > 0 ? "running" : "", row == selected_row,
                    row == launcher_hot, theme);
        y += LAUNCHER_ROW;
    }
    if (rows == 0) {
        gfx_text(surface, 20, LAUNCHER_HEAD + SEARCH_H + 4,
                 "No application matches that name", 1, theme->bad);
    }

    gfx_fill_rect(surface,
                  (struct gfx_rect){16, height - LAUNCHER_FOOT + 2,
                                    width - 32, 1},
                  theme->border);
    gfx_text(surface, 20, height - 22, "Enter launch   Esc close   Type to search",
             1, theme->dim);
    gx_present(launcher);
}

static void open_launcher(void) {
    launcher_open = true;
    launcher_hot = -1;
    selected_row = 0;
    launcher_reveal = 0;
    search_length = 0;
    search[0] = '\0';
    gx_show(launcher, true);
    printf("Desktop    : launcher opened\n");
}

static void close_launcher(void) {
    if (!launcher_open) {
        return;
    }
    launcher_open = false;
    gx_show(launcher, false);
    printf("Desktop    : launcher closed\n");
    draw_dock();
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
    gx_raise(dock);
}

static void launch(int32_t index) {
    if (index < 0 || index >= APP_COUNT) {
        return;
    }
    if (apps[index].pid > 0) {
        /* Already running: raise and restore the window instead of starting
         * a second copy, which is what a dock is for. */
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
    printf("Desktop    : started '%s' pid %d\n", apps[index].title, child);
    notify(apps[index].icon, apps[index].title, "started");
    draw_dock();
}

static void force_quit(int32_t index) {
    if (index < 0 || index >= APP_COUNT || apps[index].pid <= 0) {
        return;
    }
    int pid = apps[index].pid;
    printf("Desktop    : force quit '%s' pid %d\n", apps[index].title, pid);
    (void)kill(pid, SIGKILL);
    notify(GX_ICON_POWER, apps[index].title, "was force quit");
}

static void reap(void) {
    for (int32_t index = 0; index < APP_COUNT; index++) {
        if (apps[index].pid <= 0) {
            continue;
        }
        uint64_t status = 0;
        int reaped = waitpid_flags(apps[index].pid, &status, ECHOS_WNOHANG);
        if (reaped == apps[index].pid) {
            char body[48];
            int at = 0;
            const char *prefix = "exited, status ";
            for (int32_t ch = 0; prefix[ch] != '\0' && at < 34; ch++) {
                body[at++] = prefix[ch];
            }
            uint64_t value = ECHOS_WEXITED(status) ? (uint64_t)ECHOS_WEXITSTATUS(status)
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
            while (digits_at > 0 && at < 50) {
                body[at++] = digits[--digits_at];
            }
            body[at] = '\0';
            printf("Desktop    : '%s' %s\n", apps[index].title, body);
            notify(apps[index].icon, apps[index].title, body);
            apps[index].pid = 0;
            draw_dock();
        }
    }
}

/* ---- input -------------------------------------------------------------- */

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
        }
        return;
    }
    if (event->type != ECHOS_GFX_EV_BUTTON || !event->pressed) {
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
            open_launcher();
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
    (void)dock_selected;
    (void)dock_click_was_right;
}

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
        if (event->y >= LAUNCHER_HEAD + SEARCH_H - 2) {
            int32_t row = (event->y - (LAUNCHER_HEAD + SEARCH_H - 2)) /
                          LAUNCHER_ROW;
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
        if (event->y >= LAUNCHER_HEAD - 12 &&
            event->y < LAUNCHER_HEAD - 12 + SEARCH_H) {
            /* A click in the search field keeps the caret there. */
            return;
        }
        int32_t rows = visible_rows();
        int32_t row = -1;
        if (event->y >= LAUNCHER_HEAD + SEARCH_H - 2) {
            row = (event->y - (LAUNCHER_HEAD + SEARCH_H - 2)) /
                  LAUNCHER_ROW;
        }
        if (row >= 0 && row < rows) {
            int32_t app = row_app(row);
            close_launcher();
            launch(app);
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
            close_launcher();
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
    if (character >= 32 && character < 127 && character != ' ') {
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
            draw_launcher();
        }
    } else if (character == ' ') {
        if (search_length < SEARCH_MAX) {
            search[search_length++] = ' ';
            search[search_length] = '\0';
            draw_launcher();
        }
    }
}

static void draw_toast(void) {
    if (toast == NULL) {
        return;
    }
    struct gfx_surface *surface = &toast->surface;
    gx_wallpaper_under(toast, gx_screen_width(), gx_screen_height());
    gx_notification(surface, (struct gfx_rect){0, 0, toast->width,
                                              toast->height},
                    toast_icon, toast_title, toast_body, theme);
    gx_present(toast);
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;
    if (gx_connect() != 0) {
        printf("Desktop    : no graphics server (%d)\n", errno);
        return 1;
    }

    /* One preferences file is shared by every EchOS program: the shell reads
     * it at startup, so the session comes up with the user's accent. */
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

    dock = gx_open("Dock", dock_width, DOCK_H);
    if (dock == NULL) {
        printf("Desktop    : could not create the dock\n");
        return 1;
    }
    gx_move(dock, dock_x, dock_y);

    int32_t launcher_height = LAUNCHER_HEAD + SEARCH_H - 2 +
                              APP_COUNT * LAUNCHER_ROW + LAUNCHER_FOOT;
    launcher = gx_open("Launcher", LAUNCHER_W, launcher_height);
    if (launcher == NULL) {
        printf("Desktop    : could not create the launcher\n");
        return 1;
    }
    gx_move(launcher, dock_x + (dock_width - LAUNCHER_W) / 2,
            dock_y - DS_LAUNCHER_GAP - launcher_height);
    gx_show(launcher, false);
    launcher_open = false;

    gx_raise(dock);

    printf("Desktop    : user-space shell pid %d on a %dx%d screen\n", getpid(),
           gx_screen_width(), gx_screen_height());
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
    printf("Desktop    : launcher at (%d,%d) %dx%d\n",
           dock_x + (dock_width - LAUNCHER_W) / 2,
           dock_y - DS_LAUNCHER_GAP - launcher_height, LAUNCHER_W,
           launcher_height);

    draw_dock();

    for (;;) {
        struct gx_event event;
        while (gx_poll(dock, &event) > 0) {
            handle_dock_event(&event);
        }
        while (gx_poll(launcher, &event) > 0) {
            handle_launcher_event(&event);
        }
        struct gx_event background;
        while (gx_background_poll(&background) > 0) {
            if (background.type == ECHOS_GFX_EV_BUTTON && background.pressed) {
                close_launcher();
            }
        }

        if (launcher_open && launcher_reveal < DS_ANIM_FRAMES) {
            launcher_reveal++;
            draw_launcher();
        }

        if (toast_deadline != 0 && getticks() >= toast_deadline) {
            toast_deadline = 0;
            gx_close(toast);
            toast = NULL;
            printf("Desktop    : notification dismissed\n");
        }

        char clock[8];
        format_clock(clock, sizeof(clock));
        uint32_t stamp = (uint32_t)(clock[0] << 24) | ((uint32_t)clock[1] << 16) |
                         ((uint32_t)clock[3] << 8) | (uint32_t)clock[4];
        if (stamp != last_clock) {
            last_clock = stamp;
            draw_dock();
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
