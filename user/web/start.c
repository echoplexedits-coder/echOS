/* The start page is native UI. No web content is interpolated into markup. */
#include "start.h"
#include "raster.h"
#include <echos/netutil.h>
#include <echos/unistd.h>

static const struct {
    const char *label, *detail, *url;
    enum gx_icon_kind icon;
    uint32_t color;
} sites[] = {
    {"Welcome", "Local document", "/HELLO.TXT", GX_ICON_FILE, 0x286be8},
    {"Browser guide", "Read offline", "/WEB.HTM", GX_ICON_INFO, 0x854ace},
    {"Example Domain", "HTTPS website", "https://example.com/", GX_ICON_NETWORK, 0x087968}
};

static struct gfx_rect tile(int i) { return (struct gfx_rect){32+i*264, 251, 248, 76}; }
static struct gfx_rect row(int i) { return (struct gfx_rect){32, 374+i*40, 776, 36}; }

const char *start_hit(int x, int y, const char *recent[3]) {
    for (int i=0; i<3; i++) {
        if (gx_hit(tile(i),x,y)) return sites[i].url;
        if (recent[i] && gx_hit(row(i),x,y)) return recent[i];
    }
    return NULL;
}

/* Layered sunset, clipped at the right edge of the banner. */
static void banner(struct gfx_surface *s) {
    gx_round(s,(struct gfx_rect){32,82,776,128},18,0x1a3675);
    /* This window has a fixed 840 x 544 surface, validated by gx_open. */
    for (int y=0; y<128; y++) {
        int dy = y<18 ? 18-y : y>109 ? y-109 : 0;
        int inset=0;
        while ((18-inset)*(18-inset)+dy*dy>324) inset++;
        uint32_t sky=gfx_blend(0x4861c6,0xffad98, y*2);
        for (int x=400; x<808-inset; x++) {
            int dx=x-698, sun=y-59;
            uint32_t color = dx*dx+sun*sun<31*31 ? 0xffefc9 : sky;
            int hill=x-552;
            if (y>66+hill*hill/1150) color=0x5359bb;
            hill=x-796;
            if (y>73+hill*hill/1400) color=0x3149a2;
            hill=x-620;
            if (y>104+hill*hill/1600) color=0x203c82;
            s->pixels[(82+y)*s->stride+x] =
                gfx_blend(0x1a3675,color,x<600 ? (x-400)*255/200 : 255);
        }
    }
    struct echos_netinfo net = {0};
    bool online=netinfo(&net)==0 && net.device_up && net.configured && net.link_up;
    char ip[16];
    echos_format_ip(net.ip,ip);
    gfx_disc(s,63,107,4,online ? 0x6af0c1 : 0xffc489);
    gx_bold(s,76,103,online ? echos_nic_name(net.driver) : "Offline",0xe1ebff);
    gx_text(s,online ? 169 : 136,103,online ? ip : "Local files available",1,0xd3e2ff);
    draw_run(s,58,121,38,0xffffff,"Explore echOS");
    gx_text(s,60,176,"Press Ctrl+L to enter a website or a file path.",1,0xe1ebff);
}

void start_draw(struct gfx_surface *s, const struct gx_theme *t, const char *recent[3]) {
    gfx_fill_rect(s,(struct gfx_rect){0,60,840,450},t->back);
    banner(s);
    gx_bold(s,34,227,"Quick access",t->text);
    for (int i=0; i<3; i++) {
        struct gfx_rect r=tile(i);
        gx_card(s,r,t);
        gx_round(s,(struct gfx_rect){r.x+16,r.y+18,40,40},12,sites[i].color);
        gx_icon(s,r.x+24,r.y+26,24,sites[i].icon,0xffffff);
        gx_bold(s,r.x+70,r.y+24,sites[i].label,t->text);
        gx_text(s,r.x+70,r.y+44,sites[i].detail,1,t->dim);
    }
    gx_bold(s,34,348,recent[0] ? "Recently visited" : "Keyboard shortcuts",t->text);
    static const char *const hints[] = {"Find a word on the page", "Go back or forward", "Reload the current page"};
    static const char *const keys[] = {"Ctrl+F", "Alt+Left / Right", "Ctrl+R"};
    for (int i=0; i<3; i++) {
        if (recent[0] && !recent[i]) break;
        struct gfx_rect r=row(i);
        gx_round(s,r,9,t->window);
        gx_icon(s,r.x+12,r.y+10,16,recent[0] ? GX_ICON_CLOCK : GX_ICON_INFO,t->dim);
        gx_text_fit(s,r.x+40,r.y+14,r.w-84,recent[0] ? recent[i] : hints[i],1,t->text);
        if (recent[0]) gx_icon(s,r.x+r.w-30,r.y+10,16,GX_ICON_CHEVRON,t->dim);
        else gx_text(s,r.x+r.w-16-gx_text_width(keys[i],1),r.y+14,keys[i],1,t->dim);
    }
}
