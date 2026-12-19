/*
 * EchOS — Calculator (Aurora edition).
 *
 * A real calculator: every key performs the arithmetic it names, the display
 * is the result of the current accumulator and operation, and a division by
 * zero is reported as an error instead of a number. Values are held in
 * thousandths (an int64), so decimal input is exact for the digits the
 * display shows and no floating point is needed in a
 * general-registers-only program.
 *
 * Keys: 0-9, ., + - * /, Enter or =, Backspace, c to clear, percent, q quits.
 */

#include <echos/gui.h>
#include <echos/unistd.h>
#include <echos/errno.h>
#include <echos/runtime.h>

#define CALC_W 360
#define CALC_H 470
#define DISPLAY_H 106
#define GRID_TOP 122
#define KEY_W 76
#define KEY_H 58
#define KEY_GAP 10
#define PAD 16

static struct gx_theme palette;
static const struct gx_theme *const theme = &palette;
static struct gx_prefs prefs;
static struct gx_window *window;

/* The value is scaled by 1000, so 12.345 is 12345. */
static int64_t accumulator;
static int64_t entry;
static int32_t entry_scale; /* 1000: integer, 10000: decimal point, 100/10/1: fraction */
static bool entering;
static char operation;      /* '+', '-', '*', '/', 0 */
static bool fresh_result;
static bool error;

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

static int32_t text_length(const char *text) {
    int32_t length = 0;
    while (text[length] != '\0') {
        length++;
    }
    return length;
}


/* Format a scaled value with up to three decimals, trimming trailing
 * zeroes. Negative values print with a leading minus. */
static void format_value(char *out, uint32_t capacity, int64_t value) {
    uint32_t at = 0;
    if (value < 0 && at + 1 < capacity) {
        out[at++] = '-';
        value = -value;
    }
    uint64_t whole = (uint64_t)value / 1000;
    uint32_t fraction = (uint32_t)((uint64_t)value % 1000);

    char digits[24];
    int32_t count = 0;
    if (whole == 0) {
        digits[count++] = '0';
    }
    while (whole != 0 && count < 22) {
        digits[count++] = (char)('0' + whole % 10);
        whole /= 10;
    }
    while (count > 0 && at + 1 < capacity) {
        out[at++] = digits[--count];
    }
    if (fraction != 0 && at + 4 < capacity) {
        out[at++] = '.';
        out[at++] = (char)('0' + (fraction / 100) % 10);
        if (fraction % 100 != 0) {
            out[at++] = (char)('0' + (fraction / 10) % 10);
            if (fraction % 10 != 0) {
                out[at++] = (char)('0' + fraction % 10);
            }
        }
    }
    out[at] = '\0';
}

static int64_t current_value(void) {
    return entering ? entry : accumulator;
}

static const char *display_text(void) {
    static char text[32];
    if (error) {
        copy_text(text, sizeof(text), "Error");
        return text;
    }
    format_value(text, sizeof(text), current_value());
    return text;
}

static void compute(void) {
    if (operation == '+') {
        accumulator += entry;
    } else if (operation == '-') {
        accumulator -= entry;
    } else if (operation == '*') {
        int64_t whole = accumulator / 1000;
        int64_t magnitude = whole < 0 ? -whole : whole;
        int64_t operand = entry < 0 ? -entry : entry;
        if (magnitude && operand > 999999999999LL / magnitude) {
            error = true;
            return;
        }
        accumulator = whole * entry + (accumulator % 1000) * entry / 1000;
    } else if (operation == '/') {
        if (entry == 0) {
            error = true;
            return;
        }
        accumulator = accumulator * 1000 / entry;
    }
    if (accumulator > 999999999999LL || accumulator < -999999999999LL) {
        error = true;
    }
}

static void press_digit(int32_t digit) {
    if (error) {
        error = false;
        accumulator = 0;
        entry = 0;
        entry_scale = 1000;
        operation = 0;
    }
    if (fresh_result) {
        entry = 0;
        entry_scale = 1000;
        fresh_result = false;
    }
    entering = true;
    if (entry_scale == 1000) {
        int64_t magnitude = entry < 0 ? -entry : entry;
        if (magnitude > (999999999999LL - (int64_t)digit * 1000) / 10) {
            return;
        }
        entry = entry * 10 + (int64_t)digit * (entry < 0 ? -1000 : 1000);
    } else {
        if (entry_scale == 1) {
            return;
        }
        entry_scale = entry_scale == 10000 ? 100 : entry_scale / 10;
        entry += (int64_t)digit * entry_scale * (entry < 0 ? -1 : 1);
    }
}

