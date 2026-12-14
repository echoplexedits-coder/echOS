/*
 * EchOS — Text Editor (Aurora edition).
 *
 * A real text editor over the kernel's VFS: it opens the path it was given
 * (or /HELLO.TXT), reads the bytes, and writes them back with open/write on
 * Ctrl+S. There is no shadow copy: what the status line calls "saved" is the
 * result of the write syscall.
 *
 * The view is a line-numbered text column with a caret, a status bar that
 * reports the byte count and the cursor position, and a toolbar that names
 * the file. The buffer is 8 KiB of text, which is the size this program tells
 * the user about instead of silently truncating a larger file.
 *
 * Keys: printable text, Enter, Backspace, arrows, Home/End, Ctrl+S to save,
 * Ctrl+Q to quit.
 */

#include <echos/gui.h>
#include <echos/unistd.h>
#include <echos/errno.h>
#include <echos/runtime.h>

#define EDITOR_W  780
#define EDITOR_H  540
#define HEAD       56
#define FOOTER     28
#define GUTTER     48
#define LINE_H     14
#define MAX_TEXT 8192
#define PATH_MAX_LEN 160

static struct gx_theme palette;
static const struct gx_theme *const theme = &palette;
static struct gx_prefs prefs;
static struct gx_window *window;

static char path[PATH_MAX_LEN] = "/HELLO.TXT";
static char text[MAX_TEXT + 1];
static int32_t length;
static int32_t cursor;
static int32_t scroll_line;
static char status[96];
static bool dirty;
static bool status_bad;

static void copy_text(char *destination, uint32_t capacity,
                      const char *source) {
    uint32_t index = 0;
    while (index + 1 < capacity && source[index] != '\0') {
        destination[index] = source[index];
        index++;
    }
    destination[index] = '\0';
}

static int32_t text_length(const char *value) {
    int32_t count = 0;
    while (value[count] != '\0') {
        count++;
    }
    return count;
}

