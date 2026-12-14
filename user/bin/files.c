/*
 * EchOS — Files.
 *
 * A real GUI application over the kernel's VFS through opendir()/readdir():
 * every row is a directory entry the filesystem really returned, and a path
 * that does not exist is reported as an error in the status line rather than
 * as an empty list that would look like an empty directory.
 *
 *   sidebar     the volume and up to nine top-level directories that really
 *               exist at "/", read with readdir() when the window opens
 *   toolbar     back, forward, parent, path, search, view mode and inspector
 *   list/grid   two real views of the same entries
 *   search      a filter over the names in the current directory
 *   preview     a text file opened and read through the VFS, plus size and
 *               type for every entry
 *   new folder  mkdir() with a name typed into a dialog
 *   rename      rename() within the current directory
 *   delete      a confirmation dialog, then unlink(), then a reload
 *   clipboard   copy files without overwriting any existing destination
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
#include <echos/string.h>

#define FILES_W      900
#define FILES_H      544
#define HEAD          62
#define SIDEBAR_W    180
#define FOOTER        32
#define ROW           38
#define GRID_CELL    112
#define INFO_W       222
#define LIST_TOP     (HEAD + 88)
#define GRID_TOP     (HEAD + 60)
#define PLACES_TOP   (HEAD + 94)
#define MAX_ENTRIES  128
#define MAX_PLACES    10
#define PATH_MAX_LEN 160
#define HISTORY_MAX   16
#define SEARCH_MAX    20
#define NAME_MAX_EDIT (ECHOS_DIRENT_NAME_MAX - 1)
#define PREVIEW_LINES 13
#define PREVIEW_BYTES 640
#define COPY_CHUNK   512

static struct gx_theme palette;
static const struct gx_theme *const theme = &palette;
static struct gx_prefs prefs;

static char current[PATH_MAX_LEN] = "/";
static char history[HISTORY_MAX][PATH_MAX_LEN];
static int32_t history_index = -1, history_count;
static bool quick_look;
static struct echos_dirent entries[MAX_ENTRIES];
static int32_t entry_count;
/* Selection and hover use filtered positions. Only visible_at() converts
 * one to a filesystem entry. Scroll is in whole lines in either view. */
static int32_t filtered[MAX_ENTRIES];
static int32_t filtered_count;
static int32_t selected;
static int32_t last_click = -1;
static uint64_t last_click_ms;
static bool sort_size;
static bool descending;
static bool partial;
static bool read_error;
static int32_t scroll;
static int32_t hot_row = -1;
static char status[96];
static bool status_bad;
static char places[MAX_PLACES][ECHOS_DIRENT_NAME_MAX];
static int32_t place_count;
static int32_t hot_place = -1;
static bool grid_view;
static bool info_open = true;
static bool search_focus;

static char search[SEARCH_MAX + 1];
static int32_t search_length;

static bool confirming;
static int32_t confirm_entry;

static bool menu_open;
static int32_t menu_x;
static int32_t menu_y;
static int32_t menu_hot = -1;

static enum editing {
    EDIT_NONE = 0,
    EDIT_NEW_FOLDER,
    EDIT_RENAME,
} editing;
static char edit_text[NAME_MAX_EDIT + 1];
static int32_t edit_length;

static char preview[PREVIEW_BYTES + 1];
static int32_t preview_length;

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

static bool join_path(char *out, uint32_t capacity, const char *directory,
                      const char *name) {
    int32_t length = text_length(directory);
    if ((uint32_t)(length + (length > 1) + text_length(name)) >= capacity) {
        set_status("Path too long", true);
        return false;
    }
    out[0] = '\0';
    append(out, capacity, directory);
    if (text_length(directory) > 1) {
        append(out, capacity, "/");
    }
    append(out, capacity, name);
    return true;
}

