/*
 * EchOS — linear framebuffer text console.
 *
 * Renders an 8x8 bitmap font at 2x scale (16x16 cells) into the framebuffer
 * that Limine reports. Only 32-bit-per-pixel RGB framebuffers are supported
 * at this stage; anything else leaves the console inert and the kernel logs
 * over serial instead.
 */

#include <echos/console.h>
#include <echos/types.h>
#include <echos/serial.h>
#include <echos/kprintf.h>

#include <echos/font8x8_basic.h>

#define GLYPH_W 8
#define GLYPH_H 8
#define SCALE   2

struct fb_console {
    uint8_t *fb;
    uint64_t width;
    uint64_t height;
    uint64_t pitch;
    uint8_t  red_size,   red_shift;
    uint8_t  green_size, green_shift;
    uint8_t  blue_size,  blue_shift;
    uint64_t cols;
    uint64_t rows;
    uint64_t cx;
    uint64_t cy;
    uint32_t fg;
    uint32_t bg;
    bool     ready;
};

static struct fb_console con;

static uint32_t pack_rgb(uint32_t rgb) {
    uint32_t r = (rgb >> 16) & 0xFF;
    uint32_t g = (rgb >> 8) & 0xFF;
    uint32_t b = rgb & 0xFF;

    if (con.red_size == 0 || con.green_size == 0 || con.blue_size == 0) {
        return rgb;
    }

    r >>= (8 - con.red_size);
    g >>= (8 - con.green_size);
    b >>= (8 - con.blue_size);

    return (r << con.red_shift) | (g << con.green_shift) | (b << con.blue_shift);
}

/*
 * Drawing goes through a surface so the same primitives can render into the
 * framebuffer or into an off-screen buffer (the boot self-test does the
 * latter, which is how the geometry is verified without looking at a screen).
 */
struct surface {
    uint8_t *base;
    int64_t width;
    int64_t height;
    uint64_t pitch;
    bool packed; /* apply the framebuffer's channel masks */
};

static void surface_fill_rect(struct surface *s, int64_t x, int64_t y,
                              int64_t w, int64_t h, uint32_t rgb) {
    if (s == NULL || s->base == NULL || w <= 0 || h <= 0) return;
    if (x >= s->width || y >= s->height) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > s->width) w = s->width - x;
    if (y + h > s->height) h = s->height - y;
    if (w <= 0 || h <= 0) return;

    uint32_t color = s->packed ? pack_rgb(rgb) : rgb;
    for (int64_t row = 0; row < h; row++) {
        uint32_t *line = (uint32_t *)(s->base + (uint64_t)(y + row) * s->pitch) + x;
        for (int64_t col = 0; col < w; col++) line[col] = color;
    }
}

static void surface_put(struct surface *s, int64_t x, int64_t y, uint32_t rgb) {
    if (s == NULL || s->base == NULL) return;
    if (x < 0 || y < 0 || x >= s->width || y >= s->height) return;
    uint32_t *line = (uint32_t *)(s->base + (uint64_t)y * s->pitch);
    line[x] = s->packed ? pack_rgb(rgb) : rgb;
}

static void surface_line(struct surface *s, int64_t x0, int64_t y0, int64_t x1,
                         int64_t y1, uint32_t rgb) {
    int64_t dx = x1 - x0;
    int64_t dy = y1 - y0;
    int64_t sx = dx >= 0 ? 1 : -1;
    int64_t sy = dy >= 0 ? 1 : -1;
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    int64_t err = dx - dy;

    for (;;) {
        surface_put(s, x0, y0, rgb);
        if (x0 == x1 && y0 == y1) break;
        int64_t e2 = 2 * err;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 < dx) { err += dx; y0 += sy; }
    }
}

static void surface_circle(struct surface *s, int64_t cx, int64_t cy, int64_t r,
                           uint32_t rgb) {
    int64_t x = r;
    int64_t y = 0;
    int64_t d = 1 - r;
    while (x >= y) {
        surface_put(s, cx + x, cy + y, rgb);
        surface_put(s, cx - x, cy + y, rgb);
        surface_put(s, cx + x, cy - y, rgb);
        surface_put(s, cx - x, cy - y, rgb);
        surface_put(s, cx + y, cy + x, rgb);
        surface_put(s, cx - y, cy + x, rgb);
        surface_put(s, cx + y, cy - x, rgb);
        surface_put(s, cx - y, cy - x, rgb);
        y++;
        if (d <= 0) {
            d += 2 * y + 1;
        } else {
            x--;
            d += 2 * (y - x) + 1;
        }
    }
}

