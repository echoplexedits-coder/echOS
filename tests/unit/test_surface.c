/* Host checks for the shared compositor and client rasteriser. */
#include <echos/gui.h>
#include <stdio.h>

static int check_round(int radius, int height) {
    uint32_t solid[20][32], glass[20][32];
    struct gfx_surface a, b;
    gfx_wrap(&a, solid, 32, 20, 32);
    gfx_wrap(&b, glass, 32, 20, 32);
    gfx_fill(&a, 0);
    gfx_fill(&b, 0);
    struct gfx_rect r = {2, 2, 28, height};
    gfx_round_rect(&a, r, radius, 0xffffff);
    gfx_round_rect_alpha(&b, r, radius, 0xffffff, 128);
    for (int y = 0; y < 20; y++) {
        for (int x = 0; x < 32; x++) {
            if (glass[y][x] != (solid[y][x] ? 0x808080u : 0)) return 1;
            if (!gfx_rect_contains(r, x, y)) {
                if (solid[y][x]) return 1;
                continue;
            }
            if (solid[y][x] != solid[height + 3 - y][31 - x]) return 1;
            if (x == 16 && !solid[y][x]) return 1;
        }
    }
    return solid[2][2] != 0 || solid[3][2 + radius - 1] == 0;
}

static int check_wallpaper(void) {
    uint32_t full[80][128], tile[40][64];
    struct gfx_surface a, b;
    gfx_wrap(&a, full, 128, 80, 128);
    gfx_wrap(&b, tile, 64, 40, 64);
    gfx_fill(&a, 0xffffffffu);
    wallpaper_sample(&b, 55, 25, 128, 80);
    struct gfx_rect region = {55, 25, 64, 40};
    wallpaper_fill(&a, region, 128, 80);
    for (int y = 0; y < 80; y++) {
        for (int x = 0; x < 128; x++) {
            uint32_t expected = gfx_rect_contains(region, x, y)
                ? tile[y - 25][x - 55] : 0xffffffffu;
            if (full[y][x] != expected) return 1;
        }
    }
    return tile[0][0] == tile[39][63];
}

static int check_type(void) {
    uint32_t pixels[26][80];
    struct gfx_surface s;
    gfx_wrap(&s, pixels, 80, 26, 80);
    gfx_fill(&s, 0);
    if (gx_text_width("iii", 1) >= gx_text_width("WWW", 1) ||
        gx_text_width("A", 2) <= gx_text_width("A", 1) ||
        gx_bold_width("A") == 0) return 1;
    struct gfx_rect clip = {9, 6, 65, 10};
    gfx_set_clip(&s, clip);
    gx_text_fit(&s, 4, 9, 45, "A very long name", 1, 0xffffff);
    int coverage = 0;
    for (int y = 0; y < 26; y++) {
        for (int x = 0; x < 80; x++) {
            if (!pixels[y][x]) continue;
            if (!gfx_rect_contains(clip, x, y) || x >= 49) return 1;
            if (pixels[y][x] != 0xffffff) coverage++;
        }
    }
    return coverage == 0;
}

static int check_ellipsis(void) {
    uint32_t a[24][48], b[24][48];
    struct gfx_surface fitted, reference;
    gfx_wrap(&fitted, a, 48, 24, 48);
    gfx_wrap(&reference, b, 48, 24, 48);
    gfx_fill(&fitted, 0);
    gfx_fill(&reference, 0);
    int room = gx_text_width("A...", 1);
    gx_text_fit(&fitted, 0, 9, room, "Applications", 1, 0xffffff);
    gx_text(&reference, 0, 9, "A...", 1, 0xffffff);
    for (int y = 0; y < 24; y++)
        for (int x = 0; x < 48; x++)
            if (a[y][x] != b[y][x]) return 1;
    return 0;
}

static int check_mono(void) {
    uint32_t a[24][48], b[24][48];
    struct gfx_surface text, cells;
    gfx_wrap(&text, a, 48, 24, 48);
    gfx_wrap(&cells, b, 48, 24, 48);
    gfx_fill(&text, 0);
    gfx_fill(&cells, 0);
    gx_mono(&text, 4, 8, "Wi.!M", 0xffffff);
    for (int i = 0; i < 5; i++) {
        char glyph[] = {"Wi.!M"[i], 0};
        gx_mono(&cells, 4 + 8 * i, 8, glyph, 0xffffff);
    }
    int coverage = 0;
    for (int y = 0; y < 24; y++) {
        for (int x = 0; x < 48; x++) {
            if (a[y][x] != b[y][x]) return 1;
            if (a[y][x]) coverage++;
        }
    }
    return coverage == 0;
}

int main(void) {
    int failures = check_round(4, 15) + check_round(8, 16) + check_wallpaper();
    failures += check_type() + check_ellipsis() + check_mono();
    printf("6 surface checks, %d failed\n", failures);
    return failures != 0;
}
