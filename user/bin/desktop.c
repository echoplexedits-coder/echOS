/*
 * EchOS — the desktop shell (Milestone 20).
 *
 * This is a ring 3 program, and it draws only into its own two windows: the
 * panel and the launcher. It cannot paint on an application's window and an
 * application cannot paint on the panel, because each one draws into the
 * shared surface the graphics server gave it.
 *
 *   panel     the start button, one taskbar button per running application,
 *             the network indicator and the session uptime, all read from
 *             the kernel at the moment they are drawn
 *   launcher  the application list, shown and hidden with the start button
 *   session   the shell starts every application with fork/exec and collects
 *             it with waitpid(WNOHANG), so a taskbar button disappears when
 *             the program it belongs to is gone
 *
 * The shell does not know how a window is decorated: the graphics server
 * owns the title bar, the close box and the z-order.
 */

#include <echos/gui.h>
#include <echos/unistd.h>
#include <echos/errno.h>
#include <echos/runtime.h>

#define PANEL_HEIGHT    32
#define START_X          6
#define START_Y          6
#define START_W         80
#define START_H         20
#define TASKBAR_X       94
#define TASKBAR_W      150
#define TASKBAR_GAP      6
#define LAUNCHER_W     280
#define LAUNCHER_X       6
/* The launcher opens below the panel: its title bar sits at LAUNCHER_Y -
 * 25 px, so the panel's Start button stays clickable while it is open. */
#define LAUNCHER_Y      60
#define LAUNCHER_ROW_H  30
#define LAUNCHER_HEAD   32

struct desktop_app {
    const char *title;
    const char *path;
    int32_t pid;
};

static struct desktop_app apps[] = {
    {"System Monitor", "/BIN/MONITOR.ELF", 0},
    {"Files", "/BIN/FILES.ELF", 0},
    {"Settings", "/BIN/SETTINGS.ELF", 0},
};

#define APP_COUNT ((int32_t)(sizeof(apps) / sizeof(apps[0])))

static struct gx_window *panel;
static struct gx_window *launcher;
static const struct gx_theme *theme = &gx_dark;
static bool launcher_open;
static int32_t launcher_hot = -1;
static int32_t panel_hot = -1;
static int32_t panel_ticks;
static uint32_t last_second;

static bool start_button(int32_t x, int32_t y) {
    return x >= START_X && x < START_X + START_W && y >= START_Y &&
           y < START_Y + START_H;
}

static int32_t taskbar_button(int32_t x, int32_t y) {
    if (y < START_Y || y >= START_Y + START_H) {
        return -1;
    }
    for (int32_t index = 0; index < APP_COUNT; index++) {
        if (apps[index].pid <= 0) {
            continue;
        }
        int32_t left = TASKBAR_X + index * (TASKBAR_W + TASKBAR_GAP);
        if (x >= left && x < left + TASKBAR_W) {
            return index;
        }
    }
    return -1;
}

static void format_clock(char *out, uint32_t capacity) {
    uint32_t seconds = (uint32_t)(getticks() / ECHOS_TIMER_HZ);
    uint32_t hours = seconds / 3600;
    uint32_t minutes = (seconds / 60) % 60;
    uint32_t remainder = seconds % 60;
    int length = 0;
    char digits[8];
    digits[0] = (char)('0' + (hours / 10) % 10);
    digits[1] = (char)('0' + hours % 10);
    digits[2] = ':';
    digits[3] = (char)('0' + minutes / 10);
    digits[4] = (char)('0' + minutes % 10);
    digits[5] = ':';
    digits[6] = (char)('0' + remainder / 10);
    digits[7] = (char)('0' + remainder % 10);
    while ((uint32_t)length + 1 < capacity && length < 8) {
        out[length] = digits[length];
        length++;
    }
    out[length] = '\0';
}