static struct surface framebuffer_surface(void) {
    struct surface s;
    s.base = con.fb;
    s.width = (int64_t)con.width;
    s.height = (int64_t)con.height;
    s.pitch = con.pitch;
    s.packed = true;
    return s;
}

void console_draw_rect(uint64_t x, uint64_t y, uint64_t w, uint64_t h, uint32_t rgb) {
    if (!con.ready) return;
    struct surface s = framebuffer_surface();
    surface_fill_rect(&s, (int64_t)x, (int64_t)y, (int64_t)w, (int64_t)h, rgb);
}

static void draw_glyph(uint64_t px, uint64_t py, unsigned char ch, uint32_t rgb) {
    const unsigned char *glyph = font8x8_basic[ch & 0x7F];

    for (uint64_t row = 0; row < GLYPH_H; row++) {
        unsigned char bits = glyph[row];
        for (uint64_t col = 0; col < GLYPH_W; col++) {
            if (bits & (1u << col)) {
                console_draw_rect(px + col * SCALE, py + row * SCALE, SCALE, SCALE, rgb);
            }
        }
    }
}

void console_fill(uint32_t rgb) {
    console_draw_rect(0, 0, con.width, con.height, rgb);
}

static void scroll_up(void) {
    uint64_t band = CONSOLE_CELL_H * con.pitch;
    uint64_t total = con.height * con.pitch;
    uint8_t *dst = con.fb;
    uint8_t *src = con.fb + band;

    for (uint64_t i = 0; i < total - band; i++) {
        dst[i] = src[i];
    }
    console_draw_rect(0, con.height - CONSOLE_CELL_H, con.width, CONSOLE_CELL_H, con.bg);
}

bool console_init(struct limine_framebuffer *fb) {
    con.ready = false;

    if (fb == NULL || fb->address == NULL) {
        return false;
    }
    if (fb->bpp != 32 || fb->memory_model != LIMINE_FRAMEBUFFER_RGB) {
        return false;
    }
    if (fb->width < CONSOLE_CELL_W * 8 || fb->height < CONSOLE_CELL_H * 4) {
        return false;
    }

    con.fb         = (uint8_t *)fb->address;
    con.width      = fb->width;
    con.height     = fb->height;
    con.pitch      = fb->pitch;
    con.red_size   = fb->red_mask_size;
    con.red_shift  = fb->red_mask_shift;
    con.green_size = fb->green_mask_size;
    con.green_shift = fb->green_mask_shift;
    con.blue_size  = fb->blue_mask_size;
    con.blue_shift = fb->blue_mask_shift;
    con.cols       = con.width / CONSOLE_CELL_W;
    con.rows       = con.height / CONSOLE_CELL_H;
    con.cx         = 0;
    con.cy         = 0;
    con.fg         = 0xE6EDF3;
    con.bg         = 0x0B1020;
    con.ready      = true;

    console_fill(con.bg);
    return true;
}

bool console_ready(void) {
    return con.ready;
}

void console_detach_framebuffer(void) {
    con.ready = false;
}

void console_clear(void) {
    if (!con.ready) {
        return;
    }
    console_fill(con.bg);
    con.cx = 0;
    con.cy = 0;
}

void console_set_colors(uint32_t fg, uint32_t bg) {
    con.fg = fg;
    con.bg = bg;
    if (con.ready) {
        console_fill(con.bg);
        con.cx = 0;
        con.cy = 0;
    }
}

