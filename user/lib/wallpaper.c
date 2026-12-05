/*
 * EchOS — the wallpaper: "Aurora".
 *
 * One pure function per pixel, mirrored exactly by the visual test so a
 * screenshot can prove the wallpaper really is on the screen:
 *
 *   field    a vertical blend from near-black navy to a graphite blue,
 *            with a quiet radial lift behind the composition
 *   ribbons  two luminous bands that flow across the upper two thirds of
 *            the screen, each one a quadratic curve with a soft edge and
 *            an intensity that fades towards both ends
 *   emblem   a large, very faint geometric mark (a ring with a notch and a
 *            core) at the right third of the screen
 *   wordmark "EchOS" in the lower left, drawn by the paint, not the pixel
 *            function, so it never lands under a test sample
 *
 * No floating point and no tables: every step is integer, so the server
 * and the test agree bit for bit, and a partial repaint is cheap.
 */

#include <echos/wallpaper.h>
#include <echos/design.h>

#define WALL_TOP    0x05080Fu
#define WALL_BOTTOM 0x0E1726u

/* Blend `rgb` towards `glow` by `alpha` (0..255), the same integer
 * rounding the surface rasteriser uses. */
static uint32_t tint(uint32_t rgb, uint32_t glow, uint32_t alpha) {
    return gfx_blend(rgb, glow, alpha);
}

/* A soft elliptical glow: `peak` is its alpha at the centre, falling to
 * zero at the ellipse edge. */
static uint32_t glow(uint32_t rgb, int32_t nx, int32_t ny, uint32_t colour,
                     uint32_t peak) {
    int64_t d2 = (int64_t)nx * (int64_t)nx + (int64_t)ny * (int64_t)ny;
    if (d2 >= 65536) {
        return rgb;
    }
    uint32_t alpha = (uint32_t)(((int64_t)peak * (65536 - d2)) / 65536);
    if (alpha == 0) {
        return rgb;
    }
    return tint(rgb, colour, alpha);
}

/*
 * One flowing ribbon. The curve is `y = origin + (x - centre)^2 / curve`,
 * so it enters high on the left, sweeps down through the middle and rises
 * again on the right; the band is `half` pixels thick with a quadratic
 * falloff and fades out towards the screen edges. Because the curve is
 * evaluated per pixel from integers only, the wallpaper stays a function
 * of the position and a partial repaint reproduces it exactly.
 */
static uint32_t ribbon(uint32_t rgb, int32_t x, int32_t y, int32_t width,
                       int32_t origin, int32_t centre,
                       int32_t curve, int32_t half, uint32_t colour,
                       uint32_t peak) {
    if (curve <= 0 || half <= 0) {
        return rgb;
    }
    int64_t dx = (int64_t)x - centre;
    int32_t base = origin + (int32_t)(dx * dx / curve);
    int32_t dy = y - base;
    if (dy < 0) {
        dy = -dy;
    }
    if (dy >= half) {
        return rgb;
    }

    /* Falloff across the band: 255 at the core, 0 at the edge. */
    int64_t across = (int64_t)(half - dy) * 1000 / half;
    uint32_t band = (uint32_t)((across * across) / 1000);

    /* Fade towards the left and right edges so the band has no ends. */
    int32_t edge = width / 5;
    if (edge < 1) {
        edge = 1;
    }
    uint32_t ends = 255;
    if (x < edge) {
        ends = (uint32_t)((int64_t)x * 255 / edge);
    } else if (x > width - edge) {
        ends = (uint32_t)((int64_t)(width - x) * 255 / edge);
    }
    uint32_t alpha = (uint32_t)((uint64_t)peak * band * ends / (1000u * 255u));
    if (alpha == 0) {
        return rgb;
    }
    return tint(rgb, colour, alpha);
}

uint32_t wallpaper_pixel(int32_t x, int32_t y, int32_t width, int32_t height) {
    if (width <= 0 || height <= 0) {
        return WALL_TOP;
    }
    int32_t span = height > 1 ? height - 1 : 1;
    uint32_t alpha = (uint32_t)(((int64_t)y * 240) / span);
    uint32_t rgb = gfx_blend(WALL_TOP, WALL_BOTTOM, alpha);

    /* A broad, quiet lift behind the composition, so the field is not a
     * flat gradient. */
    rgb = glow(rgb, (x - width / 2) * 256 / (width > 0 ? width : 1),
               (y - height / 2) * 256 / (height > 0 ? height : 1), DS_ACCENT_DEEP,
               9);

    /* Two flowing aurora bands: a wide muted blue one and a narrower
     * violet one above it. */
    rgb = ribbon(rgb, x, y, width, height * 30 / 100, width * 55 / 100,
                 width * 5 / 2, height / 5, DS_ACCENT, 62);
    rgb = ribbon(rgb, x, y, width, height * 22 / 100, width * 30 / 100,
                 width * 11 / 4, height / 9, DS_VIOLET, 40);

    /* The emblem, faint: a ring at the right third, with a notch at the
     * top so it is a mark rather than a circle. */
    int32_t radius = height / 5;
    if (radius < 24) {
        radius = 24;
    }
    int32_t ex = width * 72 / 100;
    int32_t ey = height * 47 / 100;
    int64_t dx = x - ex;
    int64_t dy = y - ey;
    int64_t d2 = dx * dx + dy * dy;
    int32_t band = radius / 14 > 1 ? radius / 14 : 1;
    if (d2 <= (int64_t)radius * radius &&
        d2 >= (int64_t)(radius - band) * (radius - band) && !(dy < 0 && dx * 2 < band && dx * 2 > -band)) {
        rgb = tint(rgb, DS_ACCENT_BRIGHT, 26);
    }

    /* A very quiet core dot inside the emblem. */
    if (d2 <= (int64_t)(radius / 9) * (radius / 9)) {
        rgb = tint(rgb, DS_ACCENT_BRIGHT, 22);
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
    struct gfx_rect mark = {20, height - 44, 76, 18};
    if (gfx_rect_overlap(r, mark)) {
        gfx_text_tracked(surface, 20, height - 40, "EchOS", 1, 3,
                         DS_TEXT_MUTED);
    }
}