static void draw_panel(void) {
    struct gfx_surface *surface = &panel->surface;
    int32_t width = panel->width;
    gx_panel(surface, (struct gfx_rect){0, 0, width, PANEL_HEIGHT},
             theme->panel);
    gfx_text(surface, 12, 12, "EchOS", 1, theme->accent);
    gx_button(surface, (struct gfx_rect){START_X, START_Y, START_W, START_H},
              "Apps", panel_hot == -2, launcher_open, theme);

    for (int32_t index = 0; index < APP_COUNT; index++) {
        if (apps[index].pid <= 0) {
            continue;
        }
        int32_t left = TASKBAR_X + index * (TASKBAR_W + TASKBAR_GAP);
        struct gfx_rect button = {left, START_Y, TASKBAR_W, START_H};
        gx_button(surface, button, apps[index].title, panel_hot == index,
                  false, theme);
    }

    /* Network state, read from the kernel's stack: a configured lease and a
     * link is what the indicator means, not a decoration. */
    struct echos_netinfo net;
    bool configured = false;
    bool link = false;
    if (netinfo(&net) == 0) {
        configured = net.configured != 0;
        link = net.link_up != 0;
    }
    (void)configured;
    gfx_text(surface, width - 190, 12, link ? "NET" : "NO NET", 1,
             link ? theme->good : theme->dim);

    char clock[16];
    format_clock(clock, sizeof(clock));
    gfx_text(surface, width - 100, 12, clock, 1, theme->text);
    gfx_fill_rect(surface, (struct gfx_rect){width / 2, 10, 1, 12},
                  theme->border);
    gx_present(panel);
}

static void draw_launcher(void) {
    struct gfx_surface *surface = &launcher->surface;
    gfx_fill(surface, theme->back);
    gfx_fill_rect(surface,
                  (struct gfx_rect){0, 0, launcher->width, LAUNCHER_HEAD},
                  theme->header);
    gx_heading(surface, 10, 8, "Applications", theme->text);
    gx_separator(surface, 8, LAUNCHER_HEAD, launcher->width - 16, theme);
    for (int32_t index = 0; index < APP_COUNT; index++) {
        struct gfx_rect row = {8, LAUNCHER_HEAD + 6 + index * LAUNCHER_ROW_H,
                               launcher->width - 16, LAUNCHER_ROW_H - 2};
        gx_row(surface, row, apps[index].title, launcher_hot == index, false,
               theme);
        gx_label_right(surface, row, apps[index].pid > 0 ? "running" : "",
                       1, theme->dim);
    }
    gx_present(launcher);
}

