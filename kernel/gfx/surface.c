/*
 * EchOS — rendering surfaces and drawing primitives (Milestone 19).
 *
 * Every primitive ends up in store(), which enforces the surface bounds and
 * the active clip rectangle. That is why a rectangle with a negative origin is
 * clipped instead of wrapping around, and why a primitive cannot draw over a
 * panel or outside a window's client area.
 *
 * The rasterisers are integer-only: the kernel is compiled with
 * -mgeneral-regs-only, so there is no floating point anywhere in here.
 */

#include <echos/gfx.h>
#include <echos/heap.h>
#include <echos/kprintf.h>

#include <echos/font8x8_basic.h>

#define GFX_GLYPH 8
#define GFX_MAX_SURFACE_PIXELS (16u * 1024u * 1024u) /* 64 MiB at 4 B/px */
#define GFX_MAX_DIMENSION 16384

/* ---- geometry ---------------------------------------------------------- */

bool gfx_rect_empty(struct gfx_rect r) {
    return r.w <= 0 || r.h <= 0;
}

struct gfx_rect gfx_intersect(struct gfx_rect a, struct gfx_rect b) {
    struct gfx_rect out;
    int32_t ax1 = a.x + a.w;
    int32_t ay1 = a.y + a.h;
    int32_t bx1 = b.x + b.w;
    int32_t by1 = b.y + b.h;

    out.x = a.x > b.x ? a.x : b.x;
    out.y = a.y > b.y ? a.y : b.y;
    int32_t x1 = ax1 < bx1 ? ax1 : bx1;
    int32_t y1 = ay1 < by1 ? ay1 : by1;
    out.w = x1 - out.x;
    out.h = y1 - out.y;
    if (out.w < 0) out.w = 0;
    if (out.h < 0) out.h = 0;
    return out;
}

bool gfx_rect_contains(struct gfx_rect r, int32_t x, int32_t y) {
    return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}

bool gfx_rect_overlap(struct gfx_rect a, struct gfx_rect b) {
    return !gfx_rect_empty(gfx_intersect(a, b));
}

/* ---- surface lifetime -------------------------------------------------- */

bool gfx_surface_create(struct gfx_surface *surface, int32_t width, int32_t height) {
    if (surface == NULL) return false;
    surface->pixels = NULL;
    surface->width = 0;
    surface->height = 0;
    surface->stride = 0;
    surface->owned = false;
    surface->clipped = false;

    if (width <= 0 || height <= 0) return false;
    if (width > GFX_MAX_DIMENSION || height > GFX_MAX_DIMENSION) return false;

    uint64_t count = (uint64_t)(uint32_t)width * (uint64_t)(uint32_t)height;
    if (count == 0 || count > GFX_MAX_SURFACE_PIXELS) return false;

    uint32_t *pixels = (uint32_t *)kmalloc((size_t)(count * 4u));
    if (pixels == NULL) return false;

    for (uint64_t i = 0; i < count; i++) pixels[i] = 0;

    surface->pixels = pixels;
    surface->width = width;
    surface->height = height;
    surface->stride = width;
    surface->owned = true;
    return true;
}

void gfx_surface_destroy(struct gfx_surface *surface) {
    if (surface == NULL) return;
    if (surface->owned && surface->pixels != NULL) {
        kfree(surface->pixels);
    }
    surface->pixels = NULL;
    surface->width = 0;
    surface->height = 0;
    surface->stride = 0;
    surface->owned = false;
    surface->clipped = false;
}

void gfx_surface_wrap(struct gfx_surface *surface, void *pixels, int32_t width,
                      int32_t height, int32_t stride) {
    if (surface == NULL) return;
    surface->pixels = (uint32_t *)pixels;
    surface->width = width;
    surface->height = height;
    surface->stride = stride < width ? width : stride;
    surface->owned = false;
    surface->clipped = false;
}

void gfx_set_clip(struct gfx_surface *surface, struct gfx_rect clip) {
    if (surface == NULL) return;
    struct gfx_rect bounds = {0, 0, surface->width, surface->height};
    surface->clip = gfx_intersect(clip, bounds);
    surface->clipped = true;
}

void gfx_clear_clip(struct gfx_surface *surface) {
    if (surface == NULL) return;
    surface->clipped = false;
    surface->clip.x = 0;
    surface->clip.y = 0;
    surface->clip.w = 0;
    surface->clip.h = 0;
}

/* ---- pixel access and blending ----------------------------------------- */

