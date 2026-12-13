/* Ring 3 only. The font is trusted build data. Remote images use a bounded
 * scratch arena reset after each decode, with a separate owned RGBA copy. */
#include "raster.h"
#include <echos/unistd.h>
#include <echos/string.h>

#define ARENA (16u*1024*1024)
#define CACHE 512
#define SIDE 56
#define RW (ECHOS_PROT_READ|ECHOS_PROT_WRITE)
#define ANON (ECHOS_MAP_PRIVATE|ECHOS_MAP_ANONYMOUS)
static unsigned char *arena;
static size_t used;
static void *allocate(size_t size) {
    if (size > ARENA-used) return NULL;
    void *p=arena+used;
    used+=(size+15)&~(size_t)15;
    return p;
}
static void *grow(void *old, size_t n, size_t size) {
    void *p=allocate(size);
    if (p && old) memcpy(p,old,n<size?n:size);
    return p;
}
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_SIMD
#define STBI_NO_THREAD_LOCALS
#define STBI_MAX_DIMENSIONS 1024
#define STBI_MALLOC(n) allocate(n)
#define STBI_REALLOC_SIZED(p,o,n) grow(p,o,n)
#define STBI_FREE(p) ((void)(p))
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#define STBTT_fabs(x) __builtin_fabs(x)
#define STBTT_sqrt(x) __builtin_sqrt(x)
#define STBTT_pow(x,y) __builtin_pow(x,y)
#define STBTT_malloc(n,u) allocate(n)
#define STBTT_free(p,u) ((void)(p))
#define STBTT_ifloor(x) ((int)(x) - ((x)<(int)(x)))
#define STBTT_iceil(x) ((int)(x) + ((x)>(int)(x)))
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

extern const unsigned char browser_font[];
static stbtt_fontinfo font;
struct glyph {
    int size, code, advance, w, h, x, y;
    unsigned char alpha[SIDE*SIDE];
};
static struct glyph *cache;
bool raster_init(void) {
    if (!stbtt_InitFont(&font,browser_font,0)) return false;
    arena=mmap(NULL,ARENA,RW,ANON);
    cache=mmap(NULL,CACHE*sizeof(*cache),RW,ANON);
    return arena!=MAP_FAILED && cache!=MAP_FAILED;
}

void raster_close(void) {
    if (cache!=MAP_FAILED) munmap(cache,CACHE*sizeof(*cache));
    if (arena!=MAP_FAILED) munmap(arena,ARENA);
}

static struct glyph *glyph(int size, unsigned char c) {
    struct glyph *g=cache+((size*97+c)%CACHE);
    if (g->size==size && g->code==c) return g;
    used=0;
    float scale=stbtt_ScaleForPixelHeight(&font,(float)size);
    int advance, x1, y1;
    stbtt_GetCodepointHMetrics(&font,c,&advance,NULL);
    stbtt_GetCodepointBitmapBox(&font,c,scale,scale,&g->x,&g->y,&x1,&y1);
    g->advance=(int)(advance*scale+0.5f);
    g->w=x1-g->x;
    g->h=y1-g->y;
    if (g->w>SIDE || g->h>SIDE) g->w=g->h=0;
    if (g->w && g->h)
        stbtt_MakeCodepointBitmap(&font,g->alpha,g->w,g->h,SIDE,scale,scale,c);
    g->size=size;
    g->code=c;
    return g;
}
int glyph_width(int size, unsigned char c) {
    return glyph(size,c)->advance;
}

static struct gfx_rect visible(struct gfx_surface *s, struct gfx_rect box) {
    box=gfx_intersect(box,(struct gfx_rect){0,0,s->width,s->height});
    return s->clipped ? gfx_intersect(box,s->clip) : box;
}

void draw_run(struct gfx_surface *s, int x, int y, int size, uint32_t color, const char *text) {
    for (; *text; text++) {
        struct glyph *g=glyph(size,*text);
        int left=x+g->x, top=y+size*4/5+g->y;
        struct gfx_rect r=visible(s,(struct gfx_rect){left,top,g->w,g->h});
        for (int j=r.y; j<r.y+r.h; j++)
            for (int i=r.x; i<r.x+r.w; i++) {
                uint32_t *dst=s->pixels+j*s->stride+i;
                *dst=gfx_blend(*dst,color,g->alpha[(j-top)*SIDE+i-left]);
            }
        x+=g->advance;
    }
}

bool picture_load(struct picture *im, const void *bytes, int length) {
    used=0;
    int w,h,channels;
    unsigned char *pixels=stbi_load_from_memory(bytes,length,&w,&h,&channels,4);
    if (!pixels || w<1 || h<1) return false;
    int width=w>736?736:w, height=h*width/w;
    if (height>400) { width=w*400/h; height=400; }
    if (!width || !height) return false;
    unsigned char *out=mmap(NULL,width*height*4,RW,ANON);
    if (out==MAP_FAILED) return false;
    for (int j=0; j<height; j++)
        for (int i=0; i<width; i++)
            memcpy(out+4*(j*width+i),pixels+4*((j*h/height)*w+i*w/width),4);
    *im=(struct picture){width,height,out};
    return true;
}
void picture_free(struct picture *im) {
    if (im->rgba) munmap(im->rgba,im->width*im->height*4);
    *im=(struct picture){0};
}
void picture_draw(struct gfx_surface *s, int x, int y, const struct picture *im) {
    struct gfx_rect r=visible(s,(struct gfx_rect){x,y,im->width,im->height});
    for (int j=r.y; j<r.y+r.h; j++)
        for (int i=r.x; i<r.x+r.w; i++) {
            uint8_t *src=im->rgba+4*((j-y)*im->width+i-x);
            uint32_t *dst=s->pixels+j*s->stride+i;
            *dst=gfx_blend(*dst,(src[0]<<16)|(src[1]<<8)|src[2],src[3]);
        }
}
