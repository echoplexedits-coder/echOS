/*
 * EchOS — user-space rendering surfaces.
 *
 * The same rules as the kernel compositor (Milestone 19), reimplemented for
 * ring 3 because the kernel no longer draws an application's window:
 *
 *   - store() is the single pixel writer, so clipping cannot be forgotten;
 *   - blending is integer `(s*a + d*(255-a) + 127) / 255`, rounded;
 *   - rounded corners inset by radius - isqrt(radius^2 - dy^2), so the
 *     corner is round rather than merely chamfered;
 *   - text is the shared public-domain 8x8 font (include/echos/
 *     font8x8_basic.h), the same bitmap the kernel console knows.
 *
 * A surface never allocates: it wraps memory the caller owns (the window's
 * shared buffer, or the server's copy of the framebuffer), which keeps the
 * drawing code free of error paths.
 */

#include <echos/gfx.h>
#include <echos/font8x8_basic.h>

void gfx_wrap(struct gfx_surface *surface, void *pixels, int32_t width,
              int32_t height, int32_t stride) {
    surface->pixels = pixels;
    surface->width = width;
    surface->height = height;
    surface->stride = stride;
    surface->clipped = false;
    surface->clip = (struct gfx_rect){0, 0, width, height};
}

void gfx_fill(struct gfx_surface *surface, uint32_t rgb) {
    gfx_fill_rect(surface, (struct gfx_rect){0, 0, surface->width,
                                            surface->height}, rgb);
}

void gfx_set_clip(struct gfx_surface *surface, struct gfx_rect clip) {
    surface->clip = clip;
    surface->clipped = true;
}

void gfx_clear_clip(struct gfx_surface *surface) {
    surface->clipped = false;
    surface->clip = (struct gfx_rect){0, 0, surface->width, surface->height};
}

struct gfx_rect gfx_intersect(struct gfx_rect a, struct gfx_rect b) {
    int32_t x0 = a.x > b.x ? a.x : b.x;
    int32_t y0 = a.y > b.y ? a.y : b.y;
    int32_t x1 = (a.x + a.w) < (b.x + b.w) ? (a.x + a.w) : (b.x + b.w);
    int32_t y1 = (a.y + a.h) < (b.y + b.h) ? (a.y + a.h) : (b.y + b.h);
    if (x1 <= x0 || y1 <= y0) {
        return (struct gfx_rect){0, 0, 0, 0};
    }
    return (struct gfx_rect){x0, y0, x1 - x0, y1 - y0};
}

bool gfx_rect_empty(struct gfx_rect r) {
    return r.w <= 0 || r.h <= 0;
}

bool gfx_rect_contains(struct gfx_rect r, int32_t x, int32_t y) {
    return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}

bool gfx_rect_overlap(struct gfx_rect a, struct gfx_rect b) {
    return !gfx_rect_empty(gfx_intersect(a, b));
}

void gfx_fill_rect(struct gfx_surface *surface, struct gfx_rect r,
                   uint32_t rgb) {
    if (surface == NULL || surface->pixels == NULL) {
        return;
    }
    struct gfx_rect bounds = {0, 0, surface->width, surface->height};
    r = gfx_intersect(r, bounds);
    if (surface->clipped) {
        r = gfx_intersect(r, surface->clip);
    }
    if (gfx_rect_empty(r)) {
        return;
    }
    for (int32_t y = r.y; y < r.y + r.h; y++) {
        uint32_t *row = surface->pixels +
                        (uint64_t)y * (uint64_t)surface->stride + (uint64_t)r.x;
        for (int32_t x = 0; x < r.w; x++) {
            row[x] = rgb;
        }
    }
}

uint32_t gfx_blend(uint32_t dst, uint32_t src, uint32_t alpha) {
    if (alpha == 0) {
        return dst;
    }
    if (alpha >= 255) {
        return src & 0xFFFFFFu;
    }
    uint32_t out = 0;
    for (int shift = 16; shift >= 0; shift -= 8) {
        uint32_t s = (src >> shift) & 0xFFu;
        uint32_t d = (dst >> shift) & 0xFFu;
        uint32_t v = (s * alpha + d * (255u - alpha) + 127u) / 255u;
        out |= v << shift;
    }
    return out & 0xFFFFFFu;
}

