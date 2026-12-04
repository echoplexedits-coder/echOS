/*
 * EchOS — Files (Design edition).
 *
 * A real GUI application over the kernel's VFS through opendir()/readdir():
 * every row is a directory entry the filesystem really returned, and a path
 * that does not exist is reported as an error in the status line rather
 * than as an empty list that would look like an empty directory.
 *
 *   sidebar     "Root" and the directories that really exist at "/", read
 *               with readdir() when the window opens
 *   breadcrumb  the current path, segment by segment
 *   search      a real filter over the names in the current directory
 *   rows        folder and file icons, size, selection and hover
 *   preview     a text file opened and read through the VFS
 *   delete      a confirmation dialog, then unlink(), then a reload
 *   context     right click on a row: open or delete
 *
 * Keys: Up/Down move, Enter opens, Backspace up, Delete removes, r
 * reloads, / focuses the search, Escape cancels, q quits.
 */

#include <echos/gui.h>
#include <echos/unistd.h>
#include <echos/errno.h>
#include <echos/runtime.h>
#include <echos/string.h>

#define FILES_W      720
#define FILES_H      500
#define HEAD          56
#define SIDEBAR_W    168
#define FOOTER        26
#define BREADCRUMB    30
#define ROW           26
#define PREVIEW_LINES  8
#define PREVIEW_BYTES 512
#define MAX_ENTRIES   64
#define MAX_PLACES     8
#define PATH_MAX_LEN  160
#define SEARCH_MAX     20

static const struct gx_theme *theme = &gx_dark;
static struct gx_prefs prefs;
static char current[PATH_MAX_LEN] = "/";
static struct echos_dirent entries[MAX_ENTRIES];
static int32_t entry_count;
static int32_t selected;
static int32_t scroll;
static int32_t hot_row = -1;
static char status[80];
static bool status_bad;
static char places[MAX_PLACES][ECHOS_DIRENT_NAME_MAX];
static int32_t place_count;
static int32_t hot_place = -1;

/* The search box: typing filters the rows, and `/` gives it focus. */
static char search[SEARCH_MAX + 1];
static int32_t search_length;
static bool searching;

/* The confirmation dialog and the in-window context menu. */
static bool confirming;
static int32_t confirm_entry;
static bool menu_open;
static int32_t menu_x;
static int32_t menu_y;
static int32_t menu_entry;

/* A text preview: the file really read through the VFS. */
static bool preview_open;
static char preview_name[ECHOS_DIRENT_NAME_MAX];
static char preview_lines[PREVIEW_LINES][64];
static int32_t preview_count;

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

static void format_size(char *out, uint64_t bytes) {
    char digits[24];
    int32_t at = 0;
    if (bytes == 0) {
        digits[at++] = '0';
    }
    while (bytes != 0) {
        digits[at++] = (char)('0' + (int)(bytes % 10));
        bytes /= 10;
    }
    int32_t length = 0;
    while (at > 0 && length < 20) {
        out[length++] = digits[--at];
    }
    const char *tail = " bytes";
    for (int32_t index = 0; tail[index] != '\0'; index++) {
        out[length++] = tail[index];
    }
    out[length] = '\0';
}

/* ---- the filesystem ----------------------------------------------------- */

static void load_places(void) {
    place_count = 0;
    int directory = opendir("/");
    if (directory < 0) {
        return;
    }
    struct echos_dirent entry;
    while (place_count < MAX_PLACES && readdir(directory, &entry) == 1) {
        if (entry.type != ECHOS_DIRENT_DIRECTORY) {
            continue;
        }
        copy_text(places[place_count], sizeof(places[0]), entry.name);
        place_count++;
    }
    close(directory);
}

static void load(void) {
    entry_count = 0;
    selected = 0;
    scroll = 0;
    preview_open = false;
    confirming = false;
    menu_open = false;
    status[0] = '\0';
    status_bad = false;

    int directory = opendir(current);
    if (directory < 0) {
        copy_text(status, sizeof(status), "cannot open this directory");
        status_bad = true;
        return;
    }
    struct echos_dirent entry;
    while (entry_count < MAX_ENTRIES && readdir(directory, &entry) == 1) {
        entries[entry_count++] = entry;
    }
    close(directory);
}

