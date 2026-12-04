/*
 * EchOS — the wallpaper, rendered once by the graphics server and sampled
 * by the desktop shell.
 *
 * The wallpaper is a pure function of the screen position and the screen
 * size, so the shell can paint the inside of a rounded floating panel's
 * corners with exactly the pixels the server put behind it. Nothing here
 * allocates, and nothing depends on the order the rectangles are painted
 * in, which is what makes a partial repaint after a window moves correct.
 *
 * Design: a deep midnight gradient, one soft cyan aura in the upper right,
 * a weaker violet aura in the lower left, a thin ring emblem in the lower
 * right and the EchOS wordmark in the lower left.
 */
#ifndef ECHOS_USER_WALLPAPER_H
#define ECHOS_USER_WALLPAPER_H

#include <echos/gfx.h>

/* Colour of one screen pixel (0x00RRGGBB). */
uint32_t wallpaper_pixel(int32_t x, int32_t y, int32_t width, int32_t height);

/* Paint one screen rectangle; `r` is in screen coordinates. The wordmark
 * is part of the paint, so a rectangle that overlaps it redraws it. */
void wallpaper_fill(struct gfx_surface *surface, struct gfx_rect r,
                    int32_t width, int32_t height);

/* Fill a whole surface that sits at screen position (origin_x, origin_y)
 * with the wallpaper, without the wordmark: a floating panel's corners
 * then show the pixels the server painted behind it. */
void wallpaper_sample(struct gfx_surface *surface, int32_t origin_x,
                      int32_t origin_y, int32_t width, int32_t height);

#endif /* ECHOS_USER_WALLPAPER_H */