void gfx_fill_rect_alpha(struct gfx_surface *surface, struct gfx_rect r,
                         uint32_t rgb, uint8_t alpha) {
    if (surface == NULL || surface->pixels == NULL || alpha == 0) {
        return;
    }
    struct gfx_rect bounds = {0, 0, surface->width, surface->height};
    r = gfx_intersect(r, bounds);
    if (surface->clipped) {
        r = gfx_intersect(r, surface->clip);
    }
    if (gfx_rect_empty(r)) {
        return;
    }
    for (int32_t y = r.y; y < r.y + r.h; y++) {
        uint32_t *row = surface->pixels +
                        (uint64_t)y * (uint64_t)surface->stride + (uint64_t)r.x;
        for (int32_t x = 0; x < r.w; x++) {
            row[x] = gfx_blend(row[x], rgb, alpha);
        }
    }
}

void gfx_gradient_vertical(struct gfx_surface *surface, struct gfx_rect r,
                           uint32_t top, uint32_t bottom) {
    if (surface == NULL || surface->pixels == NULL || r.h <= 0) {
        return;
    }
    for (int32_t offset = 0; offset < r.h; offset++) {
        uint32_t alpha = (uint32_t)((int64_t)offset * 255 /
                                    (r.h > 1 ? r.h - 1 : 1));
        gfx_fill_rect(surface,
                       (struct gfx_rect){r.x, r.y + offset, r.w, 1},
                       gfx_blend(top, bottom, alpha));
    }
}

void gfx_gradient_horizontal(struct gfx_surface *surface, struct gfx_rect r,
                             uint32_t left, uint32_t right) {
    if (surface == NULL || surface->pixels == NULL || r.w <= 0) {
        return;
    }
    for (int32_t offset = 0; offset < r.w; offset++) {
        uint32_t alpha = (uint32_t)((int64_t)offset * 255 /
                                    (r.w > 1 ? r.w - 1 : 1));
        gfx_fill_rect(surface,
                       (struct gfx_rect){r.x + offset, r.y, 1, r.h},
                       gfx_blend(left, right, alpha));
    }
}

void gfx_outline(struct gfx_surface *surface, struct gfx_rect r,
                 int32_t thickness, uint32_t rgb) {
    if (thickness <= 0) {
        return;
    }
    gfx_fill_rect(surface, (struct gfx_rect){r.x, r.y, r.w, thickness}, rgb);
    gfx_fill_rect(surface,
                   (struct gfx_rect){r.x, r.y + r.h - thickness, r.w,
                                     thickness},
                   rgb);
    gfx_fill_rect(surface, (struct gfx_rect){r.x, r.y, thickness, r.h}, rgb);
    gfx_fill_rect(surface,
                   (struct gfx_rect){r.x + r.w - thickness, r.y, thickness,
                                     r.h},
                   rgb);
}

int32_t gfx_isqrt(uint64_t value) {
    uint64_t result = 0;
    uint64_t bit = 1ULL << 62;
    while (bit > value) {
        bit >>= 2;
    }
    while (bit != 0) {
        if (value >= result + bit) {
            value -= result + bit;
            result = (result >> 1) + bit;
        } else {
            result >>= 1;
        }
        bit >>= 2;
    }
    return (int32_t)result;
}

void gfx_round_rect(struct gfx_surface *surface, struct gfx_rect r,
                    int32_t radius, uint32_t rgb) {
    if (radius <= 0 || r.w < 2 * radius || r.h < 2 * radius) {
        gfx_fill_rect(surface, r, rgb);
        return;
    }
    gfx_fill_rect(surface,
                   (struct gfx_rect){r.x, r.y + radius, r.w,
                                     r.h - 2 * radius},
                   rgb);
    gfx_fill_rect(surface,
                   (struct gfx_rect){r.x + radius, r.y, r.w - 2 * radius,
                                     radius},
                   rgb);
    gfx_fill_rect(surface,
                   (struct gfx_rect){r.x + radius, r.y + r.h - radius,
                                     r.w - 2 * radius, radius},
                   rgb);
    for (int32_t dy = -radius + 1; dy <= radius - 1; dy++) {
        int64_t d2 = (int64_t)radius * radius - (int64_t)dy * dy;
        if (d2 < 0) {
            continue;
        }
        int32_t inset = radius - gfx_isqrt((uint64_t)d2);
        gfx_fill_rect(surface,
                       (struct gfx_rect){r.x + inset, r.y + radius + dy,
                                         r.w - 2 * inset, 1},
                       rgb);
    }
}

