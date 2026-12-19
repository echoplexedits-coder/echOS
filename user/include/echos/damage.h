/*
 * EchOS — damage rectangles (Project AURORA).
 *
 * The compositor does not repaint the screen: it collects the rectangles that
 * changed and paints only those. This module owns that collection so the
 * policy — how a rectangle is grown for the shadow, clipped to the screen,
 * merged with its neighbours and collapsed when it becomes pathological — is
 * one piece of code that can be tested on the host, not a copy of it.
 *
 * The functions are pure: they never touch the framebuffer, the window list
 * or the clock, so a test can exercise every branch with plain rectangles.
 */
#ifndef ECHOS_USER_DAMAGE_H
#define ECHOS_USER_DAMAGE_H

#include <echos/gfx.h>

/* More than this many pending rectangles cannot be tracked: a rectangle that
 * would overflow the list is replaced by the whole screen, which is always
 * correct even though it is expensive. */
#define DAMAGE_MAX 64

struct damage_list {
    struct gfx_rect rects[DAMAGE_MAX];
    uint32_t count;
};

/* Forget every pending rectangle (after a frame has been painted). */
void damage_reset(struct damage_list *list);

/*
 * Add one changed rectangle.
 *
 * `grow` is the margin the compositor needs around the rectangle for the
 * window shadow and frame; it is applied on every side before clipping to
 * `bounds`. An empty or fully clipped rectangle contributes nothing.
 *
 * Returns true when a rectangle was recorded. When the list is full the whole
 * of `bounds` is recorded instead of dropping the update, and true is still
 * returned: the caller must repaint.
 */
bool damage_add(struct damage_list *list, struct gfx_rect rect,
                struct gfx_rect bounds, int32_t grow);

/*
 * Merge overlapping rectangles in place-free fashion into `out`, returning the
 * number of disjoint regions written there (0..DAMAGE_MAX). Touching edges are
 * not overlap: two rectangles that only share a border stay separate, because
 * painting either one repaints the border already.
 *
 * When the merge produces more than DAMAGE_MAX/2 regions the result is
 * collapsed to their bounding box: at that point disjoint regions cost more
 * window paints than one larger region, and the bounding box is still correct.
 *
 * `out` must have room for DAMAGE_MAX rectangles.
 */
uint32_t damage_merge(const struct damage_list *list, struct gfx_rect *out);

/* Map surface coordinates to the window's on-screen rectangle. */
struct gfx_rect damage_scale_client(struct gfx_rect area, int32_t source_width,
                                    int32_t source_height, struct gfx_rect target);

#endif
