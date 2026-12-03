/* EchOS — rendering surfaces and drawing primitives (Milestone 19) */
#ifndef ECHOS_GFX_H
#define ECHOS_GFX_H

#include <echos/types.h>

/*
 * A surface is a rectangle of 32-bit pixels in 0x00RRGGBB order. The row
 * stride is measured in pixels and may be larger than the width, because the
 * framebuffer Limine reports usually has padding at the end of each row.
 *
 * A surface either owns its pixels (`gfx_surface_create` allocates them from
 * the kernel heap) or wraps a buffer it does not own (the framebuffer, or a
 * window's client area). `gfx_surface_destroy` frees only owned pixels.
 *
 * Clipping applies per surface and to every primitive: `store()` is the one
 * place where a pixel is written, so no drawing operation can escape the
 * clip rectangle or the surface bounds, even with a negative origin.
 */
struct gfx_rect {
    int32_t x, y, w, h;
};

struct gfx_surface {
    uint32_t *pixels;
    int32_t   width;
    int32_t   height;
    int32_t   stride; /* pixels per row, >= width when wrapped */
    bool      owned;
    bool      clipped;
    struct gfx_rect clip;
};

/* Allocate a zeroed surface from the kernel heap. False when out of memory. */
bool gfx_surface_create(struct gfx_surface *surface, int32_t width, int32_t height);
void gfx_surface_destroy(struct gfx_surface *surface);

/* Wrap memory that stays owned by the caller (the framebuffer, a window). */
void gfx_surface_wrap(struct gfx_surface *surface, void *pixels, int32_t width,
                      int32_t height, int32_t stride);

/* Paint every pixel (clipped). `gfx_surface_clear` writes black 0x000000. */
void gfx_surface_fill(struct gfx_surface *surface, uint32_t rgb);
void gfx_surface_clear(struct gfx_surface *surface);

void gfx_set_clip(struct gfx_surface *surface, struct gfx_rect clip);
void gfx_clear_clip(struct gfx_surface *surface);

struct gfx_rect gfx_intersect(struct gfx_rect a, struct gfx_rect b);
bool gfx_rect_empty(struct gfx_rect r);
bool gfx_rect_contains(struct gfx_rect r, int32_t x, int32_t y);
bool gfx_rect_overlap(struct gfx_rect a, struct gfx_rect b);

/* Rectangles, gradients, outlines, rounded corners, lines and discs. */
void gfx_fill_rect(struct gfx_surface *surface, struct gfx_rect r, uint32_t rgb);
void gfx_fill_rect_alpha(struct gfx_surface *surface, struct gfx_rect r,
                         uint32_t rgb, uint8_t alpha);
void gfx_gradient_vertical(struct gfx_surface *surface, struct gfx_rect r,
                           uint32_t top, uint32_t bottom);
void gfx_gradient_horizontal(struct gfx_surface *surface, struct gfx_rect r,
                             uint32_t left, uint32_t right);
void gfx_outline(struct gfx_surface *surface, struct gfx_rect r,
                 int32_t thickness, uint32_t rgb);
void gfx_round_rect(struct gfx_surface *surface, struct gfx_rect r,
                    int32_t radius, uint32_t rgb);
void gfx_line(struct gfx_surface *surface, int32_t x0, int32_t y0, int32_t x1,
              int32_t y1, int32_t thickness, uint32_t rgb);
void gfx_disc(struct gfx_surface *surface, int32_t cx, int32_t cy, int32_t radius,
              uint32_t rgb);

/* Copy a whole surface, or one region of it, with optional constant alpha. */
void gfx_blit(struct gfx_surface *dst, int32_t x, int32_t y,
              const struct gfx_surface *src);
void gfx_blit_alpha(struct gfx_surface *dst, int32_t x, int32_t y,
                    const struct gfx_surface *src, uint8_t alpha);
void gfx_blit_region(struct gfx_surface *dst, int32_t dx, int32_t dy,
                     const struct gfx_surface *src, int32_t sx, int32_t sy,
                     int32_t w, int32_t h);

/* 8x8 bitmap text at an integer scale, with a transparent or solid background. */
void gfx_text(struct gfx_surface *surface, int32_t x, int32_t y,
              const char *text, uint8_t scale, uint32_t fg);
void gfx_text_bg(struct gfx_surface *surface, int32_t x, int32_t y,
                 const char *text, uint8_t scale, uint32_t fg, uint32_t bg);
int32_t gfx_text_width(const char *text, uint8_t scale);

/* Source-over blend with a constant alpha in 0..255, rounded to nearest. */
uint32_t gfx_blend(uint32_t dst, uint32_t src, uint32_t alpha);

/* Integer square root (floor), used by the rounded-corner and disc rasterisers. */
int32_t gfx_isqrt(uint64_t value);

#endif /* ECHOS_GFX_H */
