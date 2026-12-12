/* EchOS — Pacific. The compositor and each translucent panel sample
 * the same curves, even when repainting only a few pixels. */
#include <echos/wallpaper.h>

#define SPAN 1024
#define BANDS 7

/* The first and last knots extend the tangent beyond the screen. */
struct wave {
    int16_t height[7];
    uint32_t left, right, shade;
};
static const struct wave waves[BANDS] = {
    {{  0,   0,   0,   0,   0,   0,   0}, 0x662FD7, 0x101753, 0x1469D9},
    {{ 80,  61, 231, 192,  48,  12,-100}, 0xCF8CFF, 0x3D2AB2, 0xEC518B},
    {{370, 207, 308, 253, 124,  70,  10}, 0xFFCE7C, 0xFF7B58, 0xEF185C},
    {{361, 228, 340, 430, 268,  92, 162}, 0xFF8463, 0xFF366A, 0x921566},
    {{425, 282, 382, 470, 374, 267, 419}, 0xBD55CC, 0x4434D5, 0x0F0B63},
    {{626, 626, 440, 546, 517, 306, 293}, 0x22D5FA, 0x3189FF, 0x0834AD},
    {{670, 665, 528, 602, 626, 420, 426}, 0x184BD7, 0x19CDE5, 0x080F55},
};

struct column {
    int32_t edge[BANDS + 1];
    uint32_t colour[BANDS];
};
static struct column columns[SPAN + 1];

static int32_t curve(const int16_t *p, int32_t t) {
    int32_t a = p[2] - p[0];
    int32_t b = 2*p[0] - 5*p[1] + 4*p[2] - p[3];
    int32_t c = 3*(p[1] - p[2]) + p[3] - p[0];
    return 256 * p[1] + (int32_t)((int64_t)t * (65536*a + 256*b*t + c*t*t) / 131072);
}

static const struct column *profile(int32_t x) {
    struct column *c = &columns[x];
    if (!c->edge[BANDS]) {
        for (int i = 0; i < BANDS; i++) {
            int segment = x == SPAN ? 3 : x / 256;
            c->edge[i] = curve(waves[i].height + segment, x - 256 * segment);
            c->colour[i] = gfx_blend(waves[i].left, waves[i].right, x / 4);
        }
        c->edge[BANDS] = 810 * 256;
    }
    return c;
}

uint32_t wallpaper_pixel(int32_t x, int32_t y, int32_t width, int32_t height) {
    if (x < 0 || y < 0 || x >= width || y >= height) return 0x101943;
    /* Interpolate the two closest samples so a wide display never
     * repeats the same stair step at a diagonal edge. */
    int32_t u = (int32_t)((int64_t)x * SPAN * 256 / width);
    x = u / 256;
    y = y * (800 * 256) / height;
    const struct column *c = profile(x);
    int i = BANDS - 1;
    const struct column *next = profile(x + 1);
    int32_t end = c->edge[BANDS], start;
    for (;;) {
        start = c->edge[i] + (next->edge[i] - c->edge[i]) * (u % 256) / 256;
        if (y >= start || !i) break;
        end = start;
        i--;
    }
    int32_t dy = y - start;
    int32_t span = end - start;
    int32_t t = dy * 255 / span;
    uint32_t rgb = gfx_blend(c->colour[i], waves[i].shade, t * (510 - t) / 255);
    if (i && dy < 28 * 256) {
        int32_t glow = 28 - dy / 256;
        rgb = gfx_blend(rgb, 0xFFEEFF, glow * glow / 16);
        if (dy < 256) rgb = gfx_blend(waves[i - 1].shade, rgb, dy);
    }
    return rgb;
}

void wallpaper_sample(struct gfx_surface *surface, int32_t origin_x,
                      int32_t origin_y, int32_t width, int32_t height) {
    if (surface == NULL || surface->pixels == NULL) {
        return;
    }
    for (int32_t row = 0; row < surface->height; row++) {
        for (int32_t column = 0; column < surface->width; column++) {
            surface->pixels[(uint64_t)row * (uint64_t)surface->stride +
                            (uint64_t)column] =
                wallpaper_pixel(origin_x + column, origin_y + row, width,
                                height);
        }
    }
}

void wallpaper_fill(struct gfx_surface *surface, struct gfx_rect r,
                    int32_t width, int32_t height) {
    if (surface == NULL || surface->pixels == NULL) {
        return;
    }
    struct gfx_rect bounds = {0, 0, width, height};
    r = gfx_intersect(r, bounds);
    if (gfx_rect_empty(r)) {
        return;
    }
    for (int32_t row = 0; row < r.h; row++) {
        int32_t y = r.y + row;
        for (int32_t column = 0; column < r.w; column++) {
            int32_t x = r.x + column;
            surface->pixels[(uint64_t)y * (uint64_t)surface->stride +
                            (uint64_t)x] = wallpaper_pixel(x, y, width, height);
        }
    }
}
