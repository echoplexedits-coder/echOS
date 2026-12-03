/*
 * EchOS — File Manager (Milestone 20).
 *
 * A real GUI application that browses the kernel's VFS through opendir() and
 * readdir(): every row is a directory entry the filesystem really returned,
 * and a path that does not exist is reported as an error row rather than an
 * empty list that would look like an empty directory.
 *
 * Keys: Up/Down move the selection, Enter opens a directory, Backspace goes
 * to the parent, q quits. The window is drawn into the application's own
 * shared surface; the graphics server only composes it.
 */

#include <echos/gui.h>
#include <echos/unistd.h>
#include <echos/errno.h>
#include <echos/runtime.h>
#include <echos/string.h>

#define FILES_W   520
#define FILES_H   320
#define ROW_H      18
#define PATH_MAX_LEN 128

static const struct gx_theme *theme = &gx_dark;
static char current[PATH_MAX_LEN] = "/";
static struct echos_dirent entries[64];
static int32_t entry_count;
static int32_t selected;
static int32_t scroll;
static char status[64];

static void copy_string(char *destination, uint32_t capacity,
                        const char *source) {
    uint32_t index = 0;
    while (index + 1 < capacity && source[index] != '\0') {
        destination[index] = source[index];
        index++;
    }
    destination[index] = '\0';
}

static void load(void) {
    entry_count = 0;
    selected = 0;
    scroll = 0;
    status[0] = '\0';
    int directory = opendir(current);
    if (directory < 0) {
        copy_string(status, sizeof(status), "cannot open this directory");
        return;
    }
    for (;;) {
        if (entry_count >= (int32_t)(sizeof(entries) / sizeof(entries[0]))) {
            break;
        }
        int read = readdir(directory, &entries[entry_count]);
        if (read != 1) {
            break;
        }
        entry_count++;
    }
    close(directory);
}

static void path_join(const char *name) {
    if (strcmp(current, "/") == 0) {
        /* The root already ends in the separator. */
        int length = 1;
        for (int32_t index = 0; name[index] != '\0' &&
                                length + 1 < PATH_MAX_LEN; index++) {
            current[length++] = name[index];
        }
        current[length] = '\0';
        return;
    }
    int length = 0;
    while (current[length] != '\0') {
        length++;
    }
    if (length + 1 < PATH_MAX_LEN) {
        current[length++] = '/';
    }
    for (int32_t index = 0; name[index] != '\0' && length + 1 < PATH_MAX_LEN;
         index++) {
        current[length++] = name[index];
    }
    current[length] = '\0';
}

static void path_parent(void) {
    int length = 0;
    while (current[length] != '\0') {
        length++;
    }
    while (length > 1 && current[length - 1] == '/') {
        length--;
    }
    while (length > 1 && current[length - 1] != '/') {
        length--;
    }
    while (length > 1 && current[length - 1] == '/') {
        length--;
    }
    current[length] = '\0';
}

static void draw(struct gx_window *window) {
    struct gfx_surface *surface = &window->surface;
    gfx_fill(surface, theme->back);
    gfx_fill_rect(surface, (struct gfx_rect){0, 0, window->width, 36},
                  theme->header);
    gx_heading(surface, 12, 8, "Files", theme->text);
    gfx_text(surface, 12, 24, current, 1, theme->accent);
    gx_separator(surface, 0, 36, window->width, theme);

    int32_t visible = (window->height - 60) / ROW_H;
    if (visible < 1) {
        visible = 1;
    }
    if (selected < scroll) {
        scroll = selected;
    }
    if (selected >= scroll + visible) {
        scroll = selected - visible + 1;
    }

    int32_t y = 42;
    for (int32_t row = 0; row < visible; row++) {
        int32_t index = scroll + row;
        if (index >= entry_count) {
            break;
        }
        struct gfx_rect area = {4, y, window->width - 28, ROW_H};
        const char *name = entries[index].name;
        bool directory = entries[index].type == ECHOS_DIRENT_DIRECTORY;

        uint32_t color = index == selected ? 0xFFFFFFu : theme->text;
        if (index == selected) {
            gfx_fill_rect(surface, area, theme->accent);
        }
        gfx_fill_rect(surface, (struct gfx_rect){8, y + 5, 8, 8},
                      directory ? theme->accent : theme->dim);
        gfx_text(surface, 24, y + 5, name, 1, color);
        if (directory) {
            gfx_text(surface, window->width - 60, y + 5, "dir", 1, color);
        } else {
            gfx_text(surface, window->width - 70, y + 5, "file", 1, color);
        }
        y += ROW_H;
    }
    if (entry_count == 0) {
        gfx_text(surface, 20, 60,
                  status[0] != '\0' ? status : "no entries in this directory",
                  1, status[0] != '\0' ? theme->bad : theme->dim);
    }

    gx_scrollbar(surface,
                 (struct gfx_rect){window->width - 16, 42, 12,
                                    window->height - 68},
                 (uint32_t)scroll, (uint32_t)visible,
                 (uint32_t)(entry_count > 0 ? entry_count : 1), theme);
    gfx_text(surface, 8, window->height - 18,
             "Up/Down select   Enter open   Backspace up   q quit", 1,
             theme->dim);
    gx_present(window);
}

static void activate(void) {
    if (selected < 0 || selected >= entry_count) {
        return;
    }
    if (entries[selected].type != ECHOS_DIRENT_DIRECTORY) {
        copy_string(status, sizeof(status), "not a directory");
        return;
    }
    path_join(entries[selected].name);
    load();
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;
    if (gx_connect() != 0) {
        printf("Files      : no graphics server\n");
        return 1;
    }
    struct gx_window *window = gx_open("Files", FILES_W, FILES_H);
    if (window == NULL) {
        printf("Files      : could not open a window (%d)\n", errno);
        return 1;
    }
    gx_move(window, 300, 230);
    load();
    printf("Files      : window %u (pid %d), %d entries in '%s'\n",
           window->id, getpid(), entry_count, current);
    draw(window);

    for (;;) {
        struct gx_event event;
        int waited = gx_wait(window, &event, 200);
        if (waited < 0) {
            break;
        }
        if (waited == 0) {
            continue;
        }
        if (event.type == ECHOS_GFX_EV_CLOSE) {
            printf("Files      : close requested, exiting\n");
            break;
        }
        if (event.type != ECHOS_GFX_EV_KEY || !event.pressed) {
            continue;
        }
        if (event.character == 'q') {
            break;
        }
        if (event.key == 0x01) {
            break; /* Escape */
        }
        if (event.key == 0x48) {
            if (selected > 0) {
                selected--;
            }
        } else if (event.key == 0x50) {
            if (selected + 1 < entry_count) {
                selected++;
            }
        } else if (event.key == 0x1C) {
            activate();
        } else if (event.key == 0x0E) {
            path_parent();
            load();
        } else {
            continue;
        }
        draw(window);
    }
    gx_close(window);
    return 0;
}
