/*
 * EchOS — user-space rendering surfaces (Milestone 20).
 *
 * Applications draw into their own surface, which wraps a shared memory
 * buffer the graphics server can read. Nothing here calls into the kernel:
 * every pixel write is a store to memory this process owns, which is why an
 * application cannot touch another application's window through it.
 *
 * The clipping rule is the same as the kernel compositor's: store() checks
 * the clip rectangle and the surface bounds, and it is the only place a
 * pixel is written, so a primitive with a negative origin or an oversized
 * rectangle cannot escape its surface.
 */
#ifndef ECHOS_USER_GFX_H
#define ECHOS_USER_GFX_H

#include <echos/types.h>

struct gfx_rect {
    int32_t x, y, w, h;
};

struct gfx_surface {
    uint32_t *pixels; /* 0x00RRGGBB, row-major */
    int32_t width;
    int32_t height;
    int32_t stride; /* pixels per row, >= width */
    bool clipped;
    struct gfx_rect clip;
};

/* Wrap caller-owned pixels (the window's shared buffer). */
void gfx_wrap(struct gfx_surface *surface, void *pixels, int32_t width,
              int32_t height, int32_t stride);

void gfx_fill(struct gfx_surface *surface, uint32_t rgb);
void gfx_set_clip(struct gfx_surface *surface, struct gfx_rect clip);
void gfx_clear_clip(struct gfx_surface *surface);

struct gfx_rect gfx_intersect(struct gfx_rect a, struct gfx_rect b);
bool gfx_rect_empty(struct gfx_rect r);
bool gfx_rect_contains(struct gfx_rect r, int32_t x, int32_t y);
bool gfx_rect_overlap(struct gfx_rect a, struct gfx_rect b);

void gfx_fill_rect(struct gfx_surface *surface, struct gfx_rect r, uint32_t rgb);
void gfx_fill_rect_alpha(struct gfx_surface *surface, struct gfx_rect r,
                         uint32_t rgb, uint8_t alpha);
void gfx_gradient_vertical(struct gfx_surface *surface, struct gfx_rect r,
                           uint32_t top, uint32_t bottom);
void gfx_gradient_horizontal(struct gfx_surface *surface, struct gfx_rect r,
                             uint32_t left, uint32_t right);
void gfx_outline(struct gfx_surface *surface, struct gfx_rect r,
                 int32_t thickness, uint32_t rgb);
int32_t gfx_corner_inset(int32_t radius, int32_t row);
void gfx_round_rect(struct gfx_surface *surface, struct gfx_rect r,
                    int32_t radius, uint32_t rgb);

/* A rounded rectangle blended into what is already there: this is how a
 * floating panel over a gradient keeps its soft edge. */
void gfx_round_rect_alpha(struct gfx_surface *surface, struct gfx_rect r,
                          int32_t radius, uint32_t rgb, uint8_t alpha);

/* A ring (an annulus) of `thickness` pixels; `exclude` drops whole
 * quadrants (1 top, 2 right, 4 bottom, 8 left) so the power glyph can be
 * an open arc instead of a closed circle. */
void gfx_ring(struct gfx_surface *surface, int32_t cx, int32_t cy,
              int32_t radius, int32_t thickness, uint32_t rgb,
              uint32_t exclude);
void gfx_line(struct gfx_surface *surface, int32_t x0, int32_t y0, int32_t x1,
              int32_t y1, int32_t thickness, uint32_t rgb);
void gfx_disc(struct gfx_surface *surface, int32_t cx, int32_t cy,
              int32_t radius, uint32_t rgb);

void gfx_blit(struct gfx_surface *dst, int32_t x, int32_t y,
              const struct gfx_surface *src);
void gfx_blit_alpha(struct gfx_surface *dst, int32_t x, int32_t y,
                    const struct gfx_surface *src, uint8_t alpha);
void gfx_blit_region(struct gfx_surface *dst, int32_t dx, int32_t dy,
                     const struct gfx_surface *src, int32_t sx, int32_t sy,
                     int32_t w, int32_t h);

void gfx_text(struct gfx_surface *surface, int32_t x, int32_t y,
              const char *text, uint8_t scale, uint32_t fg);
void gfx_text_bg(struct gfx_surface *surface, int32_t x, int32_t y,
                 const char *text, uint8_t scale, uint32_t fg, uint32_t bg);
int32_t gfx_text_width(const char *text, uint8_t scale);

/* Text with `tracking` extra pixels between the glyphs: the small caps
 * labels of the design system use it, without a second font. */
void gfx_text_tracked(struct gfx_surface *surface, int32_t x, int32_t y,
                      const char *text, uint8_t scale, int32_t tracking,
                      uint32_t fg);
int32_t gfx_text_width_tracked(const char *text, uint8_t scale,
                               int32_t tracking);

uint32_t gfx_blend(uint32_t dst, uint32_t src, uint32_t alpha);
int32_t gfx_isqrt(uint64_t value);

#endif /* ECHOS_USER_GFX_H */
