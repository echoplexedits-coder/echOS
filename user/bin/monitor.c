/*
 * EchOS — System Monitor (Design edition).
 *
 * A real ring 3 GUI application: it creates its own window through the
 * graphics server, draws into its own shared surface and reads every number
 * from the kernel at the moment it is drawn. Nothing here is simulated:
 *
 *   memory    SYS_MEMINFO (physical frames, user frames, heap)
 *   scheduler SYS_SCHEDSTAT (live threads)
 *   system    SYS_UNAME and SYS_GETTICKS
 *   processes SYS_GETINFO, one live process at a time
 *
 * The graph is a real history: one sample per second, kept in a ring and
 * drawn from the samples the program itself collected. Before there are
 * two samples the card says so instead of drawing a line that would be a
 * decoration pretending to be data.
 */

#include <echos/gui.h>
#include <echos/unistd.h>
#include <echos/errno.h>
#include <echos/runtime.h>

#define MONITOR_W 680
#define MONITOR_H 500
#define HEAD       56
#define HISTORY    60
#define CARD_ROW    84
#define CARD_H      96
#define TABLE_ROW   16

static const struct gx_theme *theme = &gx_dark;
static struct gx_prefs prefs;
static uint32_t history[HISTORY];
static uint32_t history_count;
static uint32_t history_max;
static uint32_t last_second;
static uint32_t samples;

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

static int32_t text_length_local(const char *text) {
    int32_t length = 0;
    while (text[length] != '\0') {
        length++;
    }
    return length;
}

static void append(char *out, uint32_t capacity, const char *text) {
    uint32_t at = 0;
    while (at < capacity && out[at] != '\0') {
        at++;
    }
    for (uint32_t index = 0; text[index] != '\0' && at + 1 < capacity;
         index++) {
        out[at++] = text[index];
    }
    out[at] = '\0';
}

static void append_number(char *out, uint32_t capacity, uint64_t value) {
    char digits[24];
    int32_t at = 0;
    if (value == 0) {
        digits[at++] = '0';
    }
    while (value != 0) {
        digits[at++] = (char)('0' + (int)(value % 10));
        value /= 10;
    }
    char text[26];
    int32_t length = 0;
    while (at > 0 && length < 24) {
        text[length++] = digits[--at];
    }
    text[length] = '\0';
    append(out, capacity, text);
}

static void sample(void) {
    struct echos_meminfo memory;
    uint32_t used_mb = 0;
    if (meminfo(&memory) == 0) {
        uint64_t total_mb = memory.frames_total / 256;
        uint64_t free_mb = memory.frames_free / 256;
        used_mb = (uint32_t)(total_mb > free_mb ? total_mb - free_mb : 0);
    }
    if (history_count == HISTORY) {
        for (uint32_t index = 1; index < HISTORY; index++) {
            history[index - 1] = history[index];
        }
        history[HISTORY - 1] = used_mb;
    } else {
        history[history_count++] = used_mb;
    }
    if (used_mb > history_max) {
        history_max = used_mb;
    }
    samples++;
}

static struct gfx_rect card_rect(int32_t index) {
    int32_t gap = 14;
    int32_t width = (MONITOR_W - 2 * 18 - 2 * gap) / 3;
    return (struct gfx_rect){18 + index * (width + gap), CARD_ROW, width,
                             CARD_H};
}

