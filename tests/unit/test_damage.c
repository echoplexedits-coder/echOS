/*
 * EchOS — deterministic tests for the compositor's damage policy.
 *
 * These run on the host, not in QEMU: the damage code is pure rectangle
 * arithmetic, and every case below is checked by exact geometry rather than
 * by a screenshot. The policy being tested is the one linked into
 * GFXSERVER.ELF (user/lib/damage.c), so a regression there fails here before
 * a graphics session is ever booted.
 */

#include <echos/damage.h>

#include <stdio.h>

static int checks;
static int failures;

static void check(int condition, const char *what) {
    checks++;
    if (!condition) {
        failures++;
        printf("FAIL %s\n", what);
    }
}

static int rect_is(struct gfx_rect r, int32_t x, int32_t y, int32_t w,
                   int32_t h) {
    return r.x == x && r.y == y && r.w == w && r.h == h;
}

static int rect_contains(struct gfx_rect outer, struct gfx_rect inner) {
    return inner.x >= outer.x && inner.y >= outer.y &&
           inner.x + inner.w <= outer.x + outer.w &&
           inner.y + inner.h <= outer.y + outer.h;
}

/* Every input rectangle must be inside one output rectangle. */
static int covered(struct damage_list *list, struct gfx_rect *merged,
                   uint32_t count) {
    for (uint32_t i = 0; i < list->count; i++) {
        int found = 0;
        for (uint32_t j = 0; j < count; j++) {
            if (rect_contains(merged[j], list->rects[i])) {
                found = 1;
                break;
            }
        }
        if (!found) {
            return 0;
        }
    }
    return 1;
}