static char lower(char ch) {
    return ch >= 'A' && ch <= 'Z' ? (char)(ch - 'A' + 'a') : ch;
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
            if (lower(left) != search[index]) {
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

static int32_t visible_at(int32_t row) {
    return row >= 0 && row < filtered_count ? filtered[row] : -1;
}

static bool before(int32_t a, int32_t b) {
    const struct echos_dirent *left = &entries[a], *right = &entries[b];
    bool folder = left->type == ECHOS_DIRENT_DIRECTORY;
    if (folder != (right->type == ECHOS_DIRENT_DIRECTORY)) {
        return folder;
    }
    if (!folder && sort_size && left->size != right->size) {
        return descending ? left->size > right->size : left->size < right->size;
    }
    int32_t i = 0;
    while (left->name[i] && lower(left->name[i]) == lower(right->name[i])) {
        i++;
    }
    int32_t diff = lower(left->name[i]) - lower(right->name[i]);
    return descending && !sort_size ? diff > 0 : diff < 0;
}

static int32_t view_right(void) {
    return FILES_W - (info_open ? INFO_W : 0);
}

static int32_t columns(void) {
    return grid_view ? (view_right() - SIDEBAR_W - 24) / GRID_CELL : 1;
}

static int32_t page_lines(void) {
    return (FILES_H - FOOTER - (grid_view ? GRID_TOP : LIST_TOP)) /
           (grid_view ? GRID_CELL : ROW);
}

static int32_t line_count(void) {
    return (filtered_count + columns() - 1) / columns();
}

static void reveal_selection(void) {
    int32_t line = selected / columns();
    if (scroll > line_count() - page_lines()) {
        scroll = line_count() - page_lines();
    }
    if (scroll < 0) scroll = 0;
    if (line < scroll) scroll = line;
    if (line >= scroll + page_lines()) scroll = line - page_lines() + 1;
}

static void load_preview(int32_t entry);

static void select_row(int32_t row) {
    selected = row;
    last_click = -1;
    reveal_selection();
    if (info_open || quick_look) load_preview(visible_at(selected));
}

static void filter_entries(int32_t keep) {
    filtered_count = 0;
    hot_row = -1;
    for (int32_t i = 0; i < entry_count; i++) {
        if (!matches(&entries[i])) continue;
        int32_t at = filtered_count++;
        while (at > 0 && before(i, filtered[at - 1])) {
            filtered[at] = filtered[at - 1];
            at--;
        }
        filtered[at] = i;
    }
    int32_t row = 0;
    while (row < filtered_count && filtered[row] != keep) row++;
    select_row(row < filtered_count ? row : 0);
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

static bool read_directory(const char *path) {
    int directory = opendir(path);
    if (directory < 0) {
        char message[96] = "Cannot open ";
        append(message, sizeof(message), path);
        set_status(message, true);
        return false;
    }
    copy_text(current, sizeof(current), path);
    search_focus = false;
    search_length = 0;
    search[0] = '\0';
    scroll = 0;
    entry_count = 0;
    struct echos_dirent entry;
    int result;
    while ((result = readdir(directory, &entry)) == 1 && entry_count < MAX_ENTRIES) {
        entries[entry_count++] = entry;
    }
    partial = result == 1;
    read_error = result < 0;
    close(directory);
    if (current[1] == '\0') load_places();
    filter_entries(-1);
    set_status(read_error ? "Could not read all entries" :
               partial ? "Showing only the first 128 entries" :
               "Space   Quick Look        Enter   Open        G   View        I   Details",
               partial || read_error);
    printf("Files      : %d items in %s\n", entry_count, current);
    return true;
}

/* Refreshing after an edit leaves forward history intact. A new branch
 * is recorded only when the destination could actually be opened. */
static void load_directory(const char *path) {
    if (!read_directory(path)) return;
    if (history_index >= 0 && strcmp(current, history[history_index]) == 0) return;
    if (history_index == HISTORY_MAX - 1) {
        for (int i = 1; i < HISTORY_MAX; i++) {
            copy_text(history[i - 1], PATH_MAX_LEN, history[i]);
        }
        history_index--;
    }
    copy_text(history[++history_index], PATH_MAX_LEN, current);
    history_count = history_index + 1;
}

static void navigate(int32_t delta) {
    int32_t next = history_index + delta;
    if (next >= 0 && next < history_count && read_directory(history[next])) {
        history_index = next;
        printf("Files      : history %s\n", current);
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
    if (entries[entry].type == ECHOS_DIRENT_DIRECTORY) {
        if (join_path(path, sizeof(path), current, entries[entry].name)) load_directory(path);
        return;
    }
    search_focus = false;
    info_open = true;
    select_row(selected);
    char message[96];
    message[0] = '\0';
    append(message, sizeof(message), "preview: ");
    append(message, sizeof(message), entries[entry].name);
    set_status(message, false);
}

static void load_preview(int32_t entry) {
    preview_length = 0;
    if (entry < 0 || entry >= entry_count) {
        return;
    }
    if (entries[entry].type == ECHOS_DIRENT_DIRECTORY) {
        return;
    }
    char path[PATH_MAX_LEN];
    if (!join_path(path, sizeof(path), current, entries[entry].name)) return;
    int file = open(path, O_RDONLY);
    if (file < 0) {
        return;
    }
    int got = (int)read(file, preview, PREVIEW_BYTES);
    close(file);
    if (got <= 0) return;
    for (int i = 0; i < got; i++) {
        if (!preview[i]) return; /* Binary file. */
        if (preview[i] != '\n' && (preview[i] < 32 || preview[i] >= 127)) {
            preview[i] = ' ';
        }
    }
    preview[got] = '\0';
    preview_length = got;
}

/* Both views use the same read, but wrap at their own pixel widths. */
static void draw_preview(struct gfx_surface *s, int x, int y, int width, int step) {
    int pos = 0;
    for (int line = 0; pos < preview_length && line < PREVIEW_LINES; line++) {
        int start = pos, space = -1, used = 0;
        while (pos < preview_length && preview[pos] != '\n') {
            char glyph[] = {preview[pos], '\0'};
            used += gx_text_width(glyph, 1);
            if (used > width && pos > start) break;
            if (preview[pos] == ' ') space = pos;
            pos++;
        }
        if (pos < preview_length && preview[pos] != '\n' &&
            preview[pos] != ' ' && space > start) pos = space;
        char end = preview[pos];
        preview[pos] = '\0';
        gx_text(s, x, y + line * step, preview + start, 1, theme->text);
        preview[pos] = end;
        if (end == '\n' || end == ' ') pos++;
    }
}

static void create_folder(void) {
    if (edit_length == 0) {
        return;
    }
    char path[PATH_MAX_LEN];
    if (!join_path(path, sizeof(path), current, edit_text)) return;
    if (mkdir(path) != 0) {
        set_status("mkdir failed: the name is not available", true);
    } else {
        char message[96];
        message[0] = '\0';
        append(message, sizeof(message), "created ");
        append(message, sizeof(message), edit_text);
        load_directory(current);
        set_status(message, false);
    }
}

static void rename_selected(void) {
    int32_t entry = visible_at(selected);
    if (entry < 0 || entry >= entry_count || edit_length == 0) {
        return;
    }
    char from[PATH_MAX_LEN];
    char to[PATH_MAX_LEN];
    if (!join_path(from, sizeof(from), current, entries[entry].name)) return;
    if (!join_path(to, sizeof(to), current, edit_text)) return;
    if (rename(from, to) != 0) {
        set_status("rename failed: the name is not available", true);
    } else {
        char message[96];
        message[0] = '\0';
        append(message, sizeof(message), "renamed to ");
        append(message, sizeof(message), edit_text);
        load_directory(current);
        set_status(message, false);
    }
}

static void delete_selected(void) {
    if (confirm_entry < 0 || confirm_entry >= entry_count) {
        return;
    }
    char path[PATH_MAX_LEN];
    if (!join_path(path, sizeof(path), current, entries[confirm_entry].name)) return;
    int result = entries[confirm_entry].type == ECHOS_DIRENT_DIRECTORY
                     ? rmdir(path)
                     : unlink(path);
    char message[96];
    message[0] = '\0';
    if (result != 0) {
        append(message, sizeof(message), "delete failed: ");
        append(message, sizeof(message),
               errno == ENOTEMPTY ? "directory is not empty"
                                  : "the filesystem refused it");
        set_status(message, true);
    } else {
        append(message, sizeof(message), "deleted ");
        append(message, sizeof(message), entries[confirm_entry].name);
        load_directory(current);
        set_status(message, false);
    }
}

static bool copy_file(const char *from, const char *to) {
    int source = open(from, O_RDONLY);
    if (source < 0) {
        return false;
    }
    int target = open(to, O_WRONLY | O_CREAT | O_EXCL);
    if (target < 0) {
        int error = errno;
        close(source);
        errno = error;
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
    if (close(target) < 0) ok = false;
    if (!ok) {
        /* O_EXCL guarantees the destination was created by this copy. */
        (void)unlink(to);
        errno = EIO;
    }
    return ok;
}

static void store_selection(bool cut) {
    int32_t entry = visible_at(selected);
    if (entry < 0) return;
    if (!cut && entries[entry].type == ECHOS_DIRENT_DIRECTORY) {
        set_status("Only files can be copied", true);
        return;
    }
    if (!join_path(clipboard_path, sizeof(clipboard_path), current,
                   entries[entry].name)) return;
    copy_text(clipboard_name, sizeof(clipboard_name), entries[entry].name);
    clipboard_has = true;
    clipboard_cut = cut;
    char message[96] = "";
    append(message, sizeof(message), cut ? "Cut " : "Copied ");
    append(message, sizeof(message), entries[entry].name);
    set_status(message, false);
}

static void paste_clipboard(void) {
    if (!clipboard_has) {
        set_status("nothing to paste", true);
        return;
    }
    char target[PATH_MAX_LEN];
    if (!join_path(target, sizeof(target), current, clipboard_name)) return;
    if (strcmp(clipboard_path, target) == 0) {
        set_status("Already in this folder", true);
        return;
    }
    bool ok;
    if (clipboard_cut) {
        ok = rename(clipboard_path, target) == 0;
    } else {
        ok = copy_file(clipboard_path, target);
    }
    if (!ok) {
        set_status(errno == EEXIST ? "An item with that name already exists" :
                   errno == EXDEV ? "Cannot move across folders. Copy the file instead." :
                   clipboard_cut ? "Move failed" : "Copy failed", true);
        return;
    }
    char message[96];
    message[0] = '\0';
    append(message, sizeof(message), clipboard_cut ? "moved " : "copied ");
    append(message, sizeof(message), clipboard_name);
    append(message, sizeof(message), " here");
    clipboard_has = false;
    load_directory(current);
    set_status(message, false);
}

/* ---- drawing ------------------------------------------------------------ */

/* Geometry is shared by painting, hover and activation. */
enum control { BACK, FORWARD, UP, NEW_FOLDER, SEARCH, LIST, GRID, INFO, SORT_NAME, SORT_SIZE,
               CONTROL_COUNT };
static const struct gfx_rect controls[CONTROL_COUNT] = {
    [BACK] = {SIDEBAR_W + 10, 16, 28, 30},
    [FORWARD] = {SIDEBAR_W + 40, 16, 28, 30},
    [UP] = {SIDEBAR_W + 72, 16, 30, 30},
    [NEW_FOLDER] = {14, HEAD + 14, SIDEBAR_W - 28, 34},
    [SEARCH] = {FILES_W - 234, 14, 216, 34},
    [LIST] = {FILES_W - 350, 16, 32, 30},
    [GRID] = {FILES_W - 315, 16, 32, 30},
    [INFO] = {FILES_W - 276, 16, 32, 30},
    [SORT_NAME] = {SIDEBAR_W + 18, HEAD + 51, 96, 28},
    [SORT_SIZE] = {0, HEAD + 51, 82, 28},
};
static int32_t hot_control = -1;

static struct gfx_rect control_rect(int32_t id) {
    struct gfx_rect r = controls[id];
    if (id == SORT_SIZE) r.x = view_right() - 98;
    return r;
}

static struct gfx_rect place_rect(int32_t index) {
    return (struct gfx_rect){10, PLACES_TOP + index * 32, SIDEBAR_W - 20, 30};
}

static struct gfx_rect entry_rect(int32_t row) {
    int32_t line = row / columns() - scroll;
    int32_t width = view_right() - SIDEBAR_W - 24;
    if (grid_view) {
        int32_t step = width / columns();
        return (struct gfx_rect){SIDEBAR_W + 12 + row % columns() * step,
                                GRID_TOP + line * GRID_CELL, step - 4, GRID_CELL - 5};
    }
    return (struct gfx_rect){SIDEBAR_W + 10, LIST_TOP + line * ROW, width, ROW - 2};
}

static const char *kind_of(const struct echos_dirent *item) {
    if (item->type == ECHOS_DIRENT_DIRECTORY) return "Folder";
    int32_t length = text_length(item->name);
    if (length >= 4) {
        const char *ext = item->name + length - 4;
        if (strcmp(ext, ".ELF") == 0) return "Program";
        if (strcmp(ext, ".TXT") == 0) return "Text";
        if (strcmp(ext, ".CFG") == 0) return "Config";
    }
    return "File";
}

static void draw_item_icon(struct gfx_surface *s, int32_t x, int32_t y,
                           int32_t unit, const struct echos_dirent *item) {
    if (item->type == ECHOS_DIRENT_DIRECTORY) {
        gx_round(s, (struct gfx_rect){x, y + 2*unit, 7*unit, 6*unit}, unit, 0x259BE7);
        gx_round(s, (struct gfx_rect){x, y + 4*unit, 16*unit, 10*unit}, unit, 0x259BE7);
        gfx_fill_rect(s, (struct gfx_rect){x + unit, y + 5*unit, 14*unit, 3*unit}, 0xE3F2FF);
        struct gfx_rect front = {x, y + 6*unit, 16*unit, 8*unit};
        gx_round(s, front, unit, 0x48B9FA);
        gfx_gradient_vertical(s, (struct gfx_rect){x, front.y + unit, front.w, 6*unit},
                              0x7AD9FF, 0x42ACF5);
        return;
    }
    bool program = strcmp(kind_of(item), "Program") == 0;
    uint32_t ink = program ? theme->violet : theme->mint;
    if (unit > 1) {
        gx_round(s, (struct gfx_rect){x, y, 16*unit, 16*unit}, 4*unit,
                 gfx_blend(theme->window, ink, 36));
    }
    gx_icon(s, x, y, 16*unit, program ? GX_ICON_TERMINAL : GX_ICON_FILE, ink);
}

static void draw_header(struct gfx_surface *s) {
    gfx_fill_rect(s, (struct gfx_rect){0, 0, FILES_W, HEAD}, theme->header);
    gfx_fill_rect(s, (struct gfx_rect){0, HEAD - 1, FILES_W, 1}, theme->border);
    gx_app_icon(s, 18, 14, 34, GX_ICON_FOLDER);
    gx_text(s, 64, 23, "Files", 2, theme->text);
    for (int button = BACK; button <= UP; button++) {
        struct gfx_rect r = controls[button];
        bool enabled = button == BACK ? history_index > 0 :
                       button == FORWARD ? history_index + 1 < history_count : current[1] != 0;
        uint32_t ink = enabled ? theme->text : theme->border;
        if (enabled && hot_control == button) gx_round(s, r, 7, theme->hot);
        if (button == UP) {
            gfx_line(s, r.x + 9, 32, r.x + 15, 26, 2, ink);
            gfx_line(s, r.x + 15, 26, r.x + 21, 32, 2, ink);
            gfx_line(s, r.x + 15, 26, r.x + 15, 38, 2, ink);
        } else {
            gx_icon(s, r.x + 6, r.y + 7, 16,
                    button == BACK ? GX_ICON_BACK : GX_ICON_CHEVRON, ink);
        }
    }
    int32_t start = SIDEBAR_W + 116;
    gx_text_fit(s, start, 27, controls[LIST].x - start - 8,
                current[1] ? current : "EchOS  /", 1, theme->dim);
    gx_icon_button(s, controls[LIST], GX_ICON_LIST, hot_control == LIST,
                   !grid_view, theme);
    gx_icon_button(s, controls[GRID], GX_ICON_GRID, hot_control == GRID,
                   grid_view, theme);
    gx_icon_button(s, controls[INFO], GX_ICON_INFO, hot_control == INFO,
                   info_open, theme);
    gx_search_field(s, controls[SEARCH], search, "Search this folder",
                    search_focus, theme);
}

static void draw_sidebar(struct gfx_surface *s) {
    gfx_fill_rect(s, (struct gfx_rect){0, HEAD, SIDEBAR_W, FILES_H - HEAD},
                  gfx_blend(theme->surface, theme->accent, 12));
    gfx_fill_rect(s, (struct gfx_rect){SIDEBAR_W - 1, HEAD, 1, FILES_H - HEAD},
                  theme->border);
    struct gfx_rect button = controls[NEW_FOLDER];
    gx_round(s, button, 8, hot_control == NEW_FOLDER ? theme->hot : theme->header);
    gx_round_outline(s, button, 8, theme->border);
    gx_icon(s, button.x + 14, button.y + 9, 16, GX_ICON_PLUS, theme->accent_bright);
    gx_bold(s, button.x + 42, button.y + 13, "New folder", theme->text);
    gx_bold(s, 20, HEAD + 68, "Locations", theme->dim);
    for (int32_t i = 0; i < place_count; i++) {
        int32_t len = text_length(places[i]);
        bool active = i == 0 ? !current[1] :
            strncmp(current + 1, places[i], len) == 0 &&
            (!current[len + 1] || current[len + 1] == '/');
        gx_sidebar_item(s, place_rect(i), i == 0 ? GX_ICON_DISK : GX_ICON_FOLDER,
                        i == 0 ? "EchOS" : places[i], active, i == hot_place, theme);
    }
}

static void draw_sort(struct gfx_surface *s, int32_t id, const char *label) {
    struct gfx_rect r = control_rect(id);
    bool active = sort_size == (id == SORT_SIZE);
    if (hot_control == id) gx_round(s, r, 6, theme->hot);
    gx_bold(s, r.x + 6, r.y + 10, label,
                     active ? theme->accent_bright : theme->dim);
    if (active) {
        int32_t x = r.x + 50, y = r.y + (descending ? 12 : 16);
        int32_t tip = y + (descending ? 4 : -4);
        gfx_line(s, x, y, x + 4, tip, 1, theme->accent_bright);
        gfx_line(s, x + 4, tip, x + 8, y, 1, theme->accent_bright);
    }
}

static void draw_entries(struct gfx_surface *s) {
    int32_t right = view_right();
    int32_t left = SIDEBAR_W + 22;
    const char *title = "EchOS";
    for (int32_t i = 0; current[i]; i++) {
        if (current[i] == '/' && current[i + 1]) title = current + i + 1;
    }
    gx_text_fit(s, left, HEAD + 20, right - left - 142,
                search_length ? "Search results" : title, 2, theme->text);
    char count[32] = "";
    append_number(count, sizeof(count), filtered_count);
    append(count, sizeof(count), filtered_count == 1 ? " item" : " items");
    gx_text(s, right - 24 - gx_text_width(count, 1), HEAD + 24, count, 1, theme->dim);
    if (!grid_view) {
        draw_sort(s, SORT_NAME, "Name");
        gx_bold(s, right - 208, HEAD + 61, "Kind", theme->dim);
        draw_sort(s, SORT_SIZE, "Size");
        gfx_fill_rect(s, (struct gfx_rect){left, LIST_TOP - 7, right - left - 20, 1},
                      theme->border);
    }
    if (!filtered_count) {
        int32_t cx = (SIDEBAR_W + right) / 2;
        const char *msg = read_error ? "Could not read folder" :
                          search_length ? "No matches in this folder" : "This folder is empty";
        gx_icon(s, cx - 24, 256, 48, search_length ? GX_ICON_SEARCH : GX_ICON_FOLDER,
                theme->dim);
        gx_text(s, cx - gx_text_width(msg, 1) / 2, 326, msg, 1, theme->dim);
        return;
    }
    int32_t end = (scroll + page_lines()) * columns();
    for (int32_t row = scroll * columns(); row < end && row < filtered_count; row++) {
        const struct echos_dirent *item = &entries[visible_at(row)];
        struct gfx_rect r = entry_rect(row);
        bool highlight = row == selected && !grid_view;
        if (row == selected) {
            gx_round(s, r, 7, highlight ? 0x076BDD : gfx_blend(theme->window, theme->accent, 48));
        } else if (row == hot_row) {
            gx_round(s, r, 7, theme->hot);
        } else if (!grid_view && (row & 1)) {
            gx_round(s, r, 6, gfx_blend(theme->window, theme->dim, 15));
        }
        if (grid_view) {
            draw_item_icon(s, r.x + r.w / 2 - 24, r.y + 12, 3, item);
            int32_t width = gx_text_width(item->name, 1);
            if (width <= r.w - 12) {
                gx_text(s, r.x + (r.w - width) / 2, r.y + 76, item->name, 1, theme->text);
            } else {
                int32_t split = text_length(item->name);
                char first[ECHOS_DIRENT_NAME_MAX];
                copy_text(first, sizeof(first), item->name);
                while (split && gx_text_width(first, 1) > r.w - 12) first[--split] = '\0';
                gx_text(s, r.x + 6, r.y + 72, first, 1, theme->text);
                gx_text_fit(s, r.x + 6, r.y + 86, r.w - 12, item->name + split,
                            1, theme->text);
            }
        } else {
            draw_item_icon(s, r.x + 14, r.y + 10, 1, item);
            gx_text_fit(s, r.x + 42, r.y + 14, right - 222 - r.x - 42,
                        item->name, 1, highlight ? 0xFFFFFF : theme->text);
            gx_text(s, right - 208, r.y + 14, kind_of(item), 1, highlight ? 0xFFFFFF : theme->dim);
            char size[32] = "-";
            if (item->type != ECHOS_DIRENT_DIRECTORY) {
                format_size(size, sizeof(size), item->size);
            }
            gx_text(s, right - 24 - gx_text_width(size, 1), r.y + 14,
                     size, 1, highlight ? 0xFFFFFF : theme->dim);
        }
    }
    if (line_count() > page_lines()) {
        int32_t top = grid_view ? GRID_TOP : LIST_TOP;
        int32_t track = FILES_H - FOOTER - top - 10;
        struct gfx_rect thumb = {right - 8, top + track * scroll / line_count(),
                                 4, track * page_lines() / line_count()};
        gx_round(s, thumb, 2, theme->dim);
    }
}

static void draw_info(struct gfx_surface *s) {
    int32_t left = view_right(), x = left + 18;
    int32_t width = INFO_W - 36;
    gfx_fill_rect(s, (struct gfx_rect){left, HEAD, INFO_W, FILES_H - HEAD},
                  theme->surface);
    gfx_fill_rect(s, (struct gfx_rect){left, HEAD, 1, FILES_H - HEAD}, theme->border);
    gx_bold(s, x, HEAD + 24, "Details", theme->dim);
    int32_t entry = visible_at(selected);
    if (entry < 0) {
        gx_text(s, x, HEAD + 60, "No selection", 1, theme->dim);
        return;
    }
    const struct echos_dirent *item = &entries[entry];
    draw_item_icon(s, left + INFO_W / 2 - 32, HEAD + 54, 4, item);
    gx_text_fit(s, x, HEAD + 142, width, item->name, 1, theme->text);
    gx_text(s, x, HEAD + 166, kind_of(item), 1, theme->dim);
    bool folder = item->type == ECHOS_DIRENT_DIRECTORY;
    if (!folder) {
        char size[32];
        format_size(size, sizeof(size), item->size);
        gx_text(s, x + width - gx_text_width(size, 1), HEAD + 166, size, 1, theme->dim);
    }
    gfx_fill_rect(s, (struct gfx_rect){x, HEAD + 195, width, 1}, theme->border);
    if (preview_length) {
        gx_bold(s, x, HEAD + 216, "Preview", theme->dim);
        draw_preview(s, x, HEAD + 244, width, 15);
    } else {
        gx_text(s, x, HEAD + 216, folder ? "Enter to open folder" :
                 item->size == 0 ? "Empty file" : "No text preview", 1, theme->dim);
    }
}

#define MENU_W 180
#define MENU_H 112
static const struct gfx_rect dialog = {170, 180, 560, 184};
static const struct gfx_rect cancel_button = {510, 316, 96, 30};
static const struct gfx_rect accept_button = {618, 316, 96, 30};

static struct gfx_rect menu_rect(int32_t index) {
    return (struct gfx_rect){menu_x + 4, menu_y + 4 + index * 26, MENU_W - 8, 25};
}

static void draw_dialogs(struct gfx_surface *s) {
    if (confirming || editing != EDIT_NONE) {
        gx_scrim(s, theme);
        bool create = editing == EDIT_NEW_FOLDER;
        if (confirming) {
            gx_dialog(s, dialog, "Delete permanently?", entries[confirm_entry].name,
                      "This action cannot be undone.", theme);
        } else {
            gx_dialog(s, dialog, create ? "New folder" : "Rename item",
                      "Name", NULL, theme);
            struct gfx_rect field = {dialog.x + 22, dialog.y + 76, dialog.w - 44, 34};
            gx_round(s, field, 8, theme->button);
            gx_round_outline(s, field, 8, theme->accent);
            int32_t start = 0;
            while (gx_text_width(edit_text + start, 1) > field.w - 20) start++;
            gx_text(s, field.x + 10, field.y + 13, edit_text + start, 1, theme->text);
            gfx_fill_rect(s, (struct gfx_rect){field.x + 11 + gx_text_width(edit_text + start, 1),
                                               field.y + 10, 1, 14}, theme->accent);
        }
        gx_dialog_button(s, cancel_button, "Cancel", false, false, theme);
        struct gx_theme action = *theme;
        if (confirming) action.accent = 0xBB354F;
        gx_dialog_button(s, accept_button, confirming ? "Delete" : create ? "Create" : "Rename",
                         true, false, &action);
    } else if (menu_open) {
        struct gfx_rect menu = {menu_x, menu_y, MENU_W, MENU_H};
        gx_shadow(s, menu, DS_RADIUS_CARD, 8, 110);
        gx_round(s, menu, DS_RADIUS_CARD, theme->floating);
        gx_round_outline(s, menu, DS_RADIUS_CARD, theme->border);
        static const char *items[] = {"Open", "Rename", "Copy", "Delete"};
        static const char *keys[] = {"Enter", "R", "C", "Del"};
        for (int32_t i = 0; i < 4; i++) {
            gx_menu_row(s, menu_rect(i), items[i], keys[i], true, menu_hot == i, theme);
        }
    }
}

static struct gx_window *files_window;

static void redraw(void) {
    struct gfx_surface *s = &files_window->surface;
    gfx_fill(s, theme->window);
    draw_header(s);
    draw_sidebar(s);
    draw_entries(s);
    if (info_open) draw_info(s);
    int32_t y = FILES_H - FOOTER;
    gfx_fill_rect(s, (struct gfx_rect){0, y, FILES_W, FOOTER}, theme->header);
    gfx_fill_rect(s, (struct gfx_rect){0, y, FILES_W, 1}, theme->border);
    gx_text_fit(s, 18, y + 12, FILES_W - 270, status, 1,
                status_bad ? theme->bad : theme->dim);
    const char *hint = partial ? "First 128 entries only" :
                       search_focus ? "Esc  Clear search" :
                       clipboard_has ? "V  Paste" : "Right-click for actions";
    gx_text(s, FILES_W - gx_text_width(hint, 1) - 18, y + 12, hint, 1, theme->dim);
    if (quick_look && visible_at(selected) >= 0) {
        const struct echos_dirent *item = &entries[visible_at(selected)];
        struct gfx_rect card = {182, 84, 536, 376};
        gx_scrim(s, theme);
        gx_round(s, card, 16, theme->window);
        gx_round_outline(s, card, 16, theme->border);
        gx_text_fit(s, 210, 115, 480, item->name, 2, theme->text);
        draw_item_icon(s, 214, 178, 6, item);
        gx_bold(s, 214, 292, kind_of(item), theme->dim);
        if (item->type != ECHOS_DIRENT_DIRECTORY) {
            char size[32];
            format_size(size, sizeof(size), item->size);
            gx_text(s, 214, 315, size, 1, theme->dim);
        }
        if (preview_length) {
            draw_preview(s, 362, 170, 328, 18);
        } else {
            gx_text(s, 362, 170, item->type == ECHOS_DIRENT_DIRECTORY ?
                    "Press Enter to browse this folder" : "No text preview", 1, theme->dim);
        }
        gx_text(s, 210, 424, "Arrow keys to browse     Space or Esc to close", 1, theme->dim);
    }
    draw_dialogs(s);
    gx_present(files_window);
}

/* ---- input -------------------------------------------------------------- */

static void begin_edit(enum editing kind) {
    int32_t entry = visible_at(selected);
    if (kind == EDIT_RENAME && entry < 0) return;
    editing = kind;
    copy_text(edit_text, sizeof(edit_text), kind == EDIT_RENAME ? entries[entry].name : "");
    edit_length = text_length(edit_text);
    printf("Files      : %s dialog\n", kind == EDIT_NEW_FOLDER ? "new folder" : "rename");
}

static void accept_dialog(void) {
    if (confirming) {
        confirming = false;
        delete_selected();
    } else if (edit_length > 0) {
        if (editing == EDIT_NEW_FOLDER) create_folder();
        else rename_selected();
        editing = EDIT_NONE;
    }
}

static void toggle_info(void) {
    info_open = !info_open;
    hot_row = -1;
    select_row(selected);
}

static void set_grid(bool grid) {
    grid_view = grid;
    hot_row = -1;
    scroll = 0;
    reveal_selection();
    printf("Files      : %s view\n", grid_view ? "grid" : "list");
}

static void confirm_delete(void) {
    confirm_entry = visible_at(selected);
    confirming = confirm_entry >= 0;
}

static void handle_key(const struct gx_event *e) {
    last_click = -1;
    char ch = (char)e->character;
    if (quick_look) {
        if (e->key == 0x01 || e->key == 0x39 || e->key == 0x1C) {
            quick_look = false;
            if (e->key == 0x1C) open_selected();
            return;
        }
        if (e->key != 0x48 && e->key != 0x50 && e->key != 0x4B && e->key != 0x4D) return;
    }
    if (menu_open) {
        if (e->key == 0x01) menu_open = false;
        return;
    }
    if (editing != EDIT_NONE || confirming) {
        if (e->key == 0x01) {
            editing = EDIT_NONE;
            confirming = false;
        } else if (e->key == 0x1C) {
            accept_dialog();
        } else if (editing != EDIT_NONE) {
            if (e->key == 0x0E && edit_length > 0) {
                edit_text[--edit_length] = '\0';
            } else if (ch >= 32 && ch < 127 && ch != '/' && ch != '\\' &&
                       edit_length < NAME_MAX_EDIT) {
                edit_text[edit_length++] = ch;
                edit_text[edit_length] = '\0';
            }
        }
        return;
    }
    if ((e->mods & 8u) && (e->key == 0x4B || e->key == 0x4D) && !quick_look) {
        navigate(e->key == 0x4B ? -1 : 1);
        return;
    }
    if (e->key == 0x01) {
        if (search_focus || search_length) {
            search_focus = false;
            search[0] = '\0';
            search_length = 0;
            filter_entries(visible_at(selected));
        } else if (info_open) {
            toggle_info();
        }
        return;
    }
    if (search_focus && (e->key == 0x0E || e->key == 0x53 ||
                         (ch >= 32 && ch < 127))) {
        if (e->key == 0x0E || e->key == 0x53) {
            if (search_length > 0) search_length--;
        } else if (search_length < SEARCH_MAX) {
            search[search_length++] = lower(ch);
        }
        search[search_length] = '\0';
        filter_entries(-1);
        printf("Files      : %d search results\n", filtered_count);
        return;
    }
    int32_t next = selected;
    switch (e->key) {
        case 0x39:
            if (visible_at(selected) >= 0) {
                quick_look = true;
                load_preview(visible_at(selected));
                printf("Files      : Quick Look %s\n", entries[visible_at(selected)].name);
            }
            return;
        case 0x48: next -= columns(); break;
        case 0x50: next += columns(); break;
        case 0x4B: if (grid_view || quick_look) next--; break;
        case 0x4D: if (grid_view || quick_look) next++; break;
        case 0x47: next = 0; break;
        case 0x4F: next = filtered_count - 1; break;
        case 0x49: next -= columns() * page_lines(); break;
        case 0x51: next += columns() * page_lines(); break;
        case 0x1C: open_selected(); return;
        case 0x0E: go_up(); return;
        case 0x53: confirm_delete(); return;
        default:
            switch (lower(ch)) {
                case 'q': exit(0); break;
                case 'n': begin_edit(EDIT_NEW_FOLDER); break;
                case 'r': begin_edit(EDIT_RENAME); break;
                case 'c': store_selection(false); break;
                case 'x': store_selection(true); break;
                case 'v': paste_clipboard(); break;
                case 'i': toggle_info(); break;
                case 'g': set_grid(!grid_view); break;
                case '/': search_focus = true; break;
            }
            return;
    }
    if (next < 0) next = 0;
    if (next >= filtered_count) next = filtered_count - 1;
    if (next >= 0) select_row(next);
}

static int32_t menu_at(int32_t x, int32_t y) {
    for (int32_t i = 0; i < 4; i++) {
        if (gx_hit(menu_rect(i), x, y)) return i;
    }
    return -1;
}

static int32_t row_at(int32_t x, int32_t y) {
    int32_t end = (scroll + page_lines()) * columns();
    for (int32_t row = scroll * columns(); row < end && row < filtered_count; row++) {
        if (gx_hit(entry_rect(row), x, y)) return row;
    }
    return -1;
}

static int32_t place_at(int32_t x, int32_t y) {
    for (int32_t i = 0; i < place_count; i++) {
        if (gx_hit(place_rect(i), x, y)) return i;
    }
    return -1;
}

static int32_t control_at(int32_t x, int32_t y) {
    for (int32_t i = 0; i < (grid_view ? SORT_NAME : CONTROL_COUNT); i++) {
        if (gx_hit(control_rect(i), x, y)) return i;
    }
    return -1;
}

static void handle_click(const struct gx_event *e) {
    int32_t x = e->x, y = e->y;
    if (quick_look) { quick_look = false; return; }
    int32_t prior = last_click;
    last_click = -1;
    if (confirming || editing != EDIT_NONE) {
        if (e->key != 1) return;
        if (gx_hit(cancel_button, x, y)) {
            confirming = false;
            editing = EDIT_NONE;
        } else if (gx_hit(accept_button, x, y)) {
            accept_dialog();
        }
        return;
    }
    if (menu_open) {
        menu_open = false;
        if (e->key == 1) {
            switch (menu_at(x, y)) {
                case 0: open_selected(); break;
                case 1: begin_edit(EDIT_RENAME); break;
                case 2: store_selection(false); break;
                case 3: confirm_delete(); break;
            }
        }
        return;
    }
    search_focus = false;
    int32_t row = row_at(x, y);
    if (row >= 0) {
        select_row(row);
        if (e->key == 2) {
            menu_open = true;
            menu_hot = -1;
            menu_x = x + MENU_W > FILES_W ? FILES_W - MENU_W : x;
            menu_y = y + MENU_H > FILES_H ? FILES_H - MENU_H : y;
        } else if (e->key == 1) {
            uint64_t now = uptime_ms();
            if (row == prior && now - last_click_ms <= 450) {
                open_selected();
            } else {
                last_click = row;
                last_click_ms = now;
            }
        }
        return;
    }
    if (e->key != 1) return;
    int32_t place = place_at(x, y);
    if (place >= 0) {
        char path[PATH_MAX_LEN] = "/";
        if (place > 0) append(path, sizeof(path), places[place]);
        load_directory(path);
        return;
    }
    int32_t control = control_at(x, y);
    switch (control) {
        case BACK: navigate(-1); break;
        case FORWARD: navigate(1); break;
        case UP: go_up(); break;
        case NEW_FOLDER: begin_edit(EDIT_NEW_FOLDER); break;
        case SEARCH: search_focus = true; break;
        case LIST: set_grid(false); break;
        case GRID: set_grid(true); break;
        case INFO: toggle_info(); break;
        case SORT_NAME:
        case SORT_SIZE: {
            bool size = control == SORT_SIZE;
            descending = sort_size == size ? !descending : size;
            sort_size = size;
            filter_entries(visible_at(selected));
            break;
        }
    }
}

static bool dirty;
static void handle_event(const struct gx_event *e) {
    if (e->type == ECHOS_GFX_EV_KEY && e->pressed) {
        handle_key(e);
    } else if (e->type == ECHOS_GFX_EV_BUTTON && e->pressed) {
        handle_click(e);
    } else if (quick_look || confirming || editing != EDIT_NONE) {
        return;
    } else if (e->type == ECHOS_GFX_EV_WHEEL && !menu_open) {
        int32_t next = scroll + (e->pressed ? 1 : -1);
        if (next < 0 || next + page_lines() > line_count()) return;
        scroll = next;
        last_click = -1;
        hot_row = row_at(e->x, e->y);
    } else if (e->type == ECHOS_GFX_EV_MOVE) {
        if (menu_open) {
            int32_t hot = menu_at(e->x, e->y);
            if (hot == menu_hot) return;
            menu_hot = hot;
        } else {
            int32_t row = row_at(e->x, e->y);
            int32_t place = place_at(e->x, e->y);
            int32_t control = control_at(e->x, e->y);
            if (hot_row == row && hot_place == place && hot_control == control) return;
            hot_row = row;
            hot_place = place;
            hot_control = control;
        }
    } else {
        return;
    }
    dirty = true;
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
    palette = gx_theme_for(&prefs);

    files_window = gx_open("Files", FILES_W, FILES_H);
    if (files_window == NULL) {
        printf("Files      : could not create its window (%d)\n", errno);
        return 1;
    }
    printf("Files      : window %ux%u, VFS browsing in ring 3\n", FILES_W,
           FILES_H);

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
        if (dirty) { redraw(); dirty = false; }
        (void)poll(POLL_WINDOW, -1, ECHOS_TIMER_HZ * 5);
    }
}