void gfx_round_rect_alpha(struct gfx_surface *surface, struct gfx_rect r,
                          int32_t radius, uint32_t rgb, uint8_t alpha) {
    if (radius <= 0 || r.w < 2 * radius || r.h < 2 * radius) {
        gfx_fill_rect_alpha(surface, r, rgb, alpha);
        return;
    }
    gfx_fill_rect_alpha(surface,
                        (struct gfx_rect){r.x, r.y + radius, r.w,
                                          r.h - 2 * radius},
                        rgb, alpha);
    gfx_fill_rect_alpha(surface,
                        (struct gfx_rect){r.x + radius, r.y,
                                          r.w - 2 * radius, radius},
                        rgb, alpha);
    gfx_fill_rect_alpha(surface,
                        (struct gfx_rect){r.x + radius, r.y + r.h - radius,
                                          r.w - 2 * radius, radius},
                        rgb, alpha);
    for (int32_t dy = -radius + 1; dy <= radius - 1; dy++) {
        int64_t d2 = (int64_t)radius * radius - (int64_t)dy * dy;
        if (d2 < 0) {
            continue;
        }
        int32_t inset = radius - gfx_isqrt((uint64_t)d2);
        gfx_fill_rect_alpha(surface,
                            (struct gfx_rect){r.x + inset,
                                              r.y + radius + dy,
                                              r.w - 2 * inset, 1},
                            rgb, alpha);
    }
}

void gfx_ring(struct gfx_surface *surface, int32_t cx, int32_t cy,
              int32_t radius, int32_t thickness, uint32_t rgb,
              uint32_t exclude) {
    if (radius <= 0 || thickness <= 0) {
        return;
    }
    int32_t inner = radius - thickness;
    if (inner < 0) {
        inner = 0;
    }
    for (int32_t dy = -radius; dy <= radius; dy++) {
        for (int32_t dx = -radius; dx <= radius; dx++) {
            if ((exclude & 1u) != 0 && dy < 0) {
                continue;
            }
            if ((exclude & 4u) != 0 && dy > 0) {
                continue;
            }
            if ((exclude & 2u) != 0 && dx > 0) {
                continue;
            }
            if ((exclude & 8u) != 0 && dx < 0) {
                continue;
            }
            int32_t d2 = dx * dx + dy * dy;
            if (d2 > radius * radius || d2 < inner * inner) {
                continue;
            }
            gfx_fill_rect(surface, (struct gfx_rect){cx + dx, cy + dy, 1, 1},
                          rgb);
        }
    }
}

void gfx_line(struct gfx_surface *surface, int32_t x0, int32_t y0, int32_t x1,
              int32_t y1, int32_t thickness, uint32_t rgb) {
    int32_t dx = x1 > x0 ? x1 - x0 : x0 - x1;
    int32_t dy = y1 > y0 ? y1 - y0 : y0 - y1;
    int32_t sx = x0 < x1 ? 1 : -1;
    int32_t sy = y0 < y1 ? 1 : -1;
    int32_t error = dx - dy;
    int32_t half = thickness / 2;

    for (;;) {
        gfx_fill_rect(surface,
                       (struct gfx_rect){x0 - half, y0 - half,
                                         thickness > 0 ? thickness : 1,
                                         thickness > 0 ? thickness : 1},
                       rgb);
        if (x0 == x1 && y0 == y1) {
            break;
        }
        int32_t twice = 2 * error;
        if (twice > -dy) {
            error -= dy;
            x0 += sx;
        }
        if (twice < dx) {
            error += dx;
            y0 += sy;
        }
    }
}

void gfx_disc(struct gfx_surface *surface, int32_t cx, int32_t cy,
              int32_t radius, uint32_t rgb) {
    if (radius <= 0) {
        return;
    }
    for (int32_t dy = -radius; dy <= radius; dy++) {
        int64_t d2 = (int64_t)radius * radius - (int64_t)dy * dy;
        if (d2 < 0) {
            continue;
        }
        int32_t half = gfx_isqrt((uint64_t)d2);
        gfx_fill_rect(surface,
                       (struct gfx_rect){cx - half, cy + dy, half * 2 + 1, 1},
                       rgb);
    }
}