static void press_dot(void) {
    if (error) {
        return;
    }
    if (fresh_result || !entering) {
        entry = 0;
        entry_scale = 1000;
        fresh_result = false;
    }
    entering = true;
    if (entry_scale == 1000) {
        entry_scale = 10000;
    }
}

static void press_operator(char which) {
    if (error) {
        return;
    }
    if (operation != 0 && entering) {
        compute();
        if (error) return;
    } else if (entering) {
        accumulator = entry;
    }
    operation = which;
    entering = false;
    fresh_result = true;
    printf("Calc       : %s, accumulator %s\n",
           which == '+' ? "add" : which == '-' ? "subtract"
                                              : which == '*' ? "multiply"
                                                             : "divide",
           display_text());
}

static void press_equals(void) {
    if (error) {
        return;
    }
    if (operation != 0) {
        if (!entering) {
            entry = accumulator;
        }
        compute();
        operation = 0;
        entering = false;
        fresh_result = true;
        printf("Calc       : result %s\n", display_text());
    }
}

static void press_clear(void) {
    accumulator = 0;
    entry = 0;
    entry_scale = 1000;
    entering = false;
    operation = 0;
    error = false;
    fresh_result = false;
    printf("Calc       : cleared\n");
}

static void press_backspace(void) {
    if (error) {
        press_clear();
        return;
    }
    if (!entering) {
        return;
    }
    if (entry_scale == 1000) {
        entry = entry / 10000 * 1000;
    } else if (entry_scale == 10000) {
        entry_scale = 1000;
    } else {
        entry -= ((entry / entry_scale) % 10) * entry_scale;
        entry_scale = entry_scale == 100 ? 10000 : entry_scale * 10;
    }
}

static void press_percent(void) {
    if (error) {
        return;
    }
    int64_t value = entering ? entry : accumulator;
    if (entering) {
        entry = value / 100;
    } else {
        entry = value / 100;
    }
    entering = true;
    fresh_result = false;
}

/* ---- drawing ------------------------------------------------------------ */

static const char *labels[20] = {
    "C", "+/-", "%", "/", "7", "8", "9", "x",
    "4", "5", "6", "-", "1", "2", "3", "+",
    "0", ".", "=", "back",
};

static int32_t hot_key = -1;

static struct gfx_rect key_rect(int32_t index) {
    int32_t column = index % 4;
    int32_t row = index / 4;
    struct gfx_rect r = {PAD + column * (KEY_W + KEY_GAP),
                         GRID_TOP + row * (KEY_H + KEY_GAP), KEY_W, KEY_H};
    return r;
}

/* The keyboard is the same in every theme: digits are quiet keys, the
 * operators are accent-tinted and equals is the one filled accent key. */
static void draw_key(struct gfx_surface *surface, int32_t index, bool hot) {
    struct gfx_rect r = key_rect(index);
    bool operator_key = index == 3 || index == 7 || index == 11 || index == 15;
    bool equals = index == 18;
    uint32_t fill;
    uint32_t ink;
    if (equals) {
        fill = theme->accent;
        ink = 0xFFFFFFu;
    } else if (operator_key) {
        fill = gfx_blend(theme->accent, theme->surface, hot ? 90 : 50);
        ink = prefs.light ? 0xFFFFFFu : theme->text;
    } else if (index < 3) {
        fill = hot ? theme->hot : gfx_blend(theme->surface, theme->border, 80);
        ink = theme->dim;
    } else {
        fill = hot ? theme->hot : theme->surface;
        ink = theme->text;
    }
    gx_round(surface, r, 12, fill);
    if (!equals) {
        gx_round_outline(surface, r, 12, theme->border);
    }
    const char *label = labels[index];
    if (index == 19) {
        label = "<";
    }
    int32_t scale = (text_length(label) <= 2) ? 2 : 1;
    int32_t width = gx_text_width(label, (uint8_t)scale);
    gx_text(surface, r.x + (r.w - width) / 2,
             r.y + (r.h - 8 * scale) / 2, label, (uint8_t)scale, ink);
}