uint32_t gfx_blend(uint32_t dst, uint32_t src, uint32_t alpha) {
    if (alpha == 0) return dst & 0xFFFFFFu;
    if (alpha >= 255) return src & 0xFFFFFFu;

    uint32_t out = 0;
    for (int shift = 0; shift <= 16; shift += 8) {
        uint32_t s = (src >> shift) & 0xFFu;
        uint32_t d = (dst >> shift) & 0xFFu;
        uint32_t v = (s * alpha + d * (255u - alpha) + 127u) / 255u;
        if (v > 255u) v = 255u;
        out |= (v & 0xFFu) << shift;
    }
    return out;
}

static void store(struct gfx_surface *surface, int32_t x, int32_t y, uint32_t rgb) {
    if (surface == NULL || surface->pixels == NULL) return;
    if (x < 0 || y < 0 || x >= surface->width || y >= surface->height) return;
    if (surface->clipped) {
        const struct gfx_rect *c = &surface->clip;
        if (x < c->x || y < c->y || x >= c->x + c->w || y >= c->y + c->h) return;
    }
    surface->pixels[(int64_t)y * surface->stride + x] = rgb & 0xFFFFFFu;
}

static uint32_t load(const struct gfx_surface *surface, int32_t x, int32_t y) {
    if (surface == NULL || surface->pixels == NULL) return 0;
    if (x < 0 || y < 0 || x >= surface->width || y >= surface->height) return 0;
    return surface->pixels[(int64_t)y * surface->stride + x] & 0xFFFFFFu;
}

/* Intersect a request with the surface bounds and the active clip. */
static bool clip_rect(const struct gfx_surface *surface, struct gfx_rect *r) {
    struct gfx_rect bounds = {0, 0, surface->width, surface->height};
    struct gfx_rect out = gfx_intersect(*r, bounds);
    if (surface->clipped) {
        out = gfx_intersect(out, surface->clip);
    }
    *r = out;
    return !gfx_rect_empty(out);
}

/* ---- primitives -------------------------------------------------------- */

void gfx_fill_rect(struct gfx_surface *surface, struct gfx_rect r, uint32_t rgb) {
    if (surface == NULL || surface->pixels == NULL) return;
    if (!clip_rect(surface, &r)) return;

    uint32_t color = rgb & 0xFFFFFFu;
    for (int32_t row = 0; row < r.h; row++) {
        uint32_t *line = surface->pixels + (int64_t)(r.y + row) * surface->stride + r.x;
        for (int32_t col = 0; col < r.w; col++) line[col] = color;
    }
}

void gfx_fill_rect_alpha(struct gfx_surface *surface, struct gfx_rect r,
                         uint32_t rgb, uint8_t alpha) {
    if (surface == NULL || surface->pixels == NULL) return;
    if (alpha == 0) return;
    if (!clip_rect(surface, &r)) return;

    for (int32_t row = 0; row < r.h; row++) {
        uint32_t *line = surface->pixels + (int64_t)(r.y + row) * surface->stride + r.x;
        for (int32_t col = 0; col < r.w; col++) {
            line[col] = gfx_blend(line[col], rgb, alpha);
        }
    }
}

void gfx_surface_fill(struct gfx_surface *surface, uint32_t rgb) {
    struct gfx_rect all = {0, 0, 0, 0};
    if (surface == NULL || surface->pixels == NULL) return;
    all.w = surface->width;
    all.h = surface->height;
    gfx_fill_rect(surface, all, rgb);
}

void gfx_surface_clear(struct gfx_surface *surface) {
    gfx_surface_fill(surface, 0x000000u);
}

void gfx_gradient_vertical(struct gfx_surface *surface, struct gfx_rect r,
                           uint32_t top, uint32_t bottom) {
    if (surface == NULL || surface->pixels == NULL) return;
    struct gfx_rect area = r;
    if (!clip_rect(surface, &area)) return;

    for (int32_t row = 0; row < area.h; row++) {
        uint32_t t = 0;
        if (r.h > 1) {
            t = (uint32_t)(((int64_t)(area.y + row - r.y) * 255) / (r.h - 1));
        }
        uint32_t color = gfx_blend(top, bottom, t);
        uint32_t *line = surface->pixels + (int64_t)(area.y + row) * surface->stride + area.x;
        for (int32_t col = 0; col < area.w; col++) line[col] = color;
    }
}

