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

#include "font8x8_basic.h"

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

void console_draw_rect(uint64_t x, uint64_t y, uint64_t w, uint64_t h, uint32_t rgb) {
    if (!con.ready || w == 0 || h == 0) {
        return;
    }
    if (x >= con.width || y >= con.height) {
        return;
    }
    if (x + w > con.width) {
        w = con.width - x;
    }
    if (y + h > con.height) {
        h = con.height - y;
    }

    uint32_t color = pack_rgb(rgb);
    for (uint64_t row = 0; row < h; row++) {
        uint32_t *line = (uint32_t *)(con.fb + (y + row) * con.pitch) + x;
        for (uint64_t col = 0; col < w; col++) {
            line[col] = color;
        }
    }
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
    if (!con.ready) {
        return;
    }
    /* Bresenham's line algorithm */
    int64_t dx = (int64_t)x1 - (int64_t)x0;
    int64_t dy = (int64_t)y1 - (int64_t)y0;
    int64_t sx = dx >= 0 ? 1 : -1;
    int64_t sy = dy >= 0 ? 1 : -1;
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    int64_t err = dx - dy;

    uint64_t x = x0, y = y0;
    for (;;) {
        console_draw_rect(x, y, 1, 1, rgb);
        if (x == x1 && y == y1) break;
        int64_t e2 = 2 * err;
        if (e2 > -dy) { err -= dy; x += (uint64_t)sx; }
        if (e2 < dx) { err += dx; y += (uint64_t)sy; }
    }
}

void console_draw_circle(uint64_t cx, uint64_t cy, uint64_t r, uint32_t rgb) {
    if (!con.ready || r == 0) {
        return;
    }
    /* Midpoint circle algorithm */
    int64_t x = (int64_t)r;
    int64_t y = 0;
    int64_t d = 1 - (int64_t)r;
    while (x >= y) {
        console_draw_rect((uint64_t)(cx + x), (uint64_t)(cy + y), 1, 1, rgb);
        console_draw_rect((uint64_t)(cx - x), (uint64_t)(cy + y), 1, 1, rgb);
        console_draw_rect((uint64_t)(cx + x), (uint64_t)(cy - y), 1, 1, rgb);
        console_draw_rect((uint64_t)(cx - x), (uint64_t)(cy - y), 1, 1, rgb);
        console_draw_rect((uint64_t)(cx + y), (uint64_t)(cy + x), 1, 1, rgb);
        console_draw_rect((uint64_t)(cx - y), (uint64_t)(cy + x), 1, 1, rgb);
        console_draw_rect((uint64_t)(cx + y), (uint64_t)(cy - x), 1, 1, rgb);
        console_draw_rect((uint64_t)(cx - y), (uint64_t)(cy - x), 1, 1, rgb);
        y++;
        if (d <= 0) {
            d += 2 * y + 1;
        } else {
            x--;
            d += 2 * (y - x) + 1;
        }
    }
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

/* Cursor rendering - simple arrow cursor. */
static uint64_t cursor_x = 0, cursor_y = 0;
static bool cursor_visible = false;

void console_draw_cursor(uint64_t x, uint64_t y, uint64_t w, uint64_t h) {
    if (!con.ready) return;
    cursor_x = x;
    cursor_y = y;
    cursor_visible = true;
    /* Draw a simple 16x16 cursor as a triangle. */
    for (uint64_t i = 0; i < 16; i++) {
        console_draw_rect(x, y + i, 1, 1, 0xFFFFFF);
        if (i < 8) {
            console_draw_rect(x + 1, y + i, i, 1, 0xFFFFFF);
        }
    }
}

void console_hide_cursor(void) {
    cursor_visible = false;
}

/* Double buffering - for now, single buffer (no-op swap). */
void console_swap_buffers(void) {
    /* No-op: single buffer mode. */
}

bool console_double_buffered(void) {
    return false;
}