void gfx_blit_region(struct gfx_surface *dst, int32_t dx, int32_t dy,
                     const struct gfx_surface *src, int32_t sx, int32_t sy,
                     int32_t w, int32_t h) {
    if (dst == NULL || src == NULL || dst->pixels == NULL ||
        src->pixels == NULL || w <= 0 || h <= 0) {
        return;
    }
    int32_t dst_x0 = 0, dst_y0 = 0;
    int32_t dst_x1 = dst->width, dst_y1 = dst->height;
    if (dst->clipped) {
        dst_x0 = dst->clip.x;
        dst_y0 = dst->clip.y;
        dst_x1 = dst->clip.x + dst->clip.w;
        dst_y1 = dst->clip.y + dst->clip.h;
        if (dst_x0 < 0) dst_x0 = 0;
        if (dst_y0 < 0) dst_y0 = 0;
        if (dst_x1 > dst->width) dst_x1 = dst->width;
        if (dst_y1 > dst->height) dst_y1 = dst->height;
    }
    for (int32_t y = 0; y < h; y++) {
        int32_t source_y = sy + y;
        int32_t dest_y = dy + y;
        if (source_y < 0 || source_y >= src->height) {
            continue;
        }
        if (dest_y < dst_y0 || dest_y >= dst_y1) {
            continue;
        }
        int32_t x_start = 0;
        if (sx + x_start < 0) {
            x_start = -sx;
        }
        if (dx + x_start < dst_x0) {
            x_start = dst_x0 - dx;
        }
        int32_t x_end = w;
        if (sx + x_end > src->width) {
            x_end = src->width - sx;
        }
        if (dx + x_end > dst_x1) {
            x_end = dst_x1 - dx;
        }
        if (x_end <= x_start) {
            continue;
        }
        const uint32_t *src_row = src->pixels +
                                  (uint64_t)source_y * (uint64_t)src->stride +
                                  (uint64_t)(sx + x_start);
        uint32_t *dst_row = dst->pixels +
                            (uint64_t)dest_y * (uint64_t)dst->stride +
                            (uint64_t)(dx + x_start);
        for (int32_t i = 0; i < x_end - x_start; i++) {
            dst_row[i] = src_row[i] & 0xFFFFFFu;
        }
    }
}

void gfx_blit(struct gfx_surface *dst, int32_t x, int32_t y,
              const struct gfx_surface *src) {
    if (src == NULL) {
        return;
    }
    gfx_blit_region(dst, x, y, src, 0, 0, src->width, src->height);
}

void gfx_blit_alpha(struct gfx_surface *dst, int32_t x, int32_t y,
                    const struct gfx_surface *src, uint8_t alpha) {
    if (dst == NULL || src == NULL || dst->pixels == NULL ||
        src->pixels == NULL || alpha == 0 || src->width <= 0 ||
        src->height <= 0) {
        return;
    }
    int32_t dst_x0 = 0, dst_y0 = 0;
    int32_t dst_x1 = dst->width, dst_y1 = dst->height;
    if (dst->clipped) {
        dst_x0 = dst->clip.x;
        dst_y0 = dst->clip.y;
        dst_x1 = dst->clip.x + dst->clip.w;
        dst_y1 = dst->clip.y + dst->clip.h;
        if (dst_x0 < 0) dst_x0 = 0;
        if (dst_y0 < 0) dst_y0 = 0;
        if (dst_x1 > dst->width) dst_x1 = dst->width;
        if (dst_y1 > dst->height) dst_y1 = dst->height;
    }
    uint8_t a = alpha;
    for (int32_t sy = 0; sy < src->height; sy++) {
        int32_t py = y + sy;
        if (py < dst_y0 || py >= dst_y1) {
            continue;
        }
        int32_t x_start = 0;
        if (x + x_start < dst_x0) {
            x_start = dst_x0 - x;
        }
        int32_t x_end = src->width;
        if (x + x_end > dst_x1) {
            x_end = dst_x1 - x;
        }
        if (x_end <= x_start) {
            continue;
        }
        const uint32_t *src_row = src->pixels +
                                  (uint64_t)sy * (uint64_t)src->stride;
        uint32_t *dst_row = dst->pixels +
                            (uint64_t)py * (uint64_t)dst->stride;
        for (int32_t i = x_start; i < x_end; i++) {
            int32_t px = x + i;
            uint32_t source = src_row[i] & 0xFFFFFFu;
            uint32_t dstpix = dst_row[px];
            /* inline blend */
            if (a == 0) {
                /* nothing */
            } else if (a >= 255) {
                dst_row[px] = source;
            } else {
                uint32_t out = 0;
                for (int shift = 16; shift >= 0; shift -= 8) {
                    uint32_t s = (source >> shift) & 0xFFu;
                    uint32_t d = (dstpix >> shift) & 0xFFu;
                    uint32_t v = (s * a + d * (255u - a) + 127u) / 255u;
                    out |= v << shift;
                }
                dst_row[px] = out & 0xFFFFFFu;
            }
        }
    }
}

