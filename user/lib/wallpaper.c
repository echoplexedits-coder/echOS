/*
 * EchOS — the wallpaper.
 *
 * One pure function per pixel, mirrored exactly by the visual test so a
 * screenshot can prove the wallpaper really is on the screen:
 *
 *   gradient   a vertical blend from #080D18 to #10192B
 *   aura       two soft elliptical glows (cyan upper right, violet lower
 *              left) whose alpha falls off quadratically to the edge
 *   emblem     a thin accent ring in the lower right corner
 *   wordmark   "EchOS" in the lower left, drawn by the paint, not the
 *              pixel function, so it never lands under a test sample
 *
 * No floating point and no tables: every step is integer, so the server
 * and the test agree bit for bit, and a partial repaint is cheap.
 */

#include <echos/wallpaper.h>
#include <echos/design.h>

#define WALL_TOP    DS_BG_PRIMARY  /* 0x080D18 */
#define WALL_BOTTOM 0x10192Bu

/* Radius of the emblem ring: a ninth of the screen height, so it scales
 * with the display instead of being a fixed circle. */
static int32_t emblem_radius(int32_t height) {
    int32_t radius = height / 9;
    return radius < 6 ? 6 : radius;
}

/* Blend `rgb` towards `glow` by `alpha` (0..255), the same integer
 * rounding the surface rasteriser uses. */
static uint32_t tint(uint32_t rgb, uint32_t glow, uint32_t alpha) {
    return gfx_blend(rgb, glow, alpha);
}

static uint32_t glow(uint32_t rgb, int32_t nx, int32_t ny, uint32_t color,
                     uint32_t peak) {
    int64_t d2 = (int64_t)nx * (int64_t)nx + (int64_t)ny * (int64_t)ny;
    if (d2 >= 65536) {
        return rgb;
    }
    uint32_t alpha = (uint32_t)(((int64_t)peak * (65536 - d2)) / 65536);
    if (alpha == 0) {
        return rgb;
    }
    return tint(rgb, color, alpha);
}

uint32_t wallpaper_pixel(int32_t x, int32_t y, int32_t width, int32_t height) {
    if (width <= 0 || height <= 0) {
        return WALL_TOP;
    }
    int32_t span = height > 1 ? height - 1 : 1;
    uint32_t alpha = (uint32_t)(((int64_t)y * 255) / span);
    uint32_t rgb = gfx_blend(WALL_TOP, WALL_BOTTOM, alpha);

    /* Aura one: cyan, centred at (3/4 w, 2/9 h), half the screen wide. */
    int32_t rx1 = width / 2 > 0 ? width / 2 : 1;
    int32_t ry1 = height / 2 > 0 ? height / 2 : 1;
    rgb = glow(rgb, (x - width * 3 / 4) * 256 / rx1,
               (y - height * 2 / 9) * 256 / ry1, DS_CYAN, 26);

    /* Aura two: violet, centred at (1/6 w, 3/5 h), a third of the width. */
    int32_t rx2 = width / 3 > 0 ? width / 3 : 1;
    int32_t ry2 = height / 3 > 0 ? height / 3 : 1;
    rgb = glow(rgb, (x - width / 6) * 256 / rx2,
               (y - height * 3 / 5) * 256 / ry2, DS_VIOLET, 16);

    /* Emblem: a two pixel accent ring, lower right, clear of the dock. */
    int32_t radius = emblem_radius(height);
    int32_t ex = width * 4 / 5;
    int32_t ey = height * 4 / 5;
    int64_t dx = x - ex;
    int64_t dy = y - ey;
    int64_t d2 = dx * dx + dy * dy;
    if (d2 <= (int64_t)radius * radius &&
        d2 >= (int64_t)(radius - 2) * (radius - 2)) {
        rgb = tint(rgb, DS_ACCENT, 110);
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

    /* The wordmark sits in the lower left, above the dock's margin. It is
     * drawn with the same font and tracking as the rest of the system, so
     * a repaint of that rectangle restores it byte for byte. */
    struct gfx_rect mark = {16, height - 46, 72, 18};
    if (gfx_rect_overlap(r, mark)) {
        gfx_text_tracked(surface, 16, height - 42, "EchOS", 1, 2,
                         DS_TEXT_MUTED);
    }
}
