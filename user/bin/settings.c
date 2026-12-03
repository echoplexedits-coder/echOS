/*
 * EchOS — Settings (Milestone 20).
 *
 * A real GUI application whose controls change real state: the theme choice
 * changes the colours this program draws with, and every change is written to
 * /SETTINGS.CFG through the writable FAT32 volume (open/write/close), so the
 * next session reads back what this one chose. The System page shows the
 * kernel counters, read from the kernel at the moment they are drawn.
 *
 * Keys: Left/Right switch pages, Space toggles the theme, q quits.
 */

#include <echos/gui.h>
#include <echos/unistd.h>
#include <echos/errno.h>
#include <echos/runtime.h>

#define SETTINGS_W 480
#define SETTINGS_H 330
#define TABS_H      32
#define CONFIG_PATH "/SETTINGS.CFG"

static const struct gx_theme *dark = &gx_dark;
static const struct gx_theme *light = &gx_light;
static const struct gx_theme *theme = &gx_dark;
static bool light_theme;
static int32_t page;

static void copy_string(char *destination, uint32_t capacity,
                        const char *source) {
    uint32_t index = 0;
    while (index + 1 < capacity && source[index] != '\0') {
        destination[index] = source[index];
        index++;
    }
    destination[index] = '\0';
}

static void save(void) {
    int file = open(CONFIG_PATH, O_WRONLY | O_CREAT | O_TRUNC);
    if (file < 0) {
        printf("Settings   : could not write %s (%d)\n", CONFIG_PATH, errno);
        return;
    }
    const char *text = light_theme ? "theme=light\n" : "theme=dark\n";
    int length = 0;
    while (text[length] != '\0') {
        length++;
    }
    int written = (int)write(file, text, (size_t)length);
    close(file);
    printf("Settings   : theme %s saved (%d bytes)\n",
           light_theme ? "light" : "dark", written);
}

static void load(void) {
    int file = open(CONFIG_PATH, O_RDONLY);
    if (file < 0) {
        return; /* no settings yet: the default is dark */
    }
    char buffer[64];
    int read_bytes = (int)read(file, buffer, sizeof(buffer) - 1);
    close(file);
    if (read_bytes <= 0) {
        return;
    }
    buffer[read_bytes] = '\0';
    /* Look for the one setting this program understands, without assuming a
     * libc: a file written by an older build is still a file. */
    bool light_found = false;
    for (int index = 0; index + 11 <= read_bytes && !light_found; index++) {
        const char *expected = "theme=light";
        bool match = true;
        for (int at = 0; at < 11; at++) {
            if (buffer[index + at] != expected[at]) {
                match = false;
                break;
            }
        }
        light_found = match;
    }
    if (light_found) {
        light_theme = true;
        theme = light;
        printf("Settings   : loaded theme=light from %s\n", CONFIG_PATH);
    }
}