static void redraw(void) {
    struct gfx_surface *surface = &window->surface;
    int32_t width = window->width;
    gfx_fill(surface, theme->window);

    /* The display: the current value, right aligned like a calculator. */
    gfx_fill_rect(surface, (struct gfx_rect){0, 0, width, DISPLAY_H},
                  theme->header);
    gfx_fill_rect(surface, (struct gfx_rect){0, DISPLAY_H - 1, width, 1},
                  theme->border);
    const char *text = display_text();
    int32_t scale = gx_text_width(text, 2) > width - 2 * PAD ? 1 : 2;
    int32_t text_width = gx_text_width(text, (uint8_t)scale);
    gx_text(surface, width - PAD - text_width, 44, text, (uint8_t)scale,
             error ? theme->bad : theme->text);
    if (!error) {
        gx_text(surface, PAD, 16, operation == '+' ? "addition"
                            : operation == '-' ? "subtraction"
                            : operation == '*' ? "multiplication"
                            : operation == '/' ? "division"
                                               : "standard",
                 1, theme->dim);
        gx_text(surface, width - PAD - gx_text_width("EchOS", 1), 16, "EchOS", 1, theme->dim);
    }
    char hint[32];
    copy_text(hint, sizeof(hint), entering ? "entering" : "ready");
    gx_text(surface, PAD, 80, hint, 1, theme->dim);

    for (int32_t index = 0; index < 20; index++) {
        draw_key(surface, index, hot_key == index);
    }
    gx_present(window);
}

/* ---- input -------------------------------------------------------------- */

static void press_key_index(int32_t index) {
    if (index < 0 || index >= 20) {
        return;
    }
    switch (index) {
        case 0:
            press_clear();
            break;
        case 1:
            if (entering) {
                entry = -entry;
            } else {
                accumulator = -accumulator;
            }
            break;
        case 2:
            press_percent();
            break;
        case 3:
            press_operator('/');
            break;
        case 4:
        case 5:
        case 6:
            press_digit(index + 3);
            break;
        case 7:
            press_operator('*');
            break;
        case 8:
        case 9:
        case 10:
            press_digit(index - 4);
            break;
        case 11:
            press_operator('-');
            break;
        case 12:
        case 13:
        case 14:
            press_digit(index - 11);
            break;
        case 15:
            press_operator('+');
            break;
        case 16:
            press_digit(0);
            break;
        case 17:
            press_dot();
            break;
        case 18:
            press_equals();
            break;
        case 19:
            press_backspace();
            break;
        default:
            break;
    }
}

static void handle_event(const struct gx_event *event) {
    if (event->type == ECHOS_GFX_EV_KEY && event->pressed) {
        char ch = (char)event->character;
        if (ch >= '0' && ch <= '9') {
            press_digit(ch - '0');
        } else if (ch == '.') {
            press_dot();
        } else if (ch == '+') {
            press_operator('+');
        } else if (ch == '-') {
            press_operator('-');
        } else if (ch == '*') {
            press_operator('*');
        } else if (ch == '/') {
            press_operator('/');
        } else if (ch == '%') {
            press_percent();
        } else if (ch == '=' || event->key == 0x1C) {
            press_equals();
        } else if (event->key == 0x0E) {
            press_backspace();
        } else if (ch == 'c' || ch == 'C' || event->key == 0x01) {
            press_clear();
        } else if (ch == 'q') {
            exit(0);
        }
        redraw();
        return;
    }
    if (event->type == ECHOS_GFX_EV_MOVE) {
        int32_t hot = -1;
        for (int32_t index = 0; index < 20; index++) {
            if (gfx_rect_contains(key_rect(index), event->x, event->y)) {
                hot = index;
                break;
            }
        }
        if (hot != hot_key) {
            hot_key = hot;
            redraw();
        }
        return;
    }
    if (event->type != ECHOS_GFX_EV_BUTTON || !event->pressed) {
        return;
    }
    for (int32_t index = 0; index < 20; index++) {
        if (gfx_rect_contains(key_rect(index), event->x, event->y)) {
            press_key_index(index);
            redraw();
            return;
        }
    }
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;
    if (gx_connect() != 0) {
        printf("Calc       : no graphics server (%d)\n", errno);
        return 1;
    }
    (void)gx_prefs_load(&prefs);
    palette = gx_theme_for(&prefs);
    window = gx_open("Calculator", CALC_W, CALC_H);
    if (window == NULL) {
        printf("Calc       : could not create its window (%d)\n", errno);
        return 1;
    }
    zero(&accumulator, sizeof(accumulator));
    entry_scale = 1000;
    printf("Calc       : window %ux%u, scaled integer arithmetic\n", CALC_W,
           CALC_H);
    redraw();
    for (;;) {
        struct gx_event event;
        while (gx_poll(window, &event) > 0) {
            if (event.type == ECHOS_GFX_EV_CLOSE) {
                gx_close(window);
                return 0;
            }
            handle_event(&event);
        }
        (void)poll(POLL_WINDOW, -1, ECHOS_TIMER_HZ * 5);
    }
}