void console_putc(char c) {
    if (!con.ready) {
        return;
    }

    switch (c) {
        case '\n':
            con.cx = 0;
            con.cy++;
            break;
        case '\r':
            con.cx = 0;
            break;
        case '\t': {
            uint64_t next = (con.cx + 4) & ~(uint64_t)3;
            while (con.cx < next) {
                console_putc(' ');
            }
            return;
        }
        case '\b':
            if (con.cx > 0) {
                con.cx--;
                console_draw_rect(con.cx * CONSOLE_CELL_W, con.cy * CONSOLE_CELL_H,
                                  CONSOLE_CELL_W, CONSOLE_CELL_H, con.bg);
            }
            return;
        default:
            draw_glyph(con.cx * CONSOLE_CELL_W, con.cy * CONSOLE_CELL_H,
                       (unsigned char)c, con.fg);
            con.cx++;
            if (con.cx >= con.cols) {
                con.cx = 0;
                con.cy++;
            }
            break;
    }

    while (con.cy >= con.rows) {
        scroll_up();
        con.cy--;
    }
}

void console_write(const char *text) {
    if (text == NULL) {
        return;
    }
    while (*text != '\0') {
        console_putc(*text++);
    }
}

void console_draw_text(uint64_t x, uint64_t y, const char *text, uint32_t rgb) {
    if (!con.ready || text == NULL) {
        return;
    }
    while (*text != '\0') {
        if (*text != '\n') {
            draw_glyph(x, y, (unsigned char)*text, rgb);
            x += CONSOLE_CELL_W;
            if (x + CONSOLE_CELL_W > con.width) {
                x = 0;
                y += CONSOLE_CELL_H;
            }
        } else {
            x = 0;
            y += CONSOLE_CELL_H;
        }
        text++;
    }
}

void console_draw_line(uint64_t x0, uint64_t y0, uint64_t x1, uint64_t y1,
                       uint32_t rgb) {
    if (!con.ready) return;
    struct surface s = framebuffer_surface();
    surface_line(&s, (int64_t)x0, (int64_t)y0, (int64_t)x1, (int64_t)y1, rgb);
}

void console_draw_circle(uint64_t cx, uint64_t cy, uint64_t r, uint32_t rgb) {
    if (!con.ready || r == 0) return;
    struct surface s = framebuffer_surface();
    surface_circle(&s, (int64_t)cx, (int64_t)cy, (int64_t)r, rgb);
}

void console_blit(uint64_t x, uint64_t y, uint64_t w, uint64_t h,
                  const uint32_t *pixels) {
    if (!con.ready || pixels == NULL || w == 0 || h == 0) {
        return;
    }
    if (x >= con.width || y >= con.height) {
        return;
    }
    if (x + w > con.width) w = con.width - x;
    if (y + h > con.height) h = con.height - y;

    for (uint64_t row = 0; row < h; row++) {
        uint32_t *line = (uint32_t *)(con.fb + (y + row) * con.pitch) + x;
        for (uint64_t col = 0; col < w; col++) {
            line[col] = pack_rgb(pixels[row * w + col]);
        }
    }
}

/*
 * Software cursor with save-under. The pixels the cursor covers are copied
 * before drawing and put back when it moves or hides, so a moving cursor
 * leaves no trail on the framebuffer (the first version wrote white pixels
 * straight into the screen and never restored them).
 */
#define CURSOR_W 12
#define CURSOR_H 18

static uint64_t cursor_x;
static uint64_t cursor_y;
static bool cursor_visible;
static bool cursor_saved;
static uint32_t cursor_under[CURSOR_W * CURSOR_H];

/* A 12x18 arrow: column heights give the pointer its shape. */
static const uint8_t cursor_shape[CURSOR_H] = {
    12, 12, 12, 12, 12, 12, 12, 12, 12, 11, 10, 9, 7, 5, 3, 2, 1, 1,
};

static void cursor_save_under(void) {
    if (!con.ready) return;
    for (uint64_t row = 0; row < CURSOR_H; row++) {
        for (uint64_t col = 0; col < CURSOR_W; col++) {
            uint64_t px = cursor_x + col;
            uint64_t py = cursor_y + row;
            uint32_t value = 0;
            if (px < con.width && py < con.height) {
                const uint32_t *line =
                    (const uint32_t *)(con.fb + py * con.pitch);
                value = line[px];
            }
            cursor_under[row * CURSOR_W + col] = value;
        }
    }
    cursor_saved = true;
}

