#ifndef WEB_START_H
#define WEB_START_H
#include <echos/gui.h>

void start_draw(struct gfx_surface *s, const struct gx_theme *theme,
                const char *recent[3]);
const char *start_hit(int x, int y, const char *recent[3]);
#endif