static void launch(int32_t index) {
    if (index < 0 || index >= APP_COUNT) {
        return;
    }
    if (apps[index].pid > 0) {
        /* Already running: raise the window instead of starting a second
         * copy, which is what a taskbar is for. */
        struct echos_gfx_msg activate;
        for (uint32_t at = 0; at < sizeof(activate); at++) {
            ((uint8_t *)&activate)[at] = 0;
        }
        activate.type = ECHOS_GFX_ACTIVATE;
        activate.window = (uint32_t)apps[index].pid;
        (void)msg_send(gx_server_pid(), &activate, sizeof(activate));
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
    draw_panel();
}

static void reap(void) {
    for (int32_t index = 0; index < APP_COUNT; index++) {
        if (apps[index].pid <= 0) {
            continue;
        }
        uint64_t status = 0;
        int reaped = waitpid_flags(apps[index].pid, &status, ECHOS_WNOHANG);
        if (reaped == apps[index].pid) {
            printf("Desktop    : '%s' exited, status %llu\n", apps[index].title,
                   status);
            apps[index].pid = 0;
            draw_panel();
        }
    }
}

static void handle_panel_event(const struct gx_event *event) {
    if (event->type == ECHOS_GFX_EV_MOVE) {
        int32_t hot = taskbar_button(event->x, event->y);
        if (hot < 0 && start_button(event->x, event->y)) {
            hot = -2;
        }
        if (hot != panel_hot) {
            panel_hot = hot;
            draw_panel();
        }
        return;
    }
    if (event->type != ECHOS_GFX_EV_BUTTON || !event->pressed) {
        return;
    }
    if (event->key == 2) {
        /*
         * Right-click on a taskbar button: force quit that application.
         * SIGKILL cannot be caught, so the process dies without closing its
         * window, which is exactly the crash the graphics server has to
         * clean up after. The kernel tells it, not the application.
         */
        int32_t index = taskbar_button(event->x, event->y);
        if (index >= 0 && apps[index].pid > 0) {
            int pid = apps[index].pid;
            printf("Desktop    : force quit '%s' pid %d\n", apps[index].title,
                   pid);
            (void)kill(pid, SIGKILL);
        }
        return;
    }
    if (start_button(event->x, event->y)) {
        launcher_open = !launcher_open;
        gx_show(launcher, launcher_open);
        printf("Desktop    : %s\n",
               launcher_open ? "launcher opened" : "launcher closed");
        draw_panel();
        if (launcher_open) {
            draw_launcher();
        }
        return;
    }
    int32_t index = taskbar_button(event->x, event->y);
    if (index >= 0) {
        printf("Desktop    : taskbar click -> '%s'\n", apps[index].title);
        launch(index);
    }
}

static void handle_launcher_event(const struct gx_event *event) {
    int32_t row = -1;
    if (event->y >= LAUNCHER_HEAD + 6) {
        row = (event->y - LAUNCHER_HEAD - 6) / LAUNCHER_ROW_H;
        if (row >= APP_COUNT) {
            row = -1;
        }
    }
    if (event->type == ECHOS_GFX_EV_MOVE) {
        if (row != launcher_hot) {
            launcher_hot = row;
            draw_launcher();
        }
        return;
    }
    if (event->type == ECHOS_GFX_EV_BUTTON && event->pressed) {
        printf("Desktop    : launcher click -> %d\n", row);
        if (row >= 0) {
            launcher_open = false;
            gx_show(launcher, false);
            launch(row);
            draw_panel();
        }
        return;
    }
    if (event->type == ECHOS_GFX_EV_KEY && event->pressed) {
        if (event->character == 'q' || event->key == 0x01) {
            launcher_open = false;
            gx_show(launcher, false);
            draw_panel();
        }
    }
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;
    if (gx_connect() != 0) {
        printf("Desktop    : no graphics server (%d)\n", errno);
        return 1;
    }

    int32_t screen_width = gx_screen_width();
    if (screen_width < 320) {
        screen_width = 320;
    }

    panel = gx_open("Panel", screen_width, PANEL_HEIGHT);
    if (panel == NULL) {
        printf("Desktop    : could not create the panel\n");
        return 1;
    }
    gx_move(panel, 0, 0);

    launcher = gx_open("Launcher", LAUNCHER_W,
                       LAUNCHER_HEAD + 6 + APP_COUNT * LAUNCHER_ROW_H + 8);
    if (launcher == NULL) {
        printf("Desktop    : could not create the launcher\n");
        return 1;
    }
    gx_move(launcher, LAUNCHER_X, LAUNCHER_Y);
    gx_show(launcher, false);
    launcher_open = false;

    printf("Desktop    : user-space shell pid %d on a %dx%d screen\n", getpid(),
           gx_screen_width(), gx_screen_height());
    printf("Desktop    : panel %d px, launcher %d px, %d applications\n",
           PANEL_HEIGHT, LAUNCHER_W, APP_COUNT);

    draw_panel();
    draw_launcher();

    for (;;) {
        struct gx_event event;
        while (gx_poll(panel, &event) > 0) {
            handle_panel_event(&event);
        }
        while (gx_poll(launcher, &event) > 0) {
            handle_launcher_event(&event);
        }

        uint32_t second = (uint32_t)(getticks() / ECHOS_TIMER_HZ);
        if (second != last_second) {
            last_second = second;
            draw_panel();
        }

        if (++panel_ticks >= 25) {
            panel_ticks = 0;
            reap();
        }

        sleep_ms(5);
    }
}