void gfx_text_bg(struct gfx_surface *surface, int32_t x, int32_t y,
                 const char *text, uint8_t scale, uint32_t fg, uint32_t bg) {
    if (text == NULL || scale == 0 || surface == NULL ||
        surface->pixels == NULL) {
        return;
    }
    int32_t cx = x;
    int32_t bounds_x0 = 0, bounds_y0 = 0;
    int32_t bounds_x1 = surface->width, bounds_y1 = surface->height;
    if (surface->clipped) {
        bounds_x0 = surface->clip.x;
        bounds_y0 = surface->clip.y;
        bounds_x1 = surface->clip.x + surface->clip.w;
        bounds_y1 = surface->clip.y + surface->clip.h;
        if (bounds_x0 < 0) bounds_x0 = 0;
        if (bounds_y0 < 0) bounds_y0 = 0;
        if (bounds_x1 > surface->width) bounds_x1 = surface->width;
        if (bounds_y1 > surface->height) bounds_y1 = surface->height;
    }
    for (const char *ch = text; *ch != '\0'; ch++) {
        const unsigned char *glyph = font8x8_basic[(unsigned char)*ch & 0x7F];
        int32_t gx0 = cx;
        int32_t gy0 = y;
        int32_t gx1 = cx + 8 * scale;
        int32_t gy1 = y + 8 * scale;
        int32_t ix0 = gx0 > bounds_x0 ? gx0 : bounds_x0;
        int32_t iy0 = gy0 > bounds_y0 ? gy0 : bounds_y0;
        int32_t ix1 = gx1 < bounds_x1 ? gx1 : bounds_x1;
        int32_t iy1 = gy1 < bounds_y1 ? gy1 : bounds_y1;
        if (ix1 > ix0 && iy1 > iy0) {
            for (int32_t py = iy0; py < iy1; py++) {
                int32_t grow = (py - y) / scale;
                if (grow < 0 || grow > 7) {
                    continue;
                }
                uint8_t rowbits = glyph[grow];
                uint32_t *row = surface->pixels +
                                (uint64_t)py * (uint64_t)surface->stride;
                for (int32_t px = ix0; px < ix1; px++) {
                    int32_t gcol = (px - cx) / scale;
                    if (gcol < 0 || gcol > 7) {
                        continue;
                    }
                    row[px] = (rowbits >> gcol) & 1 ? fg : bg;
                }
            }
        }
        cx += 8 * scale;
    }
}