void gfx_gradient_horizontal(struct gfx_surface *surface, struct gfx_rect r,
                             uint32_t left, uint32_t right) {
    if (surface == NULL || surface->pixels == NULL) return;
    struct gfx_rect area = r;
    if (!clip_rect(surface, &area)) return;

    for (int32_t row = 0; row < area.h; row++) {
        uint32_t *line = surface->pixels + (int64_t)(area.y + row) * surface->stride + area.x;
        for (int32_t col = 0; col < area.w; col++) {
            uint32_t t = 0;
            if (r.w > 1) {
                t = (uint32_t)(((int64_t)(area.x + col - r.x) * 255) / (r.w - 1));
            }
            line[col] = gfx_blend(left, right, t);
        }
    }
}

void gfx_outline(struct gfx_surface *surface, struct gfx_rect r, int32_t thickness,
                 uint32_t rgb) {
    if (thickness <= 0 || gfx_rect_empty(r)) return;

    int32_t t = thickness;
    if (t > r.w) t = r.w;
    if (t > r.h) t = r.h;

    struct gfx_rect top = {r.x, r.y, r.w, t};
    struct gfx_rect bottom = {r.x, r.y + r.h - t, r.w, t};
    struct gfx_rect left = {r.x, r.y + t, t, r.h - 2 * t};
    struct gfx_rect right = {r.x + r.w - t, r.y + t, t, r.h - 2 * t};

    gfx_fill_rect(surface, top, rgb);
    gfx_fill_rect(surface, bottom, rgb);
    gfx_fill_rect(surface, left, rgb);
    gfx_fill_rect(surface, right, rgb);
}

int32_t gfx_isqrt(uint64_t value) {
    uint64_t root = 0;
    uint64_t bit = 1ull << 62;

    while (bit > value) bit >>= 2;
    while (bit != 0) {
        if (value >= root + bit) {
            value -= root + bit;
            root = (root >> 1) + bit;
        } else {
            root >>= 1;
        }
        bit >>= 2;
    }
    return (int32_t)root;
}

/*
 * A rounded rectangle is a filled rectangle whose top and bottom `radius`
 * rows are inset. For a row at distance `dy` from the corner circle centre,
 * the horizontal inset is `radius - floor(sqrt(radius^2 - dy^2))`, so the
 * corner pixels are cut away and the middle rows are full width.
 */
void gfx_round_rect(struct gfx_surface *surface, struct gfx_rect r, int32_t radius,
                    uint32_t rgb) {
    if (gfx_rect_empty(r)) return;

    int32_t limit = r.w < r.h ? r.w : r.h;
    if (limit <= 0) return;
    int32_t rad = radius;

    if (rad * 2 > limit) rad = limit / 2;
    if (rad <= 0) {
        gfx_fill_rect(surface, r, rgb);
        return;
    }

    for (int32_t row = 0; row < r.h; row++) {
        int32_t dy;
        if (row < rad) {
            dy = rad - row;
        } else if (row >= r.h - rad) {
            dy = row - (r.h - rad - 1);
        } else {
            struct gfx_rect band = {r.x, r.y + row, r.w, 1};
            gfx_fill_rect(surface, band, rgb);
            continue;
        }

        int64_t squared = (int64_t)rad * rad - (int64_t)dy * dy;
        int32_t inside = squared > 0 ? gfx_isqrt((uint64_t)squared) : 0;
        int32_t inset = rad - inside;
        if (inset < 0) inset = 0;
        if (inset * 2 >= r.w) continue;

        struct gfx_rect band = {r.x + inset, r.y + row, r.w - 2 * inset, 1};
        gfx_fill_rect(surface, band, rgb);
    }
}

void gfx_line(struct gfx_surface *surface, int32_t x0, int32_t y0, int32_t x1,
              int32_t y1, int32_t thickness, uint32_t rgb) {
    int32_t t = thickness < 1 ? 1 : thickness;
    int32_t dx = x1 - x0;
    int32_t dy = y1 - y0;
    int32_t sx = dx >= 0 ? 1 : -1;
    int32_t sy = dy >= 0 ? 1 : -1;
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;

    int32_t err = dx - dy;
    int32_t half = t / 2;

    for (;;) {
        if (t <= 1) {
            store(surface, x0, y0, rgb);
        } else {
            struct gfx_rect brush = {x0 - half, y0 - half, t, t};
            gfx_fill_rect(surface, brush, rgb);
        }

        if (x0 == x1 && y0 == y1) break;
        int32_t e2 = 2 * err;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 < dx) { err += dx; y0 += sy; }
    }
}

void gfx_disc(struct gfx_surface *surface, int32_t cx, int32_t cy, int32_t radius,
              uint32_t rgb) {
    if (radius <= 0) return;

    for (int32_t dy = -radius; dy <= radius; dy++) {
        int64_t squared = (int64_t)radius * radius - (int64_t)dy * dy;
        if (squared < 0) continue;
        int32_t half = gfx_isqrt((uint64_t)squared);
        struct gfx_rect band = {cx - half, cy + dy, half * 2 + 1, 1};
        gfx_fill_rect(surface, band, rgb);
    }
}

