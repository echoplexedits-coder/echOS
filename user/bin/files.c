/*
 * EchOS — Files (Aurora edition).
 *
 * A real GUI application over the kernel's VFS through opendir()/readdir():
 * every row is a directory entry the filesystem really returned, and a path
 * that does not exist is reported as an error in the status line rather than
 * as an empty list that would look like an empty directory.
 *
 *   sidebar     Home, the root of the volume and every directory that really
 *               exists at "/", read with readdir() when the window opens
 *   breadcrumb  the current path, segment by segment
 *   list/grid   two real views of the same entries
 *   search      a filter over the names in the current directory
 *   preview     a text file opened and read through the VFS, plus size and
 *               type for every entry
 *   new folder  mkdir() with a name typed into a dialog
 *   rename      rename() within the current directory
 *   delete      a confirmation dialog, then unlink(), then a reload
 *   copy / move copy reads and writes the bytes; a cut pastes with rename()
 *   context     right click on a row: open, rename, copy or delete
 *
 * Keys: Up/Down/Left/Right move, Enter opens, Backspace up, Delete removes,
 * n new folder, r rename, c copy, x cut, v paste, i info, g view, / search,
 * Escape cancels, q quits (with no dialog open).
 */

#include <echos/gui.h>
#include <echos/unistd.h>
#include <echos/errno.h>
#include <echos/runtime.h>

#define FILES_W      860
#define FILES_H      540
#define HEAD          58
#define SIDEBAR_W    190
#define CRUMB_H       36
#define FOOTER        28
#define ROW           28
#define GRID_CELL     92
#define INFO_W       230
#define MAX_ENTRIES   64
#define MAX_PLACES    10
#define PATH_MAX_LEN 160
#define SEARCH_MAX    20
#define NAME_MAX_EDIT 40
#define PREVIEW_LINES 14
#define PREVIEW_BYTES 640
#define COPY_CHUNK   512

static const struct gx_theme *theme = &gx_dark;
static struct gx_prefs prefs;

static char current[PATH_MAX_LEN] = "/";
static struct echos_dirent entries[MAX_ENTRIES];
static int32_t entry_count;
static int32_t selected;
static int32_t scroll;
static int32_t hot_row = -1;
static char status[96];
static bool status_bad;
static char places[MAX_PLACES][ECHOS_DIRENT_NAME_MAX];
static int32_t place_count;
static int32_t hot_place = -1;
static bool grid_view;
static bool info_open;
static bool search_focus;

static char search[SEARCH_MAX + 1];
static int32_t search_length;

static bool confirming;
static int32_t confirm_entry;

static bool menu_open;
static int32_t menu_x;
static int32_t menu_y;
static int32_t menu_entry;

static enum editing {
    EDIT_NONE = 0,
    EDIT_NEW_FOLDER,
    EDIT_RENAME,
} editing;
static char edit_text[NAME_MAX_EDIT + 1];
static int32_t edit_length;

static bool preview_open;
static char preview_name[ECHOS_DIRENT_NAME_MAX];
static char preview_lines[PREVIEW_LINES][64];
static int32_t preview_count;
static uint64_t preview_size;

static bool clipboard_has;
static bool clipboard_cut;
static char clipboard_path[PATH_MAX_LEN];
static char clipboard_name[ECHOS_DIRENT_NAME_MAX];

static void copy_text(char *destination, uint32_t capacity,
                      const char *source) {
    uint32_t index = 0;
    while (index + 1 < capacity && source[index] != '\0') {
        destination[index] = source[index];
        index++;
    }
    destination[index] = '\0';
}

static int32_t text_length(const char *text) {
    int32_t length = 0;
    while (text[length] != '\0') {
        length++;
    }
    return length;
}

static void text_bold(struct gfx_surface *surface, int32_t x, int32_t y,
                      const char *text, uint32_t rgb) {
    gfx_text(surface, x, y, text, 1, rgb);
    gfx_text(surface, x + 1, y, text, 1, rgb);
}

static void append(char *out, uint32_t capacity, const char *text) {
    uint32_t at = (uint32_t)text_length(out);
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
    while (value != 0 && at < 22) {
        digits[at++] = (char)('0' + value % 10);
        value /= 10;
    }
    uint32_t length = (uint32_t)text_length(out);
    while (at > 0 && length + 1 < capacity) {
        out[length++] = digits[--at];
    }
    out[length] = '\0';
}

static void format_size(char *out, uint32_t capacity, uint64_t bytes) {
    out[0] = '\0';
    if (bytes >= 1024 && bytes < 1024ULL * 1024ULL) {
        append_number(out, capacity, bytes / 1024);
        append(out, capacity, " KB");
    } else if (bytes >= 1024ULL * 1024ULL) {
        append_number(out, capacity, bytes / (1024ULL * 1024ULL));
        append(out, capacity, " MB");
    } else {
        append_number(out, capacity, bytes);
        append(out, capacity, " bytes");
    }
}