void gfx_text(struct gfx_surface *surface, int32_t x, int32_t y,
              const char *text, uint8_t scale, uint32_t fg) {
    if (text == NULL || scale == 0 || surface == NULL ||
        surface->pixels == NULL) {
        return;
    }
    int32_t cx = x;
    int32_t bounds_x0 = 0, bounds_y0 = 0;
    int32_t bounds_x1 = surface->width, bounds_y1 = surface->height;
    if (surface->clipped) {
        bounds_x0 = surface->clip.x;
        bounds_y0 = surface->clip.y;
        bounds_x1 = surface->clip.x + surface->clip.w;
        bounds_y1 = surface->clip.y + surface->clip.h;
        if (bounds_x0 < 0) bounds_x0 = 0;
        if (bounds_y0 < 0) bounds_y0 = 0;
        if (bounds_x1 > surface->width) bounds_x1 = surface->width;
        if (bounds_y1 > surface->height) bounds_y1 = surface->height;
    }
    for (const char *ch = text; *ch != '\0'; ch++) {
        const unsigned char *glyph = font8x8_basic[(unsigned char)*ch & 0x7F];
        int32_t gx0 = cx;
        int32_t gy0 = y;
        int32_t gx1 = cx + 8 * scale;
        int32_t gy1 = y + 8 * scale;
        int32_t ix0 = gx0 > bounds_x0 ? gx0 : bounds_x0;
        int32_t iy0 = gy0 > bounds_y0 ? gy0 : bounds_y0;
        int32_t ix1 = gx1 < bounds_x1 ? gx1 : bounds_x1;
        int32_t iy1 = gy1 < bounds_y1 ? gy1 : bounds_y1;
        if (ix1 > ix0 && iy1 > iy0) {
            for (int32_t py = iy0; py < iy1; py++) {
                int32_t grow = (py - y) / scale;
                if (grow < 0 || grow > 7) {
                    continue;
                }
                uint8_t rowbits = glyph[grow];
                uint32_t *row = surface->pixels +
                                (uint64_t)py * (uint64_t)surface->stride;
                for (int32_t px = ix0; px < ix1; px++) {
                    int32_t gcol = (px - cx) / scale;
                    if (gcol < 0 || gcol > 7) {
                        continue;
                    }
                    if ((rowbits >> gcol) & 1) {
                        row[px] = fg;
                    }
                }
            }
        }
        cx += 8 * scale;
    }
}

int32_t gfx_text_width(const char *text, uint8_t scale) {
    int32_t length = 0;
    if (text != NULL) {
        while (text[length] != '\0') {
            length++;
        }
    }
    return length * 8 * scale;
}

void gfx_text_tracked(struct gfx_surface *surface, int32_t x, int32_t y,
                      const char *text, uint8_t scale, int32_t tracking,
                      uint32_t fg) {
    if (text == NULL || scale == 0 || surface == NULL ||
        surface->pixels == NULL) {
        return;
    }
    int32_t cx = x;
    int32_t bounds_x0 = 0, bounds_y0 = 0;
    int32_t bounds_x1 = surface->width, bounds_y1 = surface->height;
    if (surface->clipped) {
        bounds_x0 = surface->clip.x;
        bounds_y0 = surface->clip.y;
        bounds_x1 = surface->clip.x + surface->clip.w;
        bounds_y1 = surface->clip.y + surface->clip.h;
        if (bounds_x0 < 0) bounds_x0 = 0;
        if (bounds_y0 < 0) bounds_y0 = 0;
        if (bounds_x1 > surface->width) bounds_x1 = surface->width;
        if (bounds_y1 > surface->height) bounds_y1 = surface->height;
    }
    for (const char *ch = text; *ch != '\0'; ch++) {
        const unsigned char *glyph = font8x8_basic[(unsigned char)*ch & 0x7F];
        int32_t gx0 = cx;
        int32_t gy0 = y;
        int32_t gx1 = cx + 8 * scale;
        int32_t gy1 = y + 8 * scale;
        int32_t ix0 = gx0 > bounds_x0 ? gx0 : bounds_x0;
        int32_t iy0 = gy0 > bounds_y0 ? gy0 : bounds_y0;
        int32_t ix1 = gx1 < bounds_x1 ? gx1 : bounds_x1;
        int32_t iy1 = gy1 < bounds_y1 ? gy1 : bounds_y1;
        if (ix1 > ix0 && iy1 > iy0) {
            for (int32_t py = iy0; py < iy1; py++) {
                int32_t grow = (py - y) / scale;
                if (grow < 0 || grow > 7) {
                    continue;
                }
                uint8_t rowbits = glyph[grow];
                uint32_t *row = surface->pixels +
                                (uint64_t)py * (uint64_t)surface->stride;
                for (int32_t px = ix0; px < ix1; px++) {
                    int32_t gcol = (px - cx) / scale;
                    if (gcol < 0 || gcol > 7) {
                        continue;
                    }
                    if ((rowbits >> gcol) & 1) {
                        row[px] = fg;
                    }
                }
            }
        }
        cx += 8 * scale + tracking;
    }
}

int32_t gfx_text_width_tracked(const char *text, uint8_t scale,
                               int32_t tracking) {
    int32_t length = 0;
    if (text != NULL) {
        while (text[length] != '\0') {
            length++;
        }
    }
    if (length == 0) {
        return 0;
    }
    return length * 8 * scale + (length - 1) * tracking;
}