static bool matches(const struct echos_dirent *entry) {
    if (search_length == 0) {
        return true;
    }
    for (int32_t start = 0; entry->name[start] != '\0'; start++) {
        bool same = true;
        for (int32_t index = 0; index < search_length; index++) {
            char left = entry->name[start + index];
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

static int32_t visible_count(void) {
    int32_t count = 0;
    for (int32_t index = 0; index < entry_count; index++) {
        if (matches(&entries[index])) {
            count++;
        }
    }
    return count;
}

static int32_t visible_entry(int32_t row) {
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

static void join(const char *name) {
    int32_t length = text_length(current);
    if (length == 1 && current[0] == '/') {
        length = 0;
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

static void parent(void) {
    int32_t length = text_length(current);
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
    if (current[0] == '\0') {
        copy_text(current, sizeof(current), "/");
    }
}

static void read_preview(const struct echos_dirent *entry) {
    preview_count = 0;
    preview_open = true;
    copy_text(preview_name, sizeof(preview_name), entry->name);
    char path[PATH_MAX_LEN];
    int32_t length = text_length(current);
    if (length == 1 && current[0] == '/') {
        length = 0;
    }
    if (length + 1 < PATH_MAX_LEN) {
        path[length++] = '/';
    }
    for (int32_t index = 0;
         entry->name[index] != '\0' && length + 1 < PATH_MAX_LEN; index++) {
        path[length++] = entry->name[index];
    }
    path[length] = '\0';

    int file = open(path, O_RDONLY);
    if (file < 0) {
        copy_text(status, sizeof(status), "cannot open this file");
        status_bad = true;
        preview_open = false;
        return;
    }
    char buffer[PREVIEW_BYTES];
    int read_bytes = (int)read(file, buffer, sizeof(buffer) - 1);
    close(file);
    if (read_bytes <= 0) {
        copy_text(status, sizeof(status), "this file is empty or unreadable");
        preview_open = false;
        return;
    }
    buffer[read_bytes] = '\0';
    int32_t at = 0;
    for (int32_t line = 0; line < PREVIEW_LINES; line++) {
        int32_t column = 0;
        while (at < read_bytes && buffer[at] != '\n' && column < 58) {
            char ch = buffer[at++];
            preview_lines[line][column++] =
                (ch >= 32 && ch < 127) ? ch : '.';
        }
        preview_lines[line][column] = '\0';
        preview_count++;
        if (at >= read_bytes) {
            break;
        }
        if (buffer[at] == '\n') {
            at++;
        }
    }
}

static void delete_selected(void) {
    if (confirm_entry < 0 || confirm_entry >= entry_count) {
        return;
    }
    const struct echos_dirent *entry = &entries[confirm_entry];
    char path[PATH_MAX_LEN];
    int32_t length = text_length(current);
    if (length == 1 && current[0] == '/') {
        length = 0;
    }
    if (length + 1 < PATH_MAX_LEN) {
        path[length++] = '/';
    }
    for (int32_t index = 0;
         entry->name[index] != '\0' && length + 1 < PATH_MAX_LEN; index++) {
        path[length++] = entry->name[index];
    }
    path[length] = '\0';

    int result = unlink(path);
    char name_copy[ECHOS_DIRENT_NAME_MAX];
    copy_text(name_copy, sizeof(name_copy), entry->name);
    confirm_entry = -1;
    confirming = false;
    load();
    if (result == 0) {
        copy_text(status, sizeof(status), "deleted ");
        int32_t at = text_length(status);
        for (int32_t index = 0;
             name_copy[index] != '\0' && at + 1 < (int32_t)sizeof(status);
             index++) {
            status[at++] = name_copy[index];
        }
        status[at] = '\0';
        status_bad = false;
        printf("Files      : deleted '%s' through the VFS\n", name_copy);
    } else {
        copy_text(status, sizeof(status), "the VFS refused the delete");
        status_bad = true;
        printf("Files      : unlink failed with errno %d\n", errno);
    }
}

/* ---- geometry ----------------------------------------------------------- */

static struct gfx_rect search_rect(void) {
    return (struct gfx_rect){FILES_W - 250, 16, 232, 32};
}

static int32_t content_x(void) {
    return SIDEBAR_W + 12;
}

static int32_t content_w(void) {
    return FILES_W - SIDEBAR_W - 24;
}

static int32_t rows_top(void) {
    return HEAD + BREADCRUMB + 8;
}

static int32_t rows_visible(void) {
    int32_t visible = (FILES_H - rows_top() - FOOTER - 6) / ROW;
    return visible < 1 ? 1 : visible;
}

static struct gfx_rect row_rect(int32_t row) {
    return (struct gfx_rect){content_x(), rows_top() + row * ROW,
                             content_w() - 14, ROW - 2};
}

static struct gfx_rect place_rect(int32_t index) {
    return (struct gfx_rect){10, HEAD + 34 + index * 32, SIDEBAR_W - 20, 28};
}

static int32_t row_at(int32_t x, int32_t y) {
    if (x < content_x() || y < rows_top()) {
        return -1;
    }
    int32_t row = (y - rows_top()) / ROW;
    if (row < 0 || row >= rows_visible() || row >= visible_count()) {
        return -1;
    }
    return row;
}

static int32_t place_at(int32_t x, int32_t y) {
    if (x < 10 || x >= SIDEBAR_W - 10 || y < HEAD + 34) {
        return -1;
    }
    int32_t index = (y - HEAD - 34) / 32;
    if (index < 0 || index >= place_count) {
        return -1;
    }
    return index;
}

/* The dialog's two buttons, centred under the text. */
static struct gfx_rect dialog_rect(void) {
    return (struct gfx_rect){FILES_W / 2 - 180, FILES_H / 2 - 80, 360, 160};
}

static struct gfx_rect dialog_confirm(void) {
    struct gfx_rect d = dialog_rect();
    return (struct gfx_rect){d.x + d.w - 190, d.y + d.h - 46, 84, 30};
}

static struct gfx_rect dialog_cancel(void) {
    struct gfx_rect d = dialog_rect();
    return (struct gfx_rect){d.x + d.w - 98, d.y + d.h - 46, 84, 30};
}

/* The context menu and its two rows. */
static struct gfx_rect menu_rect(void) {
    return (struct gfx_rect){menu_x, menu_y, 132, 60};
}

static int32_t menu_row_at(int32_t x, int32_t y) {
    struct gfx_rect menu = menu_rect();
    if (!gfx_rect_contains(menu, x, y)) {
        return -1;
    }
    int32_t row = (y - menu.y - 6) / 24;
    return row >= 0 && row < 2 ? row : -1;
}

/* ---- drawing ------------------------------------------------------------ */

static void draw_rows(struct gfx_surface *surface, int32_t width) {
    int32_t visible = rows_visible();
    int32_t count = visible_count();
    if (selected < scroll) {
        scroll = selected;
    }
    if (selected >= scroll + visible) {
        scroll = selected - visible + 1;
    }
    if (scroll < 0) {
        scroll = 0;
    }

    char count_text[32];
    int32_t at = 0;
    if (count == 0) {
        count_text[at++] = '0';
    }
    int32_t digits = count;
    char stack[12];
    int32_t depth = 0;
    while (digits != 0) {
        stack[depth++] = (char)('0' + digits % 10);
        digits /= 10;
    }
    while (depth > 0) {
        count_text[at++] = stack[--depth];
    }
    const char *tail = " entries";
    for (int32_t index = 0; tail[index] != '\0'; index++) {
        count_text[at++] = tail[index];
    }
    count_text[at] = '\0';
    gfx_text(surface, content_x(), HEAD + 12, count_text, 1, theme->dim);

    for (int32_t row = 0; row < visible; row++) {
        int32_t slot = scroll + row;
        int32_t index = visible_entry(slot);
        if (index < 0) {
            break;
        }
        const struct echos_dirent *entry = &entries[index];
        bool directory = entry->type == ECHOS_DIRENT_DIRECTORY;
        char size[32];
        if (directory) {
            copy_text(size, sizeof(size), "dir");
        } else {
            format_size(size, entry->size);
        }
        bool is_selected = slot == selected;
        gx_list_row(surface, row_rect(row),
                    directory ? GX_ICON_FOLDER : GX_ICON_FILE, entry->name,
                    size, is_selected, slot == hot_row, theme);
    }

    if (count == 0) {
        const char *message = "no entries in this directory";
        if (status_bad) {
            message = status;
        } else if (search_length != 0) {
            message = "no entry matches the search";
        }
        gfx_text(surface, content_x() + 8, rows_top() + 16, message, 1,
                 status_bad ? theme->bad : theme->dim);
    }

    if (count > visible) {
        gx_scrollbar(surface,
                     (struct gfx_rect){width - 12, rows_top(), 6,
                                       rows_visible() * ROW - 6},
                     (uint32_t)scroll, (uint32_t)visible, (uint32_t)count,
                     theme);
    }
}

static void draw_preview(struct gfx_surface *surface, int32_t width) {
    struct gfx_rect card = {content_x(), rows_top(), width - 12 - content_x(),
                            FILES_H - rows_top() - FOOTER - 8};
    gx_card(surface, card, theme);
    gfx_text_tracked(surface, card.x + 18, card.y + 16, preview_name, 1, 1,
                     theme->text);
    gfx_fill_rect(surface,
                  (struct gfx_rect){card.x + 18, card.y + 34, card.w - 36, 1},
                  theme->border);
    for (int32_t line = 0; line < preview_count; line++) {
        gfx_text(surface, card.x + 18, card.y + 48 + line * 14,
                 preview_lines[line], 1, theme->dim);
    }
    gfx_text(surface, card.x + 18, card.y + card.h - 22,
             "Read through the VFS. Escape returns to the directory.", 1,
             theme->dim);
}

static void draw_menu(struct gfx_surface *surface) {
    struct gfx_rect menu = menu_rect();
    gx_shadow(surface, menu, 8, 6, 100);
    gx_round(surface, menu, 8, theme->floating);
    gx_round_outline(surface, menu, 8, theme->border);
    const char *labels[2] = {"Open", "Delete"};
    for (int32_t row = 0; row < 2; row++) {
        struct gfx_rect area = {menu.x + 4, menu.y + 6 + row * 24,
                                menu.w - 8, 24};
        gx_row(surface, area, labels[row],
               row == menu_entry - 100, row == menu_entry - 100, theme);
        gx_icon(surface, area.x + 6, area.y + 5, 14,
                row == 0 ? GX_ICON_FILE : GX_ICON_DISK, theme->dim);
        gfx_text(surface, area.x + 26, area.y + 8, labels[row], 1,
                 theme->text);
    }
}

static void draw(struct gx_window *window) {
    struct gfx_surface *surface = &window->surface;
    gfx_fill(surface, theme->window);

    /* Header: the application name, a subtitle and the search field. */
    gfx_fill_rect(surface, (struct gfx_rect){0, 0, window->width, HEAD},
                  theme->header);
    gx_icon(surface, 18, 14, 26, GX_ICON_FOLDER, theme->accent_bright);
    gfx_text(surface, 54, 16, "Files", 2, theme->text);
    gfx_text(surface, 54, 36, "the EchOS virtual filesystem", 1, theme->dim);
    gx_search_field(surface, search_rect(), search, searching, theme);

    /* Sidebar: the root and the directories that really exist there. */
    gfx_fill_rect(surface, (struct gfx_rect){0, HEAD, SIDEBAR_W,
                                            window->height - HEAD},
                  theme->panel);
    gfx_text_tracked(surface, 18, HEAD + 14, "PLACES", 1, 1, theme->dim);
    struct gfx_rect root = place_rect(0);
    gx_sidebar_item(surface, root, GX_ICON_DISK, "Root", hot_place == -1 &&
                        strcmp(current, "/") == 0, false, theme);
    for (int32_t index = 0; index < place_count && index < 5; index++) {
        bool here = false;
        int32_t length = text_length(current);
        if (current[0] == '/' &&
            (int32_t)text_length(places[index]) == length - 1) {
            here = true;
            for (int32_t at = 0; at < length - 1; at++) {
                if (current[at + 1] != places[index][at]) {
                    here = false;
                    break;
                }
            }
        }
        gx_sidebar_item(surface, place_rect(index + 1), GX_ICON_FOLDER,
                         places[index], here, hot_place == index, theme);
    }
    gfx_fill_rect(surface,
                  (struct gfx_rect){SIDEBAR_W, HEAD, 1, window->height - HEAD},
                  theme->border);

    /* Breadcrumb and the rows, or the preview that replaced them. */
    gx_breadcrumb(surface,
                  (struct gfx_rect){content_x(), HEAD + 6, content_w() - 4, 20},
                  current, theme);
    gfx_fill_rect(surface,
                  (struct gfx_rect){content_x(), HEAD + BREADCRUMB,
                                    content_w(), 1},
                  theme->border);
    if (preview_open) {
        draw_preview(surface, window->width);
    } else {
        draw_rows(surface, window->width);
    }

    /* Footer: the status and the keys. */
    gfx_fill_rect(surface,
                  (struct gfx_rect){0, window->height - FOOTER, window->width,
                                    FOOTER},
                  theme->panel);
    gfx_fill_rect(surface,
                  (struct gfx_rect){0, window->height - FOOTER, window->width,
                                    1},
                  theme->border);
    if (status[0] != '\0') {
        gx_text_fit(surface, 14, window->height - 19, window->width - 460,
                     status, 1, status_bad ? theme->bad : theme->good);
    } else if (selected >= 0 && selected < visible_count()) {
        int32_t index = visible_entry(selected);
        if (index >= 0) {
            gx_text_fit(surface, 14, window->height - 19,
                         window->width - 460, entries[index].name, 1,
                         theme->text);
        }
    }
    gfx_text(surface, window->width - 344, window->height - 19,
             "Enter open   Delete remove   r refresh   q quit", 1, theme->dim);

    if (menu_open) {
        draw_menu(surface);
    }

    if (confirming) {
        gx_scrim(surface, theme);
        struct gfx_rect dialog = dialog_rect();
        gx_dialog(surface, dialog, "DELETE THIS ENTRY","",
                  "The VFS unlink() removes it for good. This cannot be undone.",
                  theme);
        if (confirm_entry >= 0 && confirm_entry < entry_count) {
            gx_text_fit(surface, dialog.x + 22, dialog.y + 70, dialog.w - 44,
                         entries[confirm_entry].name, 1, theme->text);
        }
        gx_dialog_button(surface, dialog_confirm(), "Delete", false, false,
                         theme);
        gfx_fill_rect(surface,
                      (struct gfx_rect){dialog_confirm().x,
                                        dialog_confirm().y,
                                        dialog_confirm().w,
                                        dialog_confirm().h},
                      theme->bad);
        gfx_text(surface, dialog_confirm().x + 18, dialog_confirm().y + 11,
                 "Delete", 1, 0xFFFFFFu);
        gx_dialog_button(surface, dialog_cancel(), "Cancel", false, false,
                         theme);
    }
    gx_present(window);
}

/* ---- actions ------------------------------------------------------------ */

static void activate(int32_t row) {
    int32_t index = visible_entry(row);
    if (index < 0) {
        return;
    }
    const struct echos_dirent *entry = &entries[index];
    if (entry->type == ECHOS_DIRENT_DIRECTORY) {
        join(entry->name);
        load();
        printf("Files      : opened directory '%s'\n", current);
        return;
    }
    read_preview(entry);
    if (preview_open) {
        printf("Files      : previewed '%s'\n", entry->name);
    }
}

static void ask_delete(int32_t row) {
    int32_t index = visible_entry(row);
    if (index < 0) {
        return;
    }
    if (entries[index].type == ECHOS_DIRENT_DIRECTORY) {
        copy_text(status, sizeof(status), "the VFS cannot remove a directory");
        status_bad = true;
        return;
    }
    confirm_entry = index;
    confirming = true;
    menu_open = false;
    printf("Files      : asking to delete '%s'\n", entries[index].name);
}

static void handle_event(struct gx_window *window, const struct gx_event *event) {
    if (confirming) {
        if (event->type == ECHOS_GFX_EV_BUTTON && event->pressed) {
            if (gfx_rect_contains(dialog_confirm(), event->x, event->y)) {
                delete_selected();
                draw(window);
                return;
            }
            if (gfx_rect_contains(dialog_cancel(), event->x, event->y)) {
                confirming = false;
                draw(window);
                return;
            }
        }
        if (event->type == ECHOS_GFX_EV_KEY && event->pressed) {
            if (event->key == 0x01) {
                confirming = false;
                draw(window);
            } else if (event->key == 0x1C) {
                delete_selected();
                draw(window);
            }
        }
        return;
    }

    if (menu_open) {
        if (event->type == ECHOS_GFX_EV_BUTTON && event->pressed) {
            int32_t row = menu_row_at(event->x, event->y);
            menu_open = false;
            if (row == 0) {
                activate(selected);
            } else if (row == 1) {
                ask_delete(selected);
            }
            draw(window);
            return;
        }
        if (event->type == ECHOS_GFX_EV_KEY && event->pressed) {
            menu_open = false;
            draw(window);
        }
        return;
    }

    if (event->type == ECHOS_GFX_EV_MOVE) {
        int32_t row = row_at(event->x, event->y);
        int32_t place = place_at(event->x, event->y);
        if (row != hot_row || place != hot_place) {
            hot_row = row;
            hot_place = place;
            draw(window);
        }
        return;
    }

    if (event->type == ECHOS_GFX_EV_BUTTON && event->pressed) {
        if (gfx_rect_contains(search_rect(), event->x, event->y)) {
            searching = true;
            draw(window);
            return;
        }
        searching = false;
        if (event->key == 2) {
            int32_t row = row_at(event->x, event->y);
            if (row >= 0) {
                selected = row;
                menu_entry = 100;
                menu_rect();
                menu_x = event->x;
                menu_y = event->y;
                if (menu_x + 132 > FILES_W) {
                    menu_x = FILES_W - 136;
                }
                if (menu_y + 60 > FILES_H) {
                    menu_y = FILES_H - 64;
                }
                menu_open = true;
            }
            draw(window);
            return;
        }
        int32_t place = place_at(event->x, event->y);
        if (place == -1 && event->x < SIDEBAR_W) {
            copy_text(current, sizeof(current), "/");
            load();
            draw(window);
            return;
        }
        if (place >= 0) {
            copy_text(current, sizeof(current), "/");
            join(places[place]);
            load();
            draw(window);
            return;
        }
        int32_t row = row_at(event->x, event->y);
        if (row >= 0) {
            selected = row;
            activate(row);
            draw(window);
        }
        return;
    }

    if (event->type != ECHOS_GFX_EV_KEY || !event->pressed) {
        return;
    }
    if (event->key == 0x01) {
        if (preview_open) {
            preview_open = false;
            draw(window);
        } else if (search_length != 0) {
            search_length = 0;
            search[0] = '\0';
            selected = 0;
            draw(window);
        }
        return;
    }
    if (event->key == 0x0E) {
        if (search_length != 0 && searching) {
            search[--search_length] = '\0';
            selected = 0;
        } else {
            preview_open = false;
            parent();
            load();
            draw(window);
        }
        return;
    }
    if (event->key == 0x53) {
        ask_delete(selected);
        draw(window);
        return;
    }
    if (event->key == 0x48) {
        if (selected > 0) {
            selected--;
            hot_row = selected;
            draw(window);
        }
        return;
    }
    if (event->key == 0x50) {
        if (selected + 1 < visible_count()) {
            selected++;
            hot_row = selected;
            draw(window);
        }
        return;
    }
    if (event->key == 0x1C) {
        if (preview_open) {
            preview_open = false;
        } else {
            activate(selected);
        }
        draw(window);
        return;
    }
    char character = (char)event->character;
    if (character == '/') {
        searching = true;
        draw(window);
        return;
    }
    if (character == 'r' && !searching) {
        load();
        printf("Files      : reloaded '%s'\n", current);
        draw(window);
        return;
    }
    if (searching && character >= 32 && character < 127 &&
        search_length < SEARCH_MAX) {
        char lower = character;
        if (lower >= 'A' && lower <= 'Z') {
            lower = (char)(lower - 'A' + 'a');
        }
        search[search_length++] = lower;
        search[search_length] = '\0';
        selected = 0;
        draw(window);
    }
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;
    if (gx_connect() != 0) {
        printf("Files      : no graphics server\n");
        return 1;
    }
    if (gx_prefs_load(&prefs) == 0 && prefs.light) {
        theme = &gx_light;
    }
    struct gx_window *window = gx_open("Files", FILES_W, FILES_H);
    if (window == NULL) {
        printf("Files      : could not open a window (%d)\n", errno);
        return 1;
    }
    gx_move(window, 150, 110);
    load_places();
    load();
    printf("Files      : window %u (pid %d), %d entries in '%s'\n", window->id,
           getpid(), entry_count, current);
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
        if (event.type == ECHOS_GFX_EV_KEY && event.pressed &&
            (event.character == 'q' && !searching && !confirming)) {
            break;
        }
        handle_event(window, &event);
    }
    gx_close(window);
    return 0;
}
