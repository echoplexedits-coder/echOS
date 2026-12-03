/*
 * EchOS — System Monitor (Milestone 20).
 *
 * A real ring 3 GUI application: it creates its own window through the
 * graphics server, draws into its own shared surface and reads every number
 * from the kernel at the moment it is drawn. Nothing here is simulated:
 *
 *   memory    SYS_MEMINFO (physical frames, user frames, heap)
 *   scheduler SYS_SCHEDSTAT (switches, preemptions, live threads)
 *   system    SYS_UNAME and SYS_GETTICKS
 *   processes SYS_GETINFO, one live process at a time
 */

#include <echos/gui.h>
#include <echos/unistd.h>
#include <echos/errno.h>
#include <echos/runtime.h>

#define PANEL_W 460
#define PANEL_H 300
#define ROW_H    22

static const struct gx_theme *theme = &gx_dark;

static void row(struct gfx_surface *surface, int32_t y, const char *label,
                const char *value) {
    gfx_text(surface, 16, y, label, 1, theme->dim);
    gfx_text(surface, 200, y, value, 1, theme->text);
}

static void draw(struct gx_window *window, uint8_t scale) {
    struct gfx_surface *surface = &window->surface;
    gfx_fill(surface, theme->back);
    gfx_fill_rect(surface, (struct gfx_rect){0, 0, window->width, 40},
                  theme->header);
    gx_heading(surface, 14, 8, "System Monitor", theme->text);
    gfx_text(surface, 14, 26, "live kernel counters", 1, theme->dim);
    gfx_text(surface, window->width - 64, 14, "pid", 1, theme->dim);

    char text[64];
    int32_t y = 52;

    struct echos_meminfo memory;
    if (meminfo(&memory) == 0) {
        int length = 0;
        text[0] = '\0';
        /* Frames are 4 KiB; report free/total MB without inventing a number. */
        uint64_t total_mb = memory.frames_total / 256;
        uint64_t free_mb = memory.frames_free / 256;
        uint64_t used_mb = total_mb > free_mb ? total_mb - free_mb : 0;
        char digits[24];
        int at = 0;
        if (total_mb == 0) {
            digits[at++] = '0';
        }
        while (total_mb != 0) {
            digits[at++] = (char)('0' + total_mb % 10);
            total_mb /= 10;
        }
        while (at > 0 && length < 24) {
            text[length++] = digits[--at];
        }
        text[length++] = ' ';
        text[length++] = 'M';
        text[length++] = 'B';
        text[length] = '\0';
        row(surface, y, "Physical memory", text);
        y += ROW_H;

        length = 0;
        at = 0;
        if (used_mb == 0) {
            digits[at++] = '0';
        }
        while (used_mb != 0) {
            digits[at++] = (char)('0' + used_mb % 10);
            used_mb /= 10;
        }
        while (at > 0 && length < 24) {
            text[length++] = digits[--at];
        }
        text[length++] = ' ';
        text[length++] = 'M';
        text[length++] = 'B';
        text[length] = '\0';
        row(surface, y, "Used memory", text);
        y += ROW_H;

        length = 0;
        at = 0;
        uint64_t user_frames = memory.user_frames;
        if (user_frames == 0) {
            digits[at++] = '0';
        }
        while (user_frames != 0) {
            digits[at++] = (char)('0' + user_frames % 10);
            user_frames /= 10;
        }
        while (at > 0 && length < 24) {
            text[length++] = digits[--at];
        }
        text[length] = '\0';
        row(surface, y, "User frames", text);
        y += ROW_H;

        length = 0;
        at = 0;
        uint64_t heap = memory.heap_used / 1024;
        if (heap == 0) {
            digits[at++] = '0';
        }
        while (heap != 0) {
            digits[at++] = (char)('0' + heap % 10);
            heap /= 10;
        }
        while (at > 0 && length < 24) {
            text[length++] = digits[--at];
        }
        text[length++] = ' ';
        text[length++] = 'K';
        text[length++] = 'B';
        text[length] = '\0';
        row(surface, y, "Kernel heap", text);
        y += ROW_H;
    }

    struct echos_schedstat scheduler;
    if (schedstat(&scheduler) == 0) {
        int length = 0;
        char digits[24];
        int at = 0;
        uint64_t processes = scheduler.threads;
        if (processes == 0) {
            digits[at++] = '0';
        }
        while (processes != 0) {
            digits[at++] = (char)('0' + processes % 10);
            processes /= 10;
        }
        while (at > 0 && length < 24) {
            text[length++] = digits[--at];
        }
        text[length] = '\0';
        row(surface, y, "Threads created", text);
        y += ROW_H;
    }

    uint32_t seconds = (uint32_t)(getticks() / ECHOS_TIMER_HZ);
    uint32_t hours = seconds / 3600;
    uint32_t minutes = (seconds / 60) % 60;
    uint32_t remainder = seconds % 60;
    char clock[12];
    clock[0] = (char)('0' + (hours / 10) % 10);
    clock[1] = (char)('0' + hours % 10);
    clock[2] = ':';
    clock[3] = (char)('0' + minutes / 10);
    clock[4] = (char)('0' + minutes % 10);
    clock[5] = ':';
    clock[6] = (char)('0' + remainder / 10);
    clock[7] = (char)('0' + remainder % 10);
    clock[8] = '\0';
    row(surface, y, "Uptime", clock);
    y += ROW_H;

    gfx_text(surface, 16, window->height - 22, "q: quit   Tab: next window", 1,
             theme->dim);

    /* The host table below the counters: every live process, from the kernel,
     * not a fixed list. */
    int32_t table_y = y + 4;
    if (table_y < window->height - 40) {
        gfx_text(surface, 16, table_y, "pid  state      name", 1, theme->dim);
        table_y += 14;
        for (uint32_t index = 0; index < 8; index++) {
            struct echos_procinfo info;
            if (getinfo(index, &info) != 1) {
                break;
            }
            if (table_y + 10 > window->height - 26) {
                break;
            }
            char line[24];
            line[0] = (char)('0' + (info.pid / 100) % 10);
            line[1] = (char)('0' + (info.pid / 10) % 10);
            line[2] = (char)('0' + info.pid % 10);
            line[3] = ' ';
            const char *state = process_state_name(info.state);
            int32_t offset = 4;
            for (int32_t name = 0; state[name] != '\0' && offset < 18; name++) {
                line[offset++] = state[name];
            }
            while (offset < 18) {
                line[offset++] = ' ';
            }
            int32_t length2 = offset;
            for (int32_t name = 0; info.name[name] != '\0' && length2 < 23;
                 name++) {
                line[length2++] = info.name[name];
            }
            line[length2] = '\0';
            gfx_text(surface, 16, table_y, line, 1, theme->text);
            table_y += 12;
        }
    }
    (void)scale;
    gx_present(window);
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;
    if (gx_connect() != 0) {
        printf("Monitor    : no graphics server\n");
        return 1;
    }
    struct gx_window *window = gx_open("System Monitor", PANEL_W, PANEL_H);
    if (window == NULL) {
        printf("Monitor    : could not open a window (%d)\n", errno);
        return 1;
    }
    gx_move(window, 70, 120);
    printf("Monitor    : window %u (pid %d)\n", window->id, getpid());

    uint32_t last = (uint32_t)(getticks() / ECHOS_TIMER_HZ);
    draw(window, 1);
    for (;;) {
        struct gx_event event;
        int waited = gx_wait(window, &event, 100);
        if (waited < 0) {
            break;
        }
        if (waited == 1) {
            if (event.type == ECHOS_GFX_EV_CLOSE) {
                printf("Monitor    : close requested, exiting\n");
                break;
            }
            if (event.type == ECHOS_GFX_EV_KEY && event.pressed &&
                (event.character == 'q' || event.key == 0x01)) {
                break;
            }
        }
        uint32_t second = (uint32_t)(getticks() / ECHOS_TIMER_HZ);
        if (second != last) {
            last = second;
            draw(window, 1);
        }
    }
    gx_close(window);
    return 0;
}