static void draw(struct gx_window *window) {
    struct gfx_surface *surface = &window->surface;
    gfx_fill(surface, theme->window);
    gfx_fill_rect(surface, (struct gfx_rect){0, 0, window->width, HEAD},
                  theme->header);
    gx_icon(surface, 18, 14, 26, GX_ICON_ACTIVITY, theme->accent_bright);
    gfx_text(surface, 54, 16, "System Monitor", 2, theme->text);
    gfx_text(surface, 54, 36, "live kernel counters", 1, theme->dim);

    char text[64];
    struct echos_meminfo memory;
    uint64_t total_mb = 0;
    uint64_t free_mb = 0;
    uint32_t used_permille = 0;
    if (meminfo(&memory) == 0) {
        total_mb = memory.frames_total / 256;
        free_mb = memory.frames_free / 256;
        uint64_t used_mb = total_mb > free_mb ? total_mb - free_mb : 0;
        if (total_mb != 0) {
            used_permille = (uint32_t)(used_mb * 1000 / total_mb);
        }
        text[0] = '\0';
        append_number(text, sizeof(text), used_mb);
        append(text, sizeof(text), "/");
        append_number(text, sizeof(text), total_mb);
        append(text, sizeof(text), " MB");
    } else {
        copy_text(text, sizeof(text), "unavailable");
    }
    gx_stat_card(surface, card_rect(0), "MEMORY IN USE", text, theme->accent,
                 used_permille, theme);

    uint64_t threads = 0;
    struct echos_schedstat scheduler;
    if (schedstat(&scheduler) == 0) {
        threads = scheduler.threads;
    }
    text[0] = '\0';
    append_number(text, sizeof(text), threads);
    gx_stat_card(surface, card_rect(1), "THREADS CREATED", text, theme->cyan,
                 1001, theme);

    uint32_t seconds = (uint32_t)(getticks() / ECHOS_TIMER_HZ);
    text[0] = '\0';
    append_number(text, sizeof(text), seconds / 3600);
    append(text, sizeof(text), ":");
    append_number(text, sizeof(text), (seconds / 60) % 60);
    append(text, sizeof(text), ":");
    append_number(text, sizeof(text), seconds % 60);
    gx_stat_card(surface, card_rect(2), "UPTIME", text, theme->violet, 1001,
                 theme);

    /* The graph: the real history of used memory, once a second. */
    struct gfx_rect graph = {18, CARD_ROW + CARD_H + 14, MONITOR_W - 36, 104};
    gx_card(surface, graph, theme);
    gfx_text_tracked(surface, graph.x + 18, graph.y + 14,
                     "MEMORY IN USE, ONE SAMPLE A SECOND", 1, 0, theme->dim);
    text[0] = '\0';
    append_number(text, sizeof(text), samples);
    append(text, sizeof(text), " samples");
    gfx_text(surface,
             graph.x + graph.w - 18 - 8 * (int32_t)text_length_local(text),
             graph.y + 14, text, 1, theme->dim);
    if (history_count < 2) {
        gfx_text(surface, graph.x + 18, graph.y + 46,
                 "collecting samples, the graph needs two", 1, theme->dim);
    } else {
        uint32_t maximum = history_max > 0 ? history_max : 1;
        gx_sparkline(surface,
                     (struct gfx_rect){graph.x + 18, graph.y + 34,
                                       graph.w - 36, graph.h - 52},
                     history, history_count, maximum, theme->accent, theme);
    }

    /* The process table: every live process, from the kernel. */
    struct gfx_rect table = {18, graph.y + graph.h + 14, MONITOR_W - 36,
                             MONITOR_H - (graph.y + graph.h + 14) - 34};
    gx_card(surface, table, theme);
    gfx_text_tracked(surface, table.x + 18, table.y + 14, "PROCESSES", 1, 0,
                     theme->dim);
    gfx_text(surface, table.x + 86, table.y + 14, "ppid", 1, theme->dim);
    gfx_text(surface, table.x + 150, table.y + 14, "state", 1, theme->dim);
    gfx_text(surface, table.x + 246, table.y + 14, "name", 1, theme->dim);
    int32_t y = table.y + 34;
    uint32_t rows = 0;
    for (uint32_t index = 0; index < 10; index++) {
        struct echos_procinfo info;
        if (getinfo(index, &info) != 1) {
            break;
        }
        if (y + TABLE_ROW > table.y + table.h - 10) {
            break;
        }
        char line[24];
        line[0] = '\0';
        append_number(line, sizeof(line), info.pid);
        gfx_text(surface, table.x + 18, y, line, 1,
                 (int)info.pid == getpid() ? theme->accent_bright : theme->text);
        line[0] = '\0';
        append_number(line, sizeof(line), info.ppid);
        gfx_text(surface, table.x + 86, y, line, 1, theme->dim);
        gfx_text(surface, table.x + 150, y, process_state_name(info.state),
                 1, theme->text);
        gfx_text(surface, table.x + 246, y, info.name, 1, theme->dim);
        rows++;
        y += TABLE_ROW;
    }
    if (rows == 0) {
        gfx_text(surface, table.x + 18, y, "no process information available",
                 1, theme->dim);
    }

    gfx_text(surface, 18, window->height - 22,
             "one sample a second   Tab: next window   q: quit", 1,
             theme->dim);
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
    if (gx_prefs_load(&prefs) == 0 && prefs.light) {
        theme = &gx_light;
    }
    struct gx_window *window = gx_open("System Monitor", MONITOR_W, MONITOR_H);
    if (window == NULL) {
        printf("Monitor    : could not open a window (%d)\n", errno);
        return 1;
    }
    gx_move(window, 210, 130);
    printf("Monitor    : window %u (pid %d)\n", window->id, getpid());

    zero(history, sizeof(history));
    sample();
    last_second = (uint32_t)(getticks() / ECHOS_TIMER_HZ);
    draw(window);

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
        if (second != last_second) {
            last_second = second;
            sample();
            draw(window);
        }
    }
    gx_close(window);
    return 0;
}