static void cursor_restore(void) {
    if (!con.ready || !cursor_saved) return;
    for (uint64_t row = 0; row < CURSOR_H; row++) {
        for (uint64_t col = 0; col < CURSOR_W; col++) {
            uint64_t px = cursor_x + col;
            uint64_t py = cursor_y + row;
            if (px < con.width && py < con.height) {
                uint32_t *line = (uint32_t *)(con.fb + py * con.pitch);
                line[px] = cursor_under[row * CURSOR_W + col];
            }
        }
    }
    cursor_saved = false;
}

void console_draw_cursor(uint64_t x, uint64_t y, uint64_t w, uint64_t h) {
    (void)w;
    (void)h;
    if (!con.ready) return;
    if (cursor_visible) cursor_restore();
    cursor_x = x;
    cursor_y = y;
    cursor_save_under();
    cursor_visible = true;

    for (uint64_t row = 0; row < CURSOR_H; row++) {
        uint64_t width = cursor_shape[row];
        if (width > CURSOR_W) width = CURSOR_W;
        for (uint64_t col = 0; col < width; col++) {
            bool edge = (col == 0) || (col + 1 == width) || row == 0 ||
                        row + 1 == CURSOR_H;
            console_draw_rect(x + col, y + row, 1, 1,
                              edge ? 0x000000 : 0xFFFFFF);
        }
    }
}

void console_hide_cursor(void) {
    cursor_restore();
    cursor_visible = false;
}

/* Double buffering: this console draws to a single buffer, so a swap has
 * nothing to do and console_double_buffered() reports the truth. */
void console_swap_buffers(void) {
    /* Single-buffer console: nothing to present. */
}

bool console_double_buffered(void) {
    return false;
}

/* ---- boot-time self test ---------------------------------------------- */

bool console_self_test(void) {
    enum { W = 64, H = 48 };
    static uint32_t pixels[W * H];

    struct surface s;
    s.base = (uint8_t *)pixels;
    s.width = W;
    s.height = H;
    s.pitch = W * 4;
    s.packed = false;

    for (int i = 0; i < W * H; i++) pixels[i] = 0;

    /* Rectangle: exact coverage, and nothing outside it. */
    surface_fill_rect(&s, 10, 10, 20, 5, 0xFF0000);
    if (pixels[10 * W + 10] != 0xFF0000) return false;
    if (pixels[14 * W + 29] != 0xFF0000) return false;
    if (pixels[14 * W + 30] != 0) return false;
    if (pixels[15 * W + 10] != 0) return false;

    /* Negative origin is clipped, not wrapped. */
    for (int i = 0; i < W * H; i++) pixels[i] = 0;
    surface_fill_rect(&s, -4, -4, 10, 10, 0x00FF00);
    if (pixels[0] != 0x00FF00) return false;
    if (pixels[5 * W + 5] != 0x00FF00) return false;
    if (pixels[6 * W + 5] != 0) return false;

    /* Fully off-screen rectangles draw nothing. */
    for (int i = 0; i < W * H; i++) pixels[i] = 0;
    surface_fill_rect(&s, W + 10, H + 10, 10, 10, 0xFFFFFF);
    surface_fill_rect(&s, -20, 5, 10, 10, 0xFFFFFF);
    for (int i = 0; i < W * H; i++) {
        if (pixels[i] != 0) return false;
    }

    /* A diagonal line visits exactly one pixel per step. */
    surface_line(&s, 0, 0, 63, 47, 0x123456);
    int lit = 0;
    for (int i = 0; i < W * H; i++) {
        if (pixels[i] == 0x123456) lit++;
    }
    if (lit != 64) return false;
    if (pixels[0] != 0x123456) return false;
    if (pixels[47 * W + 63] != 0x123456) return false;

    /* Circle: the four cardinal points and symmetry. */
    for (int i = 0; i < W * H; i++) pixels[i] = 0;
    surface_circle(&s, 32, 24, 10, 0xABCDEF);
    if (pixels[24 * W + 42] != 0xABCDEF) return false;
    if (pixels[24 * W + 22] != 0xABCDEF) return false;
    if (pixels[34 * W + 32] != 0xABCDEF) return false;
    if (pixels[14 * W + 32] != 0xABCDEF) return false;
    /* Nothing is drawn outside the bounding box. */
    if (pixels[24 * W + 43] != 0) return false;
    if (pixels[13 * W + 32] != 0) return false;

    kprintf("SELFTEST    : console rect/line/circle ok\n");
    return true;
}