/* ---- blitting ---------------------------------------------------------- */

void gfx_blit_region(struct gfx_surface *dst, int32_t dx, int32_t dy,
                     const struct gfx_surface *src, int32_t sx, int32_t sy,
                     int32_t w, int32_t h) {
    if (dst == NULL || dst->pixels == NULL) return;
    if (src == NULL || src->pixels == NULL) return;

    for (int32_t row = 0; row < h; row++) {
        int32_t source_y = sy + row;
        if (source_y < 0 || source_y >= src->height) continue;
        for (int32_t col = 0; col < w; col++) {
            int32_t source_x = sx + col;
            if (source_x < 0 || source_x >= src->width) continue;
            uint32_t pixel = src->pixels[(int64_t)source_y * src->stride + source_x];
            store(dst, dx + col, dy + row, pixel);
        }
    }
}

void gfx_blit(struct gfx_surface *dst, int32_t x, int32_t y,
              const struct gfx_surface *src) {
    if (src == NULL) return;
    gfx_blit_region(dst, x, y, src, 0, 0, src->width, src->height);
}

void gfx_blit_alpha(struct gfx_surface *dst, int32_t x, int32_t y,
                    const struct gfx_surface *src, uint8_t alpha) {
    if (dst == NULL || dst->pixels == NULL) return;
    if (src == NULL || src->pixels == NULL) return;
    if (alpha == 0) return;

    for (int32_t row = 0; row < src->height; row++) {
        for (int32_t col = 0; col < src->width; col++) {
            int32_t target_x = x + col;
            int32_t target_y = y + row;
            if (target_x < 0 || target_y < 0 ||
                target_x >= dst->width || target_y >= dst->height) {
                continue;
            }
            uint32_t pixel = src->pixels[(int64_t)row * src->stride + col];
            uint32_t under = load(dst, target_x, target_y);
            store(dst, target_x, target_y, gfx_blend(under, pixel, alpha));
        }
    }
}

/* ---- text -------------------------------------------------------------- */

int32_t gfx_text_width(const char *text, uint8_t scale) {
    if (text == NULL) return 0;
    int32_t count = 0;
    while (text[count] != '\0') count++;
    uint32_t s = scale == 0 ? 1 : scale;
    return count * GFX_GLYPH * (int32_t)s;
}

static void draw_glyph(struct gfx_surface *surface, int32_t x, int32_t y,
                       char ch, uint8_t scale, uint32_t fg, bool solid, uint32_t bg) {
    const unsigned char *glyph = font8x8_basic[(unsigned char)ch & 0x7F];
    uint32_t s = scale == 0 ? 1 : scale;

    for (int32_t row = 0; row < GFX_GLYPH; row++) {
        unsigned char bits = glyph[row];
        for (int32_t col = 0; col < GFX_GLYPH; col++) {
            bool set = (bits & (1u << col)) != 0;
            struct gfx_rect cell = {x + col * (int32_t)s, y + row * (int32_t)s,
                                    (int32_t)s, (int32_t)s};
            if (set) {
                gfx_fill_rect(surface, cell, fg);
            } else if (solid) {
                gfx_fill_rect(surface, cell, bg);
            }
        }
    }
}

void gfx_text_bg(struct gfx_surface *surface, int32_t x, int32_t y,
                 const char *text, uint8_t scale, uint32_t fg, uint32_t bg) {
    if (surface == NULL || text == NULL) return;
    uint32_t s = scale == 0 ? 1 : scale;
    int32_t step = GFX_GLYPH * (int32_t)s;

    while (*text != '\0') {
        if (*text == '\n') {
            x = 0;
            y += step;
        } else {
            draw_glyph(surface, x, y, *text, scale, fg, true, bg);
            x += step;
        }
        text++;
    }
}

void gfx_text(struct gfx_surface *surface, int32_t x, int32_t y,
              const char *text, uint8_t scale, uint32_t fg) {
    if (surface == NULL || text == NULL) return;
    uint32_t s = scale == 0 ? 1 : scale;
    int32_t step = GFX_GLYPH * (int32_t)s;

    while (*text != '\0') {
        if (*text == '\n') {
            x = 0;
            y += step;
        } else {
            draw_glyph(surface, x, y, *text, scale, fg, false, 0);
            x += step;
        }
        text++;
    }
}
