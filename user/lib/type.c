/* Proportional interface text. Positions are anchored on the same 8 or
 * 16 px centre line as the original widgets. Terminal and editor cells use gx_mono. */
#include <echos/gui.h>

extern const uint8_t gx_font_data[];

struct face {
    int32_t width, height, offset;
};

static const struct face regular = {18, 18, 0};
static const struct face bold = {18, 18, 95 * 163};
static const struct face heading = {24, 24, 95 * 163 * 2};
static const struct face mono = {12, 18, 95 * (163 * 2 + 289)};

static const uint8_t *glyph(const struct face *font, unsigned char c) {
    if (c < 32 || c > 126) c = '?';
    return gx_font_data + font->offset + (c - 32) * (1 + font->width * font->height / 2);
}

static int32_t measure(const struct face *font, const char *text) {
    int32_t width = 0;
    if (text) {
        while (*text) width += glyph(font, *text++)[0];
    }
    return width;
}

int32_t gx_text_width(const char *text, uint8_t scale) {
    return measure(scale == 1 ? &regular : &heading, text);
}

int32_t gx_bold_width(const char *text) {
    return measure(&bold, text);
}

static void draw(struct gfx_surface *s, int32_t x, int32_t y,
                 const char *text, const struct face *font, uint32_t ink,
                 int32_t limit) {
    if (!s || !s->pixels || !text) return;
    struct gfx_rect clip = {0, 0, s->width, s->height};
    if (s->clipped) clip = gfx_intersect(clip, s->clip);
    if (limit >= 0) {
        clip = gfx_intersect(clip, (struct gfx_rect){x, 0, limit, s->height});
    }
    if (gfx_rect_empty(clip)) return;
    y -= font == &heading ? 4 : 5;
    int32_t dots = 3 * glyph(font, '.')[0];
    bool shorten = limit >= 0 && measure(font, text) > limit;
    if (shorten && limit < dots) return;
    while (*text) {
        const uint8_t *data = glyph(font, *text++);
        if (shorten && data[0] + dots > limit) {
            text = "..";
            data = glyph(font, '.');
            shorten = false;
        }
        int32_t advance = *data++;
        for (int32_t row = 0; row < font->height; row++) {
            int32_t py = y + row;
            if (py < clip.y || py >= clip.y + clip.h) continue;
            uint32_t *line = s->pixels + (uint64_t)py * s->stride;
            for (int32_t col = 0; col < font->width; col++) {
                int32_t px = x + col - 1;
                if (px < clip.x || px >= clip.x + clip.w) continue;
                uint8_t pair = data[(row * font->width + col) / 2];
                uint8_t alpha = (col & 1) ? pair & 15 : pair >> 4;
                if (alpha) line[px] = gfx_blend(line[px], ink, alpha * 17u);
            }
        }
        x += advance;
        if (limit >= 0) limit -= advance;
    }
}

void gx_text(struct gfx_surface *s, int32_t x, int32_t y, const char *text,
             uint8_t scale, uint32_t ink) {
    draw(s, x, y, text, scale == 1 ? &regular : &heading, ink, -1);
}

void gx_mono(struct gfx_surface *s, int32_t x, int32_t y, const char *text,
             uint32_t ink) {
    draw(s, x, y, text, &mono, ink, -1);
}

void gx_bold(struct gfx_surface *s, int32_t x, int32_t y, const char *text,
             uint32_t ink) {
    draw(s, x, y, text, &bold, ink, -1);
}

void gx_text_fit(struct gfx_surface *s, int32_t x, int32_t y, int32_t width,
                 const char *text, uint8_t scale, uint32_t ink) {
    if (width > 0) draw(s, x, y, text, scale == 1 ? &regular : &heading, ink, width);
}