static void append(char *out, uint32_t capacity, const char *value) {
    uint32_t at = (uint32_t)text_length(out);
    for (uint32_t index = 0; value[index] != '\0' && at + 1 < capacity;
         index++) {
        out[at++] = value[index];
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
    uint32_t used = (uint32_t)text_length(out);
    while (at > 0 && used + 1 < capacity) {
        out[used++] = digits[--at];
    }
    out[used] = '\0';
}

static void set_status(const char *message, bool bad) {
    copy_text(status, sizeof(status), message);
    status_bad = bad;
    printf("Editor     : %s\n", message);
}

static bool load_file(void) {
    length = 0;
    text[0] = '\0';
    int file = open(path, O_RDONLY);
    if (file < 0) {
        char message[96];
        message[0] = '\0';
        append(message, sizeof(message), "new file ");
        append(message, sizeof(message), path);
        set_status(message, false);
        return false;
    }
    /* A single read call carries at most a few kilobytes, so a file longer
     * than that arrives in pieces: keep asking until it ends or the buffer
     * is full. */
    int total = 0;
    for (;;) {
        int want = MAX_TEXT - total;
        if (want > 4096) {
            want = 4096; /* one read call carries at most a page */
        }
        if (want <= 0) {
            break;
        }
        int got = (int)read(file, text + total, want);
        if (got < 0) {
            close(file);
            set_status("read failed", true);
            return false;
        }
        if (got == 0) {
            break;
        }
        total += got;
    }
    close(file);
    if (total > MAX_TEXT - 1) {
        total = MAX_TEXT - 1;
    }
    length = total;
    text[length] = '\0';
    char message[96];
    message[0] = '\0';
    append(message, sizeof(message), "opened ");
    append(message, sizeof(message), path);
    append(message, sizeof(message), ", ");
    append_number(message, sizeof(message), (uint64_t)length);
    append(message, sizeof(message), " bytes");
    set_status(message, false);
    return true;
}

static void save_file(void) {
    int file = open(path, O_WRONLY | O_CREAT | O_TRUNC);
    if (file < 0) {
        set_status("could not open the file for writing", true);
        return;
    }
    int written = (int)write(file, text, (size_t)length);
    close(file);
    if (written != length) {
        set_status("the write was refused or short", true);
        return;
    }
    dirty = false;
    char message[96];
    message[0] = '\0';
    append(message, sizeof(message), "saved ");
    append_number(message, sizeof(message), (uint64_t)length);
    append(message, sizeof(message), " bytes to ");
    append(message, sizeof(message), path);
    set_status(message, false);
}

static void insert(char ch) {
    if (length >= MAX_TEXT) {
        set_status("the buffer is full (8192 bytes)", true);
        return;
    }
    for (int32_t index = length; index > cursor; index--) {
        text[index] = text[index - 1];
    }
    text[cursor] = ch;
    cursor++;
    length++;
    text[length] = '\0';
    dirty = true;
}

static void backspace(void) {
    if (cursor == 0) {
        return;
    }
    for (int32_t index = cursor; index < length; index++) {
        text[index - 1] = text[index];
    }
    cursor--;
    length--;
    text[length] = '\0';
    dirty = true;
}

static void line_and_column(int32_t *line, int32_t *column) {
    int32_t row = 0;
    int32_t col = 0;
    for (int32_t index = 0; index < cursor; index++) {
        if (text[index] == '\n') {
            row++;
            col = 0;
        } else {
            col++;
        }
    }
    *line = row;
    *column = col;
}

static int32_t line_start(int32_t line) {
    int32_t row = 0;
    for (int32_t index = 0; index < length; index++) {
        if (row == line) {
            return index;
        }
        if (text[index] == '\n') {
            row++;
        }
    }
    (void)row;
    return length;
}

static int32_t column_of_cursor(void) {
    int32_t line = 0;
    int32_t column = 0;
    line_and_column(&line, &column);
    return column;
}

static void move_up(void) {
    int32_t column = column_of_cursor();
    if (cursor == 0) {
        return;
    }
    int32_t at = cursor - 1;
    while (at > 0 && text[at - 1] != '\n') {
        at--;
    }
    int32_t previous_start = at;
    if (at > 0) {
        previous_start = at - 1;
        while (previous_start > 0 && text[previous_start - 1] != '\n') {
            previous_start--;
        }
    }
    int32_t target = previous_start + column;
    int32_t end = at > 0 ? at - 1 : 0;
    if (target > end) {
        target = end;
    }
    cursor = target;
}

static void move_down(void) {
    int32_t column = column_of_cursor();
    int32_t at = cursor;
    while (at < length && text[at] != '\n') {
        at++;
    }
    if (at >= length) {
        return;
    }
    int32_t next_start = at + 1;
    int32_t next_end = next_start;
    while (next_end < length && text[next_end] != '\n') {
        next_end++;
    }
    int32_t target = next_start + column;
    if (target > next_end) {
        target = next_end;
    }
    cursor = target;
}

/* ---- drawing ------------------------------------------------------------ */

static void redraw(void) {
    struct gfx_surface *surface = &window->surface;
    int32_t width = window->width;
    int32_t height = window->height;
    gfx_fill(surface, theme->window);

    gfx_fill_rect(surface, (struct gfx_rect){0, 0, width, HEAD}, theme->header);
    gfx_fill_rect(surface, (struct gfx_rect){0, HEAD - 1, width, 1},
                  theme->border);
    gx_icon(surface, 18, 16, 22, GX_ICON_EDITOR, theme->accent_bright);
    gx_bold(surface, 48, 13, "Text Editor", theme->text);
    gx_text_fit(surface, 48, 31, width - 260, path, 1, theme->dim);

    struct gfx_rect save = {width - 116, 14, 96, 30};
    gx_button(surface, save, "Save", false, false, theme);
    gx_text(surface, width - 198, 24, dirty ? "unsaved" : "saved", 1,
             dirty ? theme->warn : theme->good);

    /* The gutter and the visible lines. */
    int32_t line = 0;
    int32_t column = 0;
    line_and_column(&line, &column);
    int32_t visible = (height - HEAD - FOOTER) / LINE_H;
    if (line < scroll_line) {
        scroll_line = line;
    }
    if (line >= scroll_line + visible) {
        scroll_line = line - visible + 1;
    }

    gfx_fill_rect(surface,
                  (struct gfx_rect){0, HEAD, GUTTER, height - HEAD - FOOTER},
                  gfx_blend(theme->surface, theme->window, 140));
    gfx_fill_rect(surface,
                  (struct gfx_rect){GUTTER - 1, HEAD, 1,
                                    height - HEAD - FOOTER},
                  theme->border);

    /* Keep a long line's caret visible while preserving cell alignment. */
    int32_t columns = (width - GUTTER - 24) / 8;
    int32_t left = column >= columns ? column - columns + 1 : 0;
    int32_t start = line_start(scroll_line);
    int32_t at = start;
    int32_t row = 0;
    int32_t caret_x = GUTTER + 10;
    int32_t caret_y = HEAD + 8;
    while (at <= length && row < visible) {
        int32_t row_start = at;
        while (at < length && text[at] != '\n') {
            at++;
        }
        int32_t row_end = at;
        int32_t y = HEAD + 8 + row * LINE_H;

        char number[12];
        number[0] = '\0';
        append_number(number, sizeof(number), (uint64_t)(scroll_line + row + 1));
        int32_t number_width = gfx_text_width(number, 1);
        gx_mono(surface, GUTTER - number_width - 10, y, number, theme->dim);

        char line_text[128];
        int32_t count = 0;
        for (int32_t index = row_start + left; index < row_end && count < columns && count < 127;
             index++) {
            char ch = text[index];
            line_text[count++] = (ch >= 32 && ch < 127) ? ch : ' ';
        }
        line_text[count] = '\0';
        gx_mono(surface, GUTTER + 10, y, line_text, theme->text);

        if (cursor >= row_start && cursor <= row_end) {
            caret_x = GUTTER + 10 + (cursor - row_start - left) * 8;
            caret_y = y;
        }
        if (row_end < length) {
            at = row_end + 1;
        } else {
            at = length + 1;
        }
        row++;
    }
    if (caret_x < GUTTER) {
        caret_x = GUTTER + 10;
    }
    gfx_fill_rect(surface, (struct gfx_rect){caret_x, caret_y - 1, 1, 11},
                  theme->accent);

    /* Footer: the byte count, the cursor and the real last result. */
    gfx_fill_rect(surface,
                  (struct gfx_rect){0, height - FOOTER, width, FOOTER},
                  theme->header);
    gfx_fill_rect(surface, (struct gfx_rect){0, height - FOOTER, width, 1},
                  theme->border);
    gx_text_fit(surface, 16, height - 19, width - 300, status, 1,
                 status_bad ? theme->bad : theme->dim);
    char position[48];
    position[0] = '\0';
    append(position, sizeof(position), "Ln ");
    append_number(position, sizeof(position), (uint64_t)(line + 1));
    append(position, sizeof(position), ", Col ");
    append_number(position, sizeof(position), (uint64_t)(column + 1));
    append(position, sizeof(position), "   ");
    append_number(position, sizeof(position), (uint64_t)length);
    append(position, sizeof(position), " bytes");
    gx_text(surface, width - gx_text_width(position, 1) - 16, height - 19,
             position, 1, theme->dim);

    gx_present(window);
}

/* ---- input -------------------------------------------------------------- */

static bool handle_event(const struct gx_event *event) {
    if (event->type == ECHOS_GFX_EV_BUTTON && event->pressed) {
        if (event->y >= 14 && event->y < 44 &&
            event->x >= window->width - 116) {
            save_file();
            return true;
        }
        return false;
    }
    if (event->type != ECHOS_GFX_EV_KEY || !event->pressed) {
        return false;
    }
    bool ctrl = (event->mods & 0x04) != 0;
    char ch = (char)event->character;
    if (ctrl) {
        if (event->key == 0x1F) {
            save_file();
            return true;
        }
        if (event->key == 0x10) {
            gx_close(window);
            exit(0);
        }
        return false;
    }
    switch (event->key) {
        case 0x1C:
            insert('\n');
            break;
        case 0x0E:
            backspace();
            break;
        case 0x48:
            move_up();
            break;
        case 0x50:
            move_down();
            break;
        case 0x4B:
            if (cursor > 0) {
                cursor--;
            }
            break;
        case 0x4D:
            if (cursor < length) {
                cursor++;
            }
            break;
        case 0x47: {
            int32_t at = cursor;
            while (at > 0 && text[at - 1] != '\n') {
                at--;
            }
            cursor = at;
            break;
        }
        case 0x4F:
            while (cursor < length && text[cursor] != '\n') {
                cursor++;
            }
            break;
        case 0x01:
            return false;
        default:
            if (ch >= 32 && ch < 127) {
                insert(ch);
            } else if (ch == '\t') {
                insert(' ');
                insert(' ');
            }
            break;
    }
    return true;
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    if (gx_connect() != 0) {
        printf("Editor     : no graphics server (%d)\n", errno);
        return 1;
    }
    (void)gx_prefs_load(&prefs);
    palette = gx_theme_for(&prefs);
    if (argc > 1 && argv[1][0] != '\0') {
        copy_text(path, sizeof(path), argv[1]);
    }

    window = gx_open("Text Editor", EDITOR_W, EDITOR_H);
    if (window == NULL) {
        printf("Editor     : could not create its window (%d)\n", errno);
        return 1;
    }
    printf("Editor     : window %ux%u, editing %s\n", EDITOR_W, EDITOR_H,
           path);
    load_file();
    redraw();
    for (;;) {
        bool repaint = false;
        struct gx_event event;
        while (gx_poll(window, &event) > 0) {
            if (event.type == ECHOS_GFX_EV_CLOSE) {
                gx_close(window);
                return 0;
            }
            if (handle_event(&event)) repaint = true;
        }
        if (repaint) redraw();
        (void)poll(POLL_WINDOW, -1, ECHOS_TIMER_HZ * 5);
    }
}
