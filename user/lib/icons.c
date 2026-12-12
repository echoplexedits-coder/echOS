/* Dock and launcher art. Draw at a common resolution and sample each
 * destination pixel four times. Full transparency is reserved for corners. */
#include <echos/gui.h>

#define ART 108
#define CLEAR 0xFF000000u

static void box(struct gfx_surface *s, int x, int y, int w, int h,
                int radius, uint32_t colour) {
    gfx_round_rect(s, (struct gfx_rect){x, y, w, h}, radius, colour);
}

static void tile(struct gfx_surface *s, uint32_t top, uint32_t bottom) {
    for (int y = 0; y < ART; y++) {
        int edge = y < ART / 2 ? y : ART - 1 - y;
        int inset = gfx_corner_inset(26, edge);
        uint32_t ink = gfx_blend(top, bottom, y * 255 / (ART - 1));
        if (y < 3) ink = gfx_blend(ink, 0xFFFFFF, 100 - 32 * y);
        box(s, inset, y, ART - 2 * inset, 1, 0, ink);
    }
}

static void artwork(struct gfx_surface *s, enum gx_icon_kind kind) {
    switch (kind) {
        case GX_ICON_APPS: {
            static const uint32_t colours[9] = {
                0xFF5341, 0xFFAD17, 0x45C575, 0x219CFB, 0x6471F4,
                0xAE55DF, 0x48BFDA, 0xFD5271, 0x354966
            };
            tile(s, 0xFFFFFF, 0xDADFEF);
            for (int i = 0; i < 9; i++) {
                box(s, 17 + i % 3 * 26, 17 + i / 3 * 26, 22, 22, 6, colours[i]);
            }
            break;
        }
        case GX_ICON_FOLDER:
            tile(s, 0x57CDFF, 0x0060ED);
            box(s, 14, 23, 38, 24, 7, 0xDAF8FF);
            box(s, 14, 30, 80, 54, 8, 0xDAF8FF);
            box(s, 19, 36, 70, 34, 4, 0x64ADFA);
            box(s, 21, 40, 66, 36, 4, 0xD6EAFF);
            box(s, 14, 45, 80, 42, 8, 0x055BC5);
            box(s, 14, 43, 80, 42, 8, 0xFFFFFF);
            break;
        case GX_ICON_GEAR: {
            tile(s, 0xEEF0F5, 0x939EB4);
            gfx_disc(s, 54, 54, 43, 0x50596B);
            gfx_ring(s, 54, 54, 43, 3, 0xDBDEE7, 0);
            static const int spokes[][2] = {{35, 0}, {30, 18}, {18, 30},
                                             {0, 35}, {-18, 30}, {-30, 18}};
            for (int i = 0; i < 6; i++) {
                int dx = spokes[i][0], dy = spokes[i][1];
                gfx_line(s, 54 - dx, 54 - dy, 54 + dx, 54 + dy, 7, 0xDCE2EA);
            }
            gfx_disc(s, 54, 54, 29, 0xE8EBF2);
            gfx_disc(s, 54, 54, 19, 0x565E70);
            gfx_disc(s, 54, 54, 12, 0xBBC4D4);
            break;
        }
        case GX_ICON_ACTIVITY:
            tile(s, 0xBBC6D0, 0x768292);
            box(s, 5, 5, 98, 98, 22, 0x131A21);
            for (int i = 18; i < 100; i += 18) {
                box(s, i, 13, 1, 82, 0, 0x32414E);
                box(s, 13, i, 82, 1, 0, 0x32414E);
            }
            gfx_line(s, 11, 65, 28, 65, 5, 0x4DF6A0);
            gfx_line(s, 28, 65, 42, 28, 5, 0x4DF6A0);
            gfx_line(s, 42, 28, 56, 80, 5, 0x4DF6A0);
            gfx_line(s, 56, 80, 71, 45, 5, 0x4DF6A0);
            gfx_line(s, 71, 45, 81, 59, 5, 0x4DF6A0);
            gfx_line(s, 81, 59, 96, 59, 5, 0x4DF6A0);
            break;
        case GX_ICON_TERMINAL:
            tile(s, 0x707788, 0x353C4A);
            box(s, 4, 4, 100, 100, 23, 0x12151F);
            gfx_line(s, 23, 32, 45, 53, 7, 0xFFFFFF);
            gfx_line(s, 45, 53, 23, 74, 7, 0xFFFFFF);
            box(s, 52, 70, 33, 7, 2, 0x5DF0BC);
            break;
        case GX_ICON_CALC:
            tile(s, 0x535561, 0x20212B);
            box(s, 15, 14, 78, 21, 6, 0xE8F0F8);
            for (int i = 0; i < 12; i++) {
                gfx_disc(s, 24 + 20 * (i % 4), 48 + 20 * (i / 4), 8,
                         i % 4 == 3 ? 0xFF9F17 : i < 3 ? 0xC9CFDB : 0x737782);
            }
            break;
        case GX_ICON_EDITOR:
            tile(s, 0xFFDF64, 0xFFA823);
            box(s, 14, 15, 80, 81, 9, 0xDB7814);
            box(s, 14, 12, 80, 81, 9, 0xFFFFFF);
            for (int y = 32; y <= 78; y += 15) {
                box(s, 24, y, 60, 3, 0, 0xBCC8D8);
            }
            gfx_line(s, 44, 80, 88, 36, 12, 0x1164DC);
            gfx_line(s, 44, 76, 86, 34, 5, 0x54B8FD);
            gfx_line(s, 88, 36, 92, 32, 12, 0x2F3F65);
            gfx_line(s, 35, 89, 41, 83, 6, 0x293553);
            break;
        default:
            tile(s, 0x77BFFF, 0x1557E8);
            gx_icon(s, 22, 22, 64, kind, 0xFFFFFF);
    }
}

void gx_app_icon(struct gfx_surface *s, int32_t x, int32_t y,
                 int32_t size, enum gx_icon_kind kind) {
    if (size < 8 || !s || !s->pixels) return;
    static uint32_t pixels[ART][ART];
    struct gfx_surface canvas;
    gfx_wrap(&canvas, pixels, ART, ART, ART);
    gfx_fill(&canvas, CLEAR);
    artwork(&canvas, kind);
    struct gfx_rect bounds = {0, 0, s->width, s->height};
    if (s->clipped) bounds = gfx_intersect(bounds, s->clip);
    struct gfx_rect r = gfx_intersect(bounds, (struct gfx_rect){x, y, size, size});
    for (int py = r.y; py < r.y + r.h; py++) {
        for (int px = r.x; px < r.x + r.w; px++) {
            uint32_t *dest = &s->pixels[(uint64_t)py * s->stride + px];
            uint32_t rb = 0, g = 0;
            for (int j = 0; j < 4; j++) {
                int u = ((px - x) * 4 + 1 + 2 * (j & 1)) * ART / (size * 4);
                int v = ((py - y) * 4 + 1 + (j & 2)) * ART / (size * 4);
                uint32_t c = pixels[v][u];
                if (c == CLEAR) c = *dest;
                rb += c & 0xFF00FF;
                g += c & 0x00FF00;
            }
            *dest = ((rb >> 2) & 0xFF00FF) | ((g >> 2) & 0x00FF00);
        }
    }
}
