#ifndef WEB_RASTER_H
#define WEB_RASTER_H
#include <echos/gfx.h>
struct picture { int width, height; uint8_t *rgba; };
bool raster_init(void);
void raster_close(void);
int glyph_width(int size, unsigned char c);
void draw_run(struct gfx_surface *s, int x, int y, int size, uint32_t color, const char *text);
bool picture_load(struct picture *im, const void *bytes, int length);
void picture_free(struct picture *im);
void picture_draw(struct gfx_surface *s, int x, int y, const struct picture *im);
#endif