int main(void) {
    const struct gfx_rect screen = {0, 0, 1280, 800};
    struct damage_list list;
    struct gfx_rect out[DAMAGE_MAX];

    /* 1. An empty list merges to nothing. */
    damage_reset(&list);
    check(list.count == 0, "reset leaves an empty list");
    check(damage_merge(&list, out) == 0, "an empty list merges to zero regions");

    /* 2. A rectangle without growth is recorded exactly. */
    damage_reset(&list);
    check(damage_add(&list, (struct gfx_rect){10, 20, 30, 40}, screen, 0),
          "a plain rectangle is accepted");
    check(list.count == 1 && rect_is(list.rects[0], 10, 20, 30, 40),
          "a plain rectangle keeps its geometry");
    check(damage_merge(&list, out) == 1 && rect_is(out[0], 10, 20, 30, 40),
          "a single rectangle merges to itself");

    /* 3. Growth is applied on every side and clipped to the screen. */
    damage_reset(&list);
    check(damage_add(&list, (struct gfx_rect){10, 10, 20, 20}, screen, 29),
          "a grown rectangle is accepted");
    check(list.count == 1 && rect_is(list.rects[0], 0, 0, 59, 59),
          "growth is added on all sides and clipped at the origin");

    damage_reset(&list);
    check(damage_add(&list, (struct gfx_rect){1270, 790, 10, 10}, screen, 29),
          "a rectangle at the far corner is accepted");
    check(list.count == 1 && rect_is(list.rects[0], 1241, 761, 39, 39),
          "growth is clipped at the far edge");

    /* 4. An empty or fully clipped rectangle contributes nothing. */
    damage_reset(&list);
    check(!damage_add(&list, (struct gfx_rect){0, 0, 0, 10}, screen, 0),
          "an empty rectangle is refused");
    check(!damage_add(&list, (struct gfx_rect){-100, -100, 10, 10}, screen, 0),
          "a rectangle outside the screen is refused");
    check(list.count == 0, "refused rectangles leave the list empty");

    /* 5. Disjoint rectangles stay separate. */
    damage_reset(&list);
    damage_add(&list, (struct gfx_rect){0, 0, 10, 10}, screen, 0);
    damage_add(&list, (struct gfx_rect){100, 100, 10, 10}, screen, 0);
    check(damage_merge(&list, out) == 2, "disjoint rectangles stay two regions");

    /* 6. Overlapping rectangles merge to their union. */
    damage_reset(&list);
    damage_add(&list, (struct gfx_rect){0, 0, 10, 10}, screen, 0);
    damage_add(&list, (struct gfx_rect){5, 5, 10, 10}, screen, 0);
    check(damage_merge(&list, out) == 1 && rect_is(out[0], 0, 0, 15, 15),
          "overlapping rectangles merge to the union");

    /* 7. A chain merges transitively: A overlaps B, B overlaps C, A misses C. */
    damage_reset(&list);
    damage_add(&list, (struct gfx_rect){0, 0, 10, 10}, screen, 0);
    damage_add(&list, (struct gfx_rect){8, 0, 10, 10}, screen, 0);
    damage_add(&list, (struct gfx_rect){16, 0, 10, 10}, screen, 0);
    check(damage_merge(&list, out) == 1 && rect_is(out[0], 0, 0, 26, 10),
          "a chain of overlaps merges to one region");

    /* 8. Touching edges are not overlap and must not merge. */
    damage_reset(&list);
    damage_add(&list, (struct gfx_rect){0, 0, 10, 10}, screen, 0);
    damage_add(&list, (struct gfx_rect){10, 0, 10, 10}, screen, 0);
    check(damage_merge(&list, out) == 2,
          "rectangles sharing an edge stay separate");

    /* 9. Every recorded rectangle is covered by the merged output. */
    damage_reset(&list);
    damage_add(&list, (struct gfx_rect){0, 0, 40, 40}, screen, 0);
    damage_add(&list, (struct gfx_rect){30, 30, 40, 40}, screen, 0);
    damage_add(&list, (struct gfx_rect){300, 300, 20, 20}, screen, 0);
    damage_add(&list, (struct gfx_rect){500, 100, 60, 10}, screen, 0);
    uint32_t count = damage_merge(&list, out);
    check(count == 3, "two clusters and one island merge to three regions");
    check(covered(&list, out, count), "the merged regions cover every input");

    /* 10. Merging an already merged result is idempotent. */
    struct damage_list merged_list;
    damage_reset(&merged_list);
    for (uint32_t i = 0; i < count; i++) {
        merged_list.rects[i] = out[i];
    }
    merged_list.count = count;
    struct gfx_rect again[DAMAGE_MAX];
    uint32_t count2 = damage_merge(&merged_list, again);
    check(count2 == count, "merging is idempotent in region count");
    for (uint32_t i = 0; i < count; i++) {
        check(rect_is(again[i], out[i].x, out[i].y, out[i].w, out[i].h),
              "merging is idempotent in geometry");
    }

    /* 11. Overflow replaces the list with the whole screen instead of losing
     *     an update. */
    damage_reset(&list);
    for (int i = 0; i < DAMAGE_MAX; i++) {
        damage_add(&list,
                   (struct gfx_rect){(i % 32) * 40, (i / 32) * 40, 1, 1},
                   screen, 0);
    }
    check(list.count == DAMAGE_MAX, "exactly DAMAGE_MAX rectangles fit");
    damage_add(&list, (struct gfx_rect){0, 400, 1, 1}, screen, 0);
    check(list.count == 1 && rect_is(list.rects[0], 0, 0, 1280, 800),
          "an overflowing list becomes the whole screen");

    /* 12. More than DAMAGE_MAX/2 disjoint regions collapse to one box. */
    damage_reset(&list);
    for (int i = 0; i < (DAMAGE_MAX / 2) + 1; i++) {
        list.rects[i] = (struct gfx_rect){i * 40, 0, 1, 1};
    }
    list.count = (DAMAGE_MAX / 2) + 1;
    check(damage_merge(&list, out) == 1, "pathological damage collapses to one");
    check(rect_is(out[0], 0, 0, (DAMAGE_MAX / 2) * 40 + 1, 1),
          "the collapsed box is the bounding box of every region");

    /* 13. At the threshold the regions stay separate. */
    damage_reset(&list);
    for (int i = 0; i < (DAMAGE_MAX / 2); i++) {
        list.rects[i] = (struct gfx_rect){i * 40, 0, 1, 1};
    }
    list.count = DAMAGE_MAX / 2;
    check(damage_merge(&list, out) == DAMAGE_MAX / 2,
          "DAMAGE_MAX/2 regions are kept separate");

    struct gfx_rect target = {100, 50, 200, 150};
    struct gfx_rect mapped = damage_scale_client((struct gfx_rect){10, 20, 5, 8},
                                                  100, 100, target);
    check(rect_is(mapped, 120, 80, 10, 12), "damage scales to a zoomed window");
    mapped = damage_scale_client((struct gfx_rect){1, 1, 1, 1}, 3, 3,
                                  (struct gfx_rect){0, 0, 5, 5});
    check(rect_is(mapped, 1, 1, 3, 3), "fractional scaling covers changed pixels");
    mapped = damage_scale_client((struct gfx_rect){99, 0, 2, 1}, 100, 100, target);
    check(rect_is(mapped, 100, 50, 200, 150), "invalid damage repaints the full window");
    printf("%d damage checks, %d failed\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