static void draw(struct gx_window *window) {
    struct gfx_surface *surface = &window->surface;
    gfx_fill(surface, theme->back);
    gfx_fill_rect(surface, (struct gfx_rect){0, 0, window->width, 40},
                  theme->header);
    gx_heading(surface, 14, 10, "Settings", theme->text);

    struct gfx_rect appearance = {12, 46, 120, 26};
    struct gfx_rect system = {132, 46, 120, 26};
    gx_tab(surface, appearance, "Appearance", page == 0, theme);
    gx_tab(surface, system, "System", page == 1, theme);
    gx_separator(surface, 0, 72, window->width, theme);

    if (page == 0) {
        gfx_text(surface, 20, 90, "Theme", 1, theme->text);
        gx_checkbox(surface, 20, 110, light_theme, "light background",
                    theme);
        gfx_text(surface, 20, 140,
                  "Space toggles the theme and saves it to /SETTINGS.CFG", 1,
                  theme->dim);
        gfx_text(surface, 20, 160,
                  "The panels of the desktop use the same palette:", 1,
                  theme->dim);
        gfx_fill_rect(surface, (struct gfx_rect){20, 182, 180, 30},
                      theme->back);
        gfx_text(surface, 28, 194, "preview text", 1, theme->text);
    } else {
        int32_t y = 92;
        struct echos_utsname name;
        if (uname(&name) == 0) {
            char line[80];
            line[0] = '\0';
            copy_string(line, sizeof(line), name.sysname);
            int length = 0;
            while (line[length] != '\0') {
                length++;
            }
            line[length++] = ' ';
            for (int32_t index = 0;
                 name.release[index] != '\0' && length + 1 < 60; index++) {
                line[length++] = name.release[index];
            }
            line[length] = '\0';
            gfx_text(surface, 20, y, line, 1, theme->text);
            y += 20;
            gfx_text(surface, 20, y, name.machine, 1, theme->dim);
            y += 20;
            gfx_text(surface, 20, y, name.version, 1, theme->dim);
            y += 24;
        }
        struct echos_meminfo memory;
        if (meminfo(&memory) == 0) {
            char line[48];
            uint64_t frames = memory.frames_free;
            int at = 0;
            char digits[24];
            if (frames == 0) {
                digits[at++] = '0';
            }
            while (frames != 0) {
                digits[at++] = (char)('0' + frames % 10);
                frames /= 10;
            }
            int length = 0;
            while (at > 0) {
                line[length++] = digits[--at];
            }
            line[length] = '\0';
            gfx_text(surface, 20, y, "free frames", 1, theme->dim);
            gfx_text(surface, 160, y, line, 1, theme->text);
            y += 20;
            uint64_t processes = memory.threads;
            at = 0;
            if (processes == 0) {
                digits[at++] = '0';
            }
            while (processes != 0) {
                digits[at++] = (char)('0' + processes % 10);
                processes /= 10;
            }
            length = 0;
            while (at > 0) {
                line[length++] = digits[--at];
            }
            line[length] = '\0';
            gfx_text(surface, 20, y, "threads", 1, theme->dim);
            gfx_text(surface, 160, y, line, 1, theme->text);
            y += 20;
        }
    }

    gfx_text(surface, 16, window->height - 24,
             "Left/Right pages   Space theme   q quit", 1, theme->dim);
    gx_present(window);
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;
    if (gx_connect() != 0) {
        printf("Settings   : no graphics server\n");
        return 1;
    }
    struct gx_window *window = gx_open("Settings", SETTINGS_W, SETTINGS_H);
    if (window == NULL) {
        printf("Settings   : could not open a window (%d)\n", errno);
        return 1;
    }
    gx_move(window, 520, 160);
    load();
    printf("Settings   : window %u (pid %d)\n", window->id, getpid());
    draw(window);

    for (;;) {
        struct gx_event event;
        int waited = gx_wait(window, &event, 300);
        if (waited < 0) {
            break;
        }
        if (waited == 0) {
            continue;
        }
        if (event.type == ECHOS_GFX_EV_CLOSE) {
            printf("Settings   : close requested, exiting\n");
            break;
        }
        if (event.type == ECHOS_GFX_EV_BUTTON && event.pressed) {
            if (event.y >= 46 && event.y < 72) {
                page = event.x < 126 ? 0 : 1;
                draw(window);
            } else if (page == 0 && event.y >= 104 && event.y < 128) {
                light_theme = !light_theme;
                theme = light_theme ? light : dark;
                save();
                draw(window);
            }
            continue;
        }
        if (event.type != ECHOS_GFX_EV_KEY || !event.pressed) {
            continue;
        }
        if (event.character == 'q') {
            break;
        }
        if (event.key == 0x01) {
            break;
        }
        if (event.key == 0x4B) {
            page = 0;
        } else if (event.key == 0x4D) {
            page = 1;
        } else if (event.key == 0x39) {
            light_theme = !light_theme;
            theme = light_theme ? light : dark;
            save();
        } else {
            continue;
        }
        draw(window);
    }
    gx_close(window);
    return 0;
}
