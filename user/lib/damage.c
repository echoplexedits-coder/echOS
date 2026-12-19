/*
 * EchOS — damage rectangles (Project AURORA).
 *
 * See <echos/damage.h>. This is the compositor's original policy moved out of
 * gfxserver.c unchanged, so the host test exercises the code that actually
 * runs in the graphics session.
 */

#include <echos/damage.h>

struct gfx_rect damage_scale_client(struct gfx_rect area, int32_t source_width,
                                    int32_t source_height, struct gfx_rect target) {
    if (source_width <= 0 || source_height <= 0 || target.w <= 0 || target.h <= 0 ||
        area.x < 0 || area.y < 0 || area.w <= 0 || area.h <= 0 ||
        area.x > source_width - area.w || area.y > source_height - area.h)
        return target;
    int64_t x0 = (int64_t)area.x * target.w / source_width;
    int64_t y0 = (int64_t)area.y * target.h / source_height;
    int64_t x1 = ((int64_t)(area.x + area.w) * target.w + source_width - 1) / source_width;
    int64_t y1 = ((int64_t)(area.y + area.h) * target.h + source_height - 1) / source_height;
    return (struct gfx_rect){target.x + (int32_t)x0, target.y + (int32_t)y0,
                             (int32_t)(x1 - x0), (int32_t)(y1 - y0)};
}

void damage_reset(struct damage_list *list) {
    if (list == NULL) {
        return;
    }
    list->count = 0;
}

bool damage_add(struct damage_list *list, struct gfx_rect rect,
                struct gfx_rect bounds, int32_t grow) {
    if (list == NULL || gfx_rect_empty(rect)) {
        return false;
    }
    if (grow > 0) {
        rect.x -= grow;
        rect.y -= grow;
        rect.w += 2 * grow;
        rect.h += 2 * grow;
    }
    rect = gfx_intersect(rect, bounds);
    if (gfx_rect_empty(rect)) {
        return false;
    }
    if (list->count >= DAMAGE_MAX) {
        /* Too many rectangles: repaint everything rather than lose one. */
        list->rects[0] = bounds;
        list->count = 1;
        return true;
    }
    list->rects[list->count++] = rect;
    return true;
}

uint32_t damage_merge(const struct damage_list *list, struct gfx_rect *out) {
    if (list == NULL || out == NULL) {
        return 0;
    }
    uint32_t n = list->count;
    if (n > DAMAGE_MAX) {
        n = DAMAGE_MAX;
    }
    if (n == 0) {
        return 0;
    }
    for (uint32_t i = 0; i < n; i++) {
        out[i] = list->rects[i];
    }
    bool changed = true;
    while (changed) {
        changed = false;
        for (uint32_t i = 0; i < n; i++) {
            if (out[i].w <= 0 || out[i].h <= 0) {
                continue;
            }
            for (uint32_t j = i + 1; j < n; j++) {
                if (out[j].w <= 0 || out[j].h <= 0) {
                    continue;
                }
                if (!gfx_rect_overlap(out[i], out[j])) {
                    continue;
                }
                int32_t x0 = out[i].x < out[j].x ? out[i].x : out[j].x;
                int32_t y0 = out[i].y < out[j].y ? out[i].y : out[j].y;
                int32_t x1 = (out[i].x + out[i].w) > (out[j].x + out[j].w)
                                 ? (out[i].x + out[i].w)
                                 : (out[j].x + out[j].w);
                int32_t y1 = (out[i].y + out[i].h) > (out[j].y + out[j].h)
                                 ? (out[i].y + out[i].h)
                                 : (out[j].y + out[j].h);
                out[i].x = x0;
                out[i].y = y0;
                out[i].w = x1 - x0;
                out[i].h = y1 - y0;
                out[j].w = 0;
                out[j].h = 0;
                changed = true;
            }
        }
    }
    uint32_t m = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (out[i].w > 0 && out[i].h > 0) {
            out[m++] = out[i];
        }
    }
    /* Keep disjoint regions separate to avoid full-screen bounding-box
     * repaints. Only collapse to a single box if the region count exceeds
     * DAMAGE_MAX/2, which indicates pathological damage accumulation. */
    if (m > (DAMAGE_MAX / 2)) {
        struct gfx_rect box = out[0];
        for (uint32_t i = 1; i < m; i++) {
            int32_t x0 = box.x < out[i].x ? box.x : out[i].x;
            int32_t y0 = box.y < out[i].y ? box.y : out[i].y;
            int32_t x1 = (box.x + box.w) > (out[i].x + out[i].w)
                             ? (box.x + box.w)
                             : (out[i].x + out[i].w);
            int32_t y1 = (box.y + box.h) > (out[i].y + out[i].h)
                             ? (box.y + box.h)
                             : (out[i].y + out[i].h);
            box.x = x0;
            box.y = y0;
            box.w = x1 - x0;
            box.h = y1 - y0;
        }
        out[0] = box;
        m = 1;
    }
    return m;
}
