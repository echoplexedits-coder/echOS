#ifndef WEB_PAGE_H
#define WEB_PAGE_H
#include <echos/web.h>
#include "raster.h"

#define PAGE_HEIGHT 450
#define IMAGE_LIMIT 4
struct resource {
    char url[WEB_URL];
    struct picture image;
};
extern struct resource resources[IMAGE_LIMIT];
extern int image_count;
void page_clear(void);
int page_layout(const char *text, const char *url, bool html);
int page_scroll(int scroll);
int page_find(const char *query, bool next);
void page_draw(struct gfx_surface *s, int scroll);
const char *page_link(int x, int y, int scroll);
#endif