static void set_status(const char *text, bool bad) {
    copy_text(status, sizeof(status), text);
    status_bad = bad;
    printf("Files      : %s\n", text);
}

static void join_path(char *out, uint32_t capacity, const char *directory,
                      const char *name) {
    out[0] = '\0';
    append(out, capacity, directory);
    if (text_length(directory) > 1) {
        append(out, capacity, "/");
    }
    append(out, capacity, name);
}

static bool is_searching(void) {
    return search_length > 0 || search_focus;
}

static bool matches(const struct echos_dirent *entry) {
    if (search_length == 0) {
        return true;
    }
    const char *text = entry->name;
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

static int32_t visible_count(void) {
    int32_t count = 0;
    for (int32_t index = 0; index < entry_count; index++) {
        if (matches(&entries[index])) {
            count++;
        }
    }
    return count;
}

static int32_t visible_at(int32_t row) {
    int32_t seen = 0;
    for (int32_t index = 0; index < entry_count; index++) {
        if (!matches(&entries[index])) {
            continue;
        }
        if (seen == row) {
            return index;
        }
        seen++;
    }
    return -1;
}


/* ---- the filesystem ----------------------------------------------------- */

static void load_places(void) {
    place_count = 0;
    copy_text(places[place_count++], ECHOS_DIRENT_NAME_MAX, "/");
    int directory = opendir("/");
    if (directory < 0) {
        return;
    }
    struct echos_dirent entry;
    while (place_count < MAX_PLACES && readdir(directory, &entry) == 1) {
        if (entry.type != ECHOS_DIRENT_DIRECTORY) {
            continue;
        }
        copy_text(places[place_count++], ECHOS_DIRENT_NAME_MAX, entry.name);
    }
    close(directory);
}

static void load_preview(int32_t entry);

static void load_directory(const char *path) {
    copy_text(current, sizeof(current), path);
    entry_count = 0;
    selected = 0;
    scroll = 0;
    preview_open = false;
    confirm_entry = 0;

    int directory = opendir(path);
    if (directory < 0) {
        char message[96];
        message[0] = '\0';
        append(message, sizeof(message), "cannot open ");
        append(message, sizeof(message), path);
        set_status(message, true);
        return;
    }
    struct echos_dirent entry;
    while (entry_count < MAX_ENTRIES && readdir(directory, &entry) == 1) {
        entries[entry_count++] = entry;
    }
    close(directory);

    /* Directories first, then files, each in the order the filesystem
     * returned them: the view does not invent an order the storage layer
     * does not have. */
    for (int32_t index = 0; index < entry_count; index++) {
        if (entries[index].type != ECHOS_DIRENT_DIRECTORY) {
            continue;
        }
        struct echos_dirent hold = entries[index];
        int32_t move = index;
        while (move > 0 &&
               entries[move - 1].type != ECHOS_DIRENT_DIRECTORY) {
            entries[move] = entries[move - 1];
            move--;
        }
        entries[move] = hold;
    }

    char message[96];
    message[0] = '\0';
    append_number(message, sizeof(message), (uint64_t)entry_count);
    append(message, sizeof(message), " items in ");
    append(message, sizeof(message), path);
    set_status(message, false);
    if (entry_count > 0) {
        load_preview(0);
    }
}

static void go_up(void) {
    if (current[0] == '/' && current[1] == '\0') {
        return;
    }
    int32_t length = text_length(current);
    while (length > 1 && current[length - 1] != '/') {
        length--;
    }
    if (length > 1) {
        length--;
    }
    char parent[PATH_MAX_LEN];
    int32_t at = 0;
    while (at < length && at < PATH_MAX_LEN - 1) {
        parent[at] = current[at];
        at++;
    }
    parent[at] = '\0';
    if (parent[0] == '\0') {
        copy_text(parent, sizeof(parent), "/");
    }
    load_directory(parent);
}

static void open_selected(void) {
    int32_t entry = visible_at(selected);
    if (entry < 0) {
        return;
    }
    char path[PATH_MAX_LEN];
    join_path(path, sizeof(path), current, entries[entry].name);
    if (entries[entry].type == ECHOS_DIRENT_DIRECTORY) {
        load_directory(path);
        search_length = 0;
        search[0] = '\0';
        return;
    }
    load_preview(entry);
    info_open = true;
    char message[96];
    message[0] = '\0';
    append(message, sizeof(message), "preview: ");
    append(message, sizeof(message), entries[entry].name);
    set_status(message, false);
}

static void load_preview(int32_t entry) {
    preview_open = false;
    preview_count = 0;
    preview_size = 0;
    if (entry < 0 || entry >= entry_count) {
        return;
    }
    copy_text(preview_name, sizeof(preview_name), entries[entry].name);
    preview_size = entries[entry].size;
    if (entries[entry].type == ECHOS_DIRENT_DIRECTORY) {
        return;
    }
    char path[PATH_MAX_LEN];
    join_path(path, sizeof(path), current, entries[entry].name);
    int file = open(path, O_RDONLY);
    if (file < 0) {
        return;
    }
    char buffer[PREVIEW_BYTES + 1];
    int got = (int)read(file, buffer, PREVIEW_BYTES);
    close(file);
    if (got <= 0) {
        return;
    }
    int32_t line = 0;
    int32_t column = 0;
    for (int32_t index = 0; index < got && line < PREVIEW_LINES; index++) {
        char ch = buffer[index];
        if (ch == '\r') {
            continue;
        }
        if (ch == '\n') {
            preview_lines[line][column] = '\0';
            line++;
            column = 0;
            continue;
        }
        if (column < 62) {
            preview_lines[line][column++] = (ch >= 32 && ch < 127) ? ch : '.';
        }
    }
    if (column > 0 && line < PREVIEW_LINES) {
        preview_lines[line][column] = '\0';
        line++;
    }
    preview_count = line;
    preview_open = line > 0;
}

static void create_folder(void) {
    if (edit_length == 0) {
        return;
    }
    char path[PATH_MAX_LEN];
    join_path(path, sizeof(path), current, edit_text);
    if (mkdir(path) != 0) {
        set_status("mkdir failed: the name is not available", true);
    } else {
        char message[96];
        message[0] = '\0';
        append(message, sizeof(message), "created ");
        append(message, sizeof(message), edit_text);
        set_status(message, false);
        load_directory(current);
    }
}

static void rename_selected(void) {
    int32_t entry = editing == EDIT_RENAME ? selected : visible_at(selected);
    if (entry < 0 || entry >= entry_count) {
        return;
    }
    if (edit_length == 0) {
        return;
    }
    char from[PATH_MAX_LEN];
    char to[PATH_MAX_LEN];
    join_path(from, sizeof(from), current, entries[entry].name);
    join_path(to, sizeof(to), current, edit_text);
    if (rename(from, to) != 0) {
        set_status("rename failed: the name is not available", true);
    } else {
        char message[96];
        message[0] = '\0';
        append(message, sizeof(message), "renamed to ");
        append(message, sizeof(message), edit_text);
        set_status(message, false);
        load_directory(current);
    }
}

static void delete_selected(void) {
    if (confirm_entry < 0 || confirm_entry >= entry_count) {
        return;
    }
    char path[PATH_MAX_LEN];
    join_path(path, sizeof(path), current, entries[confirm_entry].name);
    int result = entries[confirm_entry].type == ECHOS_DIRENT_DIRECTORY
                     ? rmdir(path)
                     : unlink(path);
    char message[96];
    message[0] = '\0';
    if (result != 0) {
        append(message, sizeof(message), "delete failed: ");
        append(message, sizeof(message),
               result == -ECHOS_ENOTEMPTY ? "directory is not empty"
                                          : "the filesystem refused it");
        set_status(message, true);
    } else {
        append(message, sizeof(message), "deleted ");
        append(message, sizeof(message), entries[confirm_entry].name);
        set_status(message, false);
    }
    confirming = false;
    load_directory(current);
}

static bool copy_file(const char *from, const char *to) {
    int source = open(from, O_RDONLY);
    if (source < 0) {
        return false;
    }
    int target = open(to, O_WRONLY | O_CREAT | O_TRUNC);
    if (target < 0) {
        close(source);
        return false;
    }
    char buffer[COPY_CHUNK];
    bool ok = true;
    for (;;) {
        int got = (int)read(source, buffer, sizeof(buffer));
        if (got < 0) {
            ok = false;
            break;
        }
        if (got == 0) {
            break;
        }
        int at = 0;
        while (at < got) {
            int written = (int)write(target, buffer + at, (size_t)(got - at));
            if (written <= 0) {
                ok = false;
                break;
            }
            at += written;
        }
        if (!ok) {
            break;
        }
    }
    close(source);
    close(target);
    return ok;
}

static void copy_selected(void) {
    int32_t entry = visible_at(selected);
    if (entry < 0) {
        return;
    }
    join_path(clipboard_path, sizeof(clipboard_path), current,
              entries[entry].name);
    copy_text(clipboard_name, sizeof(clipboard_name), entries[entry].name);
    clipboard_has = true;
    clipboard_cut = false;
    char message[96];
    message[0] = '\0';
    append(message, sizeof(message), "copied ");
    append(message, sizeof(message), entries[entry].name);
    set_status(message, false);
}

static void cut_selected(void) {
    int32_t entry = visible_at(selected);
    if (entry < 0) {
        return;
    }
    join_path(clipboard_path, sizeof(clipboard_path), current,
              entries[entry].name);
    copy_text(clipboard_name, sizeof(clipboard_name), entries[entry].name);
    clipboard_has = true;
    clipboard_cut = true;
    char message[96];
    message[0] = '\0';
    append(message, sizeof(message), "cut ");
    append(message, sizeof(message), entries[entry].name);
    set_status(message, false);
}

static void paste_clipboard(void) {
    if (!clipboard_has) {
        set_status("nothing to paste", true);
        return;
    }
    char target[PATH_MAX_LEN];
    join_path(target, sizeof(target), current, clipboard_name);
    bool ok;
    if (clipboard_cut) {
        ok = rename(clipboard_path, target) == 0;
    } else {
        ok = copy_file(clipboard_path, target);
    }
    if (!ok) {
        set_status(clipboard_cut ? "move failed" : "copy failed", true);
        return;
    }
    char message[96];
    message[0] = '\0';
    append(message, sizeof(message), clipboard_cut ? "moved " : "copied ");
    append(message, sizeof(message), clipboard_name);
    append(message, sizeof(message), " here");
    set_status(message, false);
    clipboard_has = false;
    load_directory(current);
}

/* ---- drawing ------------------------------------------------------------ */

static void draw_header(struct gfx_surface *surface, int32_t width) {
    gfx_fill_rect(surface, (struct gfx_rect){0, 0, width, HEAD},
                  theme->header);
    gfx_fill_rect(surface, (struct gfx_rect){0, HEAD - 1, width, 1},
                  theme->border);

    gx_icon(surface, 20, 18, 22, GX_ICON_FOLDER, theme->accent_bright);
    text_bold(surface, 50, 14, "Files", theme->text);
    gfx_text(surface, 50, 30, current, 1, theme->dim);

    /* Toolbar, from the right: search, info, view, up. */
    int32_t right = width - 16;
    struct gfx_rect search_rect = {right - 200, 14, 200, 30};
    gx_search_field(surface, search_rect, search, search_focus, theme);
    right -= 212;

    struct gfx_rect info = {right - 32, 14, 32, 30};
    gx_icon_button(surface, info, GX_ICON_INFO, false, info_open, theme);
    right -= 40;

    struct gfx_rect view = {right - 32, 14, 32, 30};
    gx_icon_button(surface, view, grid_view ? GX_ICON_LIST : GX_ICON_GRID,
                   false, false, theme);
    right -= 40;

    (void)right;
}

static void draw_sidebar(struct gfx_surface *surface, int32_t height) {
    gfx_fill_rect(surface,
                  (struct gfx_rect){0, HEAD, SIDEBAR_W, height - HEAD},
                  gfx_blend(theme->surface, theme->window, 120));
    gfx_fill_rect(surface,
                  (struct gfx_rect){SIDEBAR_W - 1, HEAD, 1, height - HEAD},
                  theme->border);

    gfx_text_tracked(surface, 18, HEAD + 14, "LOCATIONS", 1, 2,
                     theme->dim);
    int32_t y = HEAD + 36;
    for (int32_t index = 0; index < place_count; index++) {
        struct gfx_rect row = {10, y, SIDEBAR_W - 20, 30};
        bool selected = false;
        if (places[index][0] == '/') {
            selected = text_length(current) == 1 && current[0] == '/';
            if (places[index][1] == '\0') {
                /* The volume itself. */
                gx_sidebar_item(surface, row, GX_ICON_DISK, "EchOS",
                                selected, hot_place == index, theme);
            } else {
                selected = false;
                gx_sidebar_item(surface, row, GX_ICON_HOME, "Root",
                                selected, hot_place == index, theme);
            }
        } else {
            selected = text_length(current) == text_length(places[index]) + 1 &&
                       current[0] == '/' &&
                       text_length(places[index]) > 0;
            if (selected) {
                for (int32_t at = 0; at < text_length(places[index]); at++) {
                    if (current[at + 1] != places[index][at]) {
                        selected = false;
                        break;
                    }
                }
            }
            gx_sidebar_item(surface, row, GX_ICON_FOLDER, places[index],
                            selected, hot_place == index, theme);
        }
        y += 34;
    }

    /* The storage note is a fact from the kernel, not a capacity bar. */
    struct echos_meminfo memory;
    if (meminfo(&memory) == 0) {
        gfx_fill_rect(surface,
                      (struct gfx_rect){14, height - FOOTER - 34,
                                        SIDEBAR_W - 28, 1},
                      theme->border);
        gfx_text(surface, 18, height - FOOTER - 22, "RAM volume", 1,
                 theme->dim);
    }
}

static void draw_crumb(struct gfx_surface *surface, int32_t x, int32_t width) {
    gfx_fill_rect(surface, (struct gfx_rect){x, HEAD, width, CRUMB_H},
                  theme->window);
    gx_breadcrumb(surface, (struct gfx_rect){x + 12, HEAD, width - 24,
                                              CRUMB_H},
                   current, theme);
    gfx_fill_rect(surface, (struct gfx_rect){x, HEAD + CRUMB_H - 1, width, 1},
                  theme->border);
}

static void draw_list(struct gfx_surface *surface, int32_t left, int32_t right,
                      int32_t height) {
    int32_t top = HEAD + CRUMB_H + 8;
    int32_t row_h = ROW;
    int32_t visible = (height - FOOTER - top) / row_h;
    if (visible < 1) {
        visible = 1;
    }
    int32_t rows = visible_count();
    if (selected - scroll >= visible) {
        scroll = selected - visible + 1;
    }
    if (selected < scroll) {
        scroll = selected;
    }

    int32_t y = top;
    for (int32_t row = scroll; row < rows && y + row_h <= height - FOOTER;
         row++) {
        int32_t entry = visible_at(row);
        if (entry < 0) {
            continue;
        }
        struct gfx_rect area = {left + 8, y, right - left - 16, row_h - 2};
        if (entry == selected) {
            gx_round(surface, area, 7,
                     gfx_blend(theme->accent, theme->window, 60));
        } else if (row == hot_row) {
            gx_round(surface, area, 7, theme->hot);
        }
        bool directory = entries[entry].type == ECHOS_DIRENT_DIRECTORY;
        gx_icon(surface, area.x + 8, area.y + 6, 16,
                directory ? GX_ICON_FOLDER : GX_ICON_FILE,
                directory ? theme->accent_bright : theme->dim);
        gfx_text(surface, area.x + 34, area.y + 9, entries[entry].name, 1,
                 theme->text);
        char size[24];
        if (directory) {
            copy_text(size, sizeof(size), "folder");
        } else {
            format_size(size, sizeof(size), entries[entry].size);
        }
        gfx_text(surface, area.x + area.w - gfx_text_width(size, 1) - 12,
                 area.y + 9, size, 1, theme->dim);
        y += row_h;
    }

    if (rows == 0) {
        gfx_text(surface, left + 20, top + 16,
                 is_searching() ? "No item matches the search"
                                : "This folder is empty",
                 1, theme->dim);
    }
}

static void draw_grid(struct gfx_surface *surface, int32_t left, int32_t right,
                      int32_t height) {
    int32_t top = HEAD + CRUMB_H + 14;
    int32_t width = right - left - 24;
    int32_t per_row = width / GRID_CELL;
    if (per_row < 1) {
        per_row = 1;
    }
    int32_t rows = visible_count();
    for (int32_t row = 0; row < rows; row++) {
        int32_t entry = visible_at(row);
        if (entry < 0) {
            continue;
        }
        int32_t cell_x = left + 12 + (row % per_row) * GRID_CELL;
        int32_t cell_y = top + (row / per_row) * (GRID_CELL + 14);
        if (cell_y + GRID_CELL > height - FOOTER) {
            break;
        }
        struct gfx_rect area = {cell_x, cell_y, GRID_CELL, GRID_CELL};
        if (entry == selected) {
            gx_round(surface, area, 10,
                     gfx_blend(theme->accent, theme->window, 60));
        } else if (row == hot_row) {
            gx_round(surface, area, 10, theme->hot);
        }
        bool directory = entries[entry].type == ECHOS_DIRENT_DIRECTORY;
        gx_icon(surface, cell_x + GRID_CELL / 2 - 20, cell_y + 16, 40,
                directory ? GX_ICON_FOLDER : GX_ICON_FILE,
                directory ? theme->accent_bright : theme->dim);
        gx_text_fit(surface, cell_x + 4, cell_y + GRID_CELL - 18,
                    GRID_CELL - 8, entries[entry].name, 1, theme->text);
    }
    if (rows == 0) {
        gfx_text(surface, left + 20, top + 10,
                 is_searching() ? "No item matches the search"
                                : "This folder is empty",
                 1, theme->dim);
    }
}

static void draw_info(struct gfx_surface *surface, int32_t left, int32_t top,
                      int32_t height) {
    gfx_fill_rect(surface, (struct gfx_rect){left, HEAD, INFO_W,
                                             height - HEAD - FOOTER},
                  gfx_blend(theme->surface, theme->window, 120));
    gfx_fill_rect(surface, (struct gfx_rect){left, HEAD, 1,
                                             height - HEAD - FOOTER},
                  theme->border);
    int32_t x = left + 16;
    int32_t width = INFO_W - 32;
    int32_t entry = visible_at(selected);
    if (entry < 0) {
        gfx_text(surface, x, top + 8, "No selection", 1, theme->dim);
        return;
    }
    bool directory = entries[entry].type == ECHOS_DIRENT_DIRECTORY;
    gx_icon(surface, x, top, 36,
             directory ? GX_ICON_FOLDER : GX_ICON_FILE,
             directory ? theme->accent_bright : theme->dim);
    text_bold(surface, x, top + 44, entries[entry].name, theme->text);
    char size[32];
    format_size(size, sizeof(size), entries[entry].size);
    gfx_text(surface, x, top + 62, directory ? "Folder" : "Document", 1,
             theme->dim);
    gfx_text(surface, x, top + 78, size, 1, theme->dim);

    gfx_fill_rect(surface,
                  (struct gfx_rect){x, top + 102, width, 1}, theme->border);

    if (preview_open) {
        gfx_text_tracked(surface, x, top + 112, "PREVIEW", 1, 2,
                         theme->dim);
        int32_t y = top + 132;
        for (int32_t line = 0; line < preview_count; line++) {
            gx_text_fit(surface, x, y, width, preview_lines[line], 1,
                         theme->text);
            y += 13;
        }
    } else if (directory) {
        gfx_text(surface, x, top + 116,
                 "Open to list this folder", 1, theme->dim);
    } else {
        gfx_text(surface, x, top + 116,
                 "No text preview for this file", 1, theme->dim);
    }
    (void)preview_name;
}

static void draw_dialogs(struct gfx_surface *surface, int32_t width,
                         int32_t height) {
    if (confirming) {
        gx_scrim(surface, theme);
        struct gfx_rect card = {width / 2 - 190, height / 2 - 92, 380, 184};
        char line[96];
        line[0] = '\0';
        append(line, sizeof(line), "This removes ");
        if (confirm_entry >= 0 && confirm_entry < entry_count) {
            append(line, sizeof(line), entries[confirm_entry].name);
        }
        gx_dialog(surface, card, "Delete permanently?", line,
                  "The data is removed through the VFS and cannot be recovered.",
                  theme);
        gx_dialog_button(surface,
                         (struct gfx_rect){card.x + card.w - 220,
                                           card.y + card.h - 48, 96, 30},
                         "Cancel", false, false, theme);
        gx_dialog_button(surface,
                         (struct gfx_rect){card.x + card.w - 112,
                                           card.y + card.h - 48, 96, 30},
                         "Delete", true, false, theme);
        return;
    }
    if (editing != EDIT_NONE) {
        gx_scrim(surface, theme);
        struct gfx_rect card = {width / 2 - 180, height / 2 - 74, 360, 148};
        gx_dialog(surface, card,
                  editing == EDIT_NEW_FOLDER ? "New folder" : "Rename item",
                  "Type a name and press Enter.",
                  "Escape cancels without changing the volume.", theme);
        struct gfx_rect field = {card.x + 22, card.y + 84, card.w - 44, 30};
        gx_search_field(surface, field, edit_text, true, theme);
        return;
    }
    if (menu_open) {
        struct gfx_rect menu = {menu_x, menu_y, 180, 4 * 26 + 8};
        gx_shadow(surface, menu, DS_RADIUS_CARD, 8, 110);
        gx_round(surface, menu, DS_RADIUS_CARD, theme->floating);
        gx_round_outline(surface, menu, DS_RADIUS_CARD, theme->border);
        static const char *items[] = {"Open", "Rename", "Copy", "Delete"};
        for (int32_t index = 0; index < 4; index++) {
            gx_menu_row(surface,
                        (struct gfx_rect){menu.x + 4, menu.y + 4 + index * 26,
                                          menu.w - 8, 25},
                        items[index], "", true, false, theme);
        }
    }
}

/* The one window of the application, kept as a file-static so the drawing
 * helpers do not need it passed through every call. */
static struct gx_window *files_window;

static void redraw(void) {
    struct gfx_surface *surface = &files_window->surface;
    int32_t width = files_window->width;
    int32_t height = files_window->height;
    gfx_fill(surface, theme->window);

    draw_header(surface, width);
    draw_sidebar(surface, height);
    int32_t left = SIDEBAR_W;
    int32_t right = info_open ? width - INFO_W : width;
    draw_crumb(surface, left, right - left);
    if (grid_view) {
        draw_grid(surface, left, right, height);
    } else {
        draw_list(surface, left, right, height);
    }
    if (info_open) {
        draw_info(surface, right, HEAD + CRUMB_H + 16, height);
    }

    /* The footer: the real result of the last operation. */
    gfx_fill_rect(surface,
                  (struct gfx_rect){0, height - FOOTER, width, FOOTER},
                  theme->header);
    gfx_fill_rect(surface, (struct gfx_rect){0, height - FOOTER, width, 1},
                  theme->border);
    gx_text_fit(surface, 16, height - 19, width - 260, status, 1,
                 status_bad ? theme->bad : theme->dim);
    char counts[32];
    counts[0] = '\0';
    append_number(counts, sizeof(counts), (uint64_t)visible_count());
    append(counts, sizeof(counts), " shown");
    gfx_text(surface, width - gfx_text_width(counts, 1) - 16, height - 19,
             counts, 1, theme->dim);

    draw_dialogs(surface, width, height);
    gx_present(files_window);
}

/* ---- input -------------------------------------------------------------- */

static void begin_edit(enum editing kind) {
    editing = kind;
    edit_length = 0;
    edit_text[0] = '\0';
    if (kind == EDIT_RENAME) {
        int32_t entry = visible_at(selected);
        if (entry >= 0) {
            copy_text(edit_text, sizeof(edit_text), entries[entry].name);
            edit_length = text_length(edit_text);
        }
    }
    printf("Files      : %s dialog\n",
           kind == EDIT_NEW_FOLDER ? "new folder" : "rename");
}

static void handle_key(const struct gx_event *event) {
    if (editing != EDIT_NONE) {
        if (event->key == 0x01) {
            editing = EDIT_NONE;
            return;
        }
        if (event->key == 0x0E) {
            if (edit_length > 0) {
                edit_length--;
                edit_text[edit_length] = '\0';
            }
            return;
        }
        if (event->key == 0x1C) {
            enum editing kind = editing;
            editing = EDIT_NONE;
            if (kind == EDIT_NEW_FOLDER) {
                create_folder();
            } else {
                rename_selected();
            }
            return;
        }
        char ch = (char)event->character;
        if (ch >= 32 && ch < 127 && edit_length < NAME_MAX_EDIT) {
            edit_text[edit_length++] = ch;
            edit_text[edit_length] = '\0';
        }
        return;
    }

    if (confirming) {
        if (event->key == 0x01) {
            confirming = false;
        } else if (event->key == 0x1C) {
            delete_selected();
        }
        return;
    }

    if (menu_open) {
        if (event->key == 0x01) {
            menu_open = false;
        }
        return;
    }

    switch (event->key) {
        case 0x01: /* Escape */
            if (search_focus || search_length > 0) {
                search_focus = false;
                search_length = 0;
                search[0] = '\0';
                selected = 0;
            } else if (info_open) {
                info_open = false;
            } else {
                return;
            }
            break;
        case 0x48: /* Up */
            if (selected > 0) {
                selected--;
                if (!grid_view) {
                    load_preview(visible_at(selected));
                }
            }
            break;
        case 0x50: /* Down */
            if (selected + 1 < visible_count()) {
                selected++;
                if (!grid_view) {
                    load_preview(visible_at(selected));
                }
            }
            break;
        case 0x4B: /* Left */
            if (grid_view && selected > 0) {
                selected--;
            }
            break;
        case 0x4D: /* Right */
            if (grid_view && selected + 1 < visible_count()) {
                selected++;
            }
            break;
        case 0x1C: /* Enter */
            open_selected();
            break;
        case 0x0E: /* Backspace */
            go_up();
            break;
        case 0x53: /* Delete */
            if (visible_at(selected) >= 0) {
                confirm_entry = visible_at(selected);
                confirming = true;
            }
            break;
        default:
            break;
    }

    char ch = (char)event->character;
    if (ch >= 'A' && ch <= 'Z') {
        ch = (char)(ch - 'A' + 'a');
    }
    if (ch == 'q' && !search_focus) {
        exit(0);
    } else if (ch == 'n') {
        begin_edit(EDIT_NEW_FOLDER);
    } else if (ch == 'r') {
        begin_edit(EDIT_RENAME);
    } else if (ch == 'c') {
        copy_selected();
    } else if (ch == 'x') {
        cut_selected();
    } else if (ch == 'v') {
        paste_clipboard();
    } else if (ch == 'i') {
        info_open = !info_open;
    } else if (ch == 'g') {
        grid_view = !grid_view;
        printf("Files      : %s view\n", grid_view ? "grid" : "list");
    } else if (ch == '/') {
        search_focus = true;
    } else if (ch == 0x7F && search_length > 0) {
        search_length--;
        search[search_length] = '\0';
    } else if (search_focus && ch >= 32 && ch < 127 &&
               search_length < SEARCH_MAX) {
        char lower = ch;
        search[search_length++] = lower;
        search[search_length] = '\0';
        selected = 0;
    }
}

static void handle_event(const struct gx_event *event) {
    if (event->type == ECHOS_GFX_EV_KEY && event->pressed) {
        handle_key(event);
        redraw();
        return;
    }
    if (event->type == ECHOS_GFX_EV_WHEEL) {
        int32_t rows = visible_count();
        if (event->pressed && scroll + 1 < rows) {
            scroll++;
        } else if (!event->pressed && scroll > 0) {
            scroll--;
        }
        redraw();
        return;
    }
    if (event->type == ECHOS_GFX_EV_MOVE) {
        int32_t hot = -1;
        if (event->x >= SIDEBAR_W && event->y >= HEAD + CRUMB_H &&
            event->y < files_window->height - FOOTER && !grid_view) {
            int32_t row = (event->y - (HEAD + CRUMB_H + 8)) / ROW + scroll;
            if (row >= 0 && row < visible_count()) {
                hot = row;
            }
        }
        int32_t place = -1;
        if (event->x < SIDEBAR_W && event->y >= HEAD + 30) {
            int32_t index = (event->y - (HEAD + 36)) / 34;
            if (index >= 0 && index < place_count) {
                place = index;
            }
        }
        if (hot != hot_row || place != hot_place) {
            hot_row = hot;
            hot_place = place;
            redraw();
        }
        return;
    }
    if (event->type != ECHOS_GFX_EV_BUTTON || !event->pressed) {
        return;
    }

    if (event->key == 2) {
        int32_t entry = visible_at(selected);
        if (event->x >= SIDEBAR_W && entry >= 0) {
            menu_open = true;
            menu_x = event->x;
            menu_y = event->y;
            menu_entry = selected;
            redraw();
        }
        return;
    }

    if (confirming) {
        int32_t width = files_window->width;
        int32_t height = files_window->height;
        struct gfx_rect cancel = {width / 2 + 190 - 220,
                                  height / 2 - 92 + 136, 96, 30};
        struct gfx_rect remove = {width / 2 + 190 - 112,
                                  height / 2 - 92 + 136, 96, 30};
        if (gx_hit(cancel, event->x, event->y)) {
            confirming = false;
        } else if (gx_hit(remove, event->x, event->y)) {
            delete_selected();
        }
        redraw();
        return;
    }

    if (menu_open) {
        struct gfx_rect menu = {menu_x, menu_y, 180, 4 * 26 + 8};
        if (gx_hit(menu, event->x, event->y)) {
            int32_t index = (event->y - menu.y - 4) / 26;
            selected = menu_entry;
            menu_open = false;
            if (index == 0) {
                open_selected();
            } else if (index == 1) {
                begin_edit(EDIT_RENAME);
            } else if (index == 2) {
                copy_selected();
            } else if (index == 3) {
                confirm_entry = menu_entry;
                confirming = true;
            }
        } else {
            menu_open = false;
        }
        redraw();
        return;
    }

    /* Toolbar. */
    int32_t width = files_window->width;
    int32_t right = width - 16;
    struct gfx_rect search_rect = {right - 200, 14, 200, 30};
    if (gx_hit(search_rect, event->x, event->y)) {
        search_focus = true;
        redraw();
        return;
    }
    right -= 212;
    struct gfx_rect info = {right - 32, 14, 32, 30};
    if (gx_hit(info, event->x, event->y)) {
        info_open = !info_open;
        redraw();
        return;
    }
    right -= 40;
    struct gfx_rect view = {right - 32, 14, 32, 30};
    if (gx_hit(view, event->x, event->y)) {
        grid_view = !grid_view;
        redraw();
        return;
    }

    if (event->x < SIDEBAR_W && event->y >= HEAD + 30) {
        int32_t index = (event->y - (HEAD + 36)) / 34;
        if (index >= 0 && index < place_count) {
            char path[PATH_MAX_LEN];
            if (places[index][0] == '/' && places[index][1] == '\0') {
                copy_text(path, sizeof(path), "/");
            } else {
                path[0] = '/';
                copy_text(path + 1, sizeof(path) - 1, places[index]);
            }
            search_length = 0;
            search[0] = '\0';
            search_focus = false;
            load_directory(path);
            redraw();
        }
        return;
    }

    if (event->x >= SIDEBAR_W && event->y >= HEAD + CRUMB_H &&
        event->y < files_window->height - FOOTER) {
        if (grid_view) {
            int32_t per_row = (width - SIDEBAR_W - 24) / GRID_CELL;
            if (per_row < 1) {
                per_row = 1;
            }
            int32_t column = (event->x - SIDEBAR_W - 12) / GRID_CELL;
            int32_t row = (event->y - (HEAD + CRUMB_H + 14)) / (GRID_CELL + 14);
            int32_t index = row * per_row + column;
            if (index >= 0 && index < visible_count()) {
                selected = index;
                load_preview(visible_at(selected));
            }
        } else {
            int32_t row = (event->y - (HEAD + CRUMB_H + 8)) / ROW + scroll;
            if (row >= 0 && row < visible_count()) {
                selected = row;
                load_preview(visible_at(selected));
            }
        }
        redraw();
    }
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;

    if (gx_connect() != 0) {
        printf("Files      : no graphics server (%d)\n", errno);
        return 1;
    }
    (void)gx_prefs_load(&prefs);
    if (prefs.light) {
        theme = &gx_light;
    }

    files_window = gx_open("Files", FILES_W, FILES_H);
    if (files_window == NULL) {
        printf("Files      : could not create its window (%d)\n", errno);
        return 1;
    }
    printf("Files      : window %ux%u, VFS browsing in ring 3\n", FILES_W,
           FILES_H);

    load_places();
    load_directory("/");
    redraw();

    for (;;) {
        struct gx_event event;
        while (gx_poll(files_window, &event) > 0) {
            if (event.type == ECHOS_GFX_EV_CLOSE) {
                gx_close(files_window);
                return 0;
            }
            handle_event(&event);
        }
        sleep_ms(6);
    }
}
