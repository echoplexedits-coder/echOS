#include "page.h"

/* A single column of block boxes. Inline links get a separate run so
 * wrapping and hit testing share exactly the same glyph advances. */
#define LIMIT 640
struct style {
    int size, margin, padding, indent;
    uint32_t ink, paper;
};
struct box {
    struct style style;
    char text[160], link[WEB_URL];
    int width, image, offset;
    struct gfx_rect hit;
};
static struct box boxes[LIMIT];
static int count;
static int match_box=-1, match_at, match_length;
struct resource resources[IMAGE_LIMIT];
int image_count;

void page_clear(void) {
    for (int i=0; i<image_count; i++) picture_free(&resources[i].image);
    count=image_count=0;
    match_box=-1;
}

static int number(const char *p,int lo,int hi) {
    int n=0;
    while (*p>='0' && *p<='9' && n<hi) n=10*n+*p++-'0';
    return n<lo?lo:n>hi?hi:n;
}

static uint32_t color(const char *p,uint32_t fallback) {
    if (*p++!='#') return fallback;
    unsigned rgb=0;
    for (int i=0; i<6; i++,p++) {
        if (*p>='0' && *p<='9') rgb=16*rgb+*p-'0';
        else if ((*p|32)>='a' && (*p|32)<='f') rgb=16*rgb+(*p|32)-'a'+10;
        else return fallback;
    }
    return rgb;
}

static void css(struct style *s,const char *p) {
    while (*p) {
        while (*p==' ') p++;
        const char *key=p;
        while (*p && *p!=':' && *p!=';') p++;
        if (!*p) break;
        if (*p++!=':') continue;
        while (*p==' ') p++;
        if (starts(key,"font-size")) s->size=number(p,12,44);
        else if (starts(key,"margin")) s->margin=number(p,0,48);
        else if (starts(key,"padding")) s->padding=number(p,0,36);
        else if (starts(key,"background")) s->paper=color(p,s->paper);
        else if (starts(key,"color")) s->ink=color(p,s->ink);
        while (*p && *p!=';') p++;
        if (*p) p++;
    }
}

static bool attribute(const char *p,const char *end,const char *key,char *out) {
    while (p<end) {
        while (p<end && *p>' ') p++;
        while (p<end && *p<=' ') p++;
        if (p==end) break;
        if (!starts(p,key)) continue;
        p+=strlen(key);
        while (p<end && *p==' ') p++;
        if (p>=end || *p++!='=') continue;
        while (p<end && *p==' ') p++;
        char q=(*p=='"' || *p==39)?*p++:0;
        int n=0;
        while (p<end && (q?*p!=q:*p>' ')) {
            if (n==WEB_URL-1) return false;
            out[n++]=*p++;
        }
        out[n]=0;
        return n!=0;
    }
    return false;
}

static bool element(const char *p,const char *name) {
    if (!starts(p,name)) return false;
    char c=p[strlen(name)];
    return c=='>' || c=='/' || c<=' ';
}

int page_layout(const char *p,const char *url,bool html) {
    page_clear();
    const struct style normal={20,4,2,0,0x24334b,0xffffff};
    struct style st=normal;
    char link[WEB_URL]={0}, value[WEB_URL];
    int used=0, ordered=0, offset=0;
    while (*p && count<LIMIT) {
        if (html && *p=='<') {
            const char *tag=++p;
            if (starts(tag,"!--")) {
                while (*p && !starts(p,"-->")) p++;
                if (*p) p+=3;
                continue;
            }
            char quote=0;
            while (*p && (quote || *p!='>')) {
                if (*p==quote) quote=0;
                else if (!quote && (*p=='"' || *p==39)) quote=*p;
                p++;
            }
            if (!*p) break;
            const char *end=p++;
            const char *hidden=element(tag,"script")?"</script>":
                element(tag,"style")?"</style>":element(tag,"head")?"</head>":NULL;
            if (hidden) {
                while (*p && !starts(p,hidden)) p++;
                if (*p) p+=strlen(hidden);
                continue;
            }
            bool heading=(*tag|32)=='h' && tag[1]>='1' && tag[1]<='6';
            bool item=element(tag,"li"), image=element(tag,"img");
            bool anchor=element(tag,"a"), close=element(tag,"/a");
            if (element(tag,"ol")) ordered=1;
            if (element(tag,"/ol") || element(tag,"ul")) ordered=0;
            if (!(heading || item || image || anchor || close || element(tag,"p") ||
                  element(tag,"div") || element(tag,"br") || element(tag,"/p") ||
                  element(tag,"/div") || element(tag,"/li") || starts(tag,"/h"))) continue;
            if (used) {
                offset+=boxes[count].width;
                count++;
                used=0;
            }
            if (!anchor && !close) offset=0;
            if (count==LIMIT) break;
            if (close) { link[0]=0; continue; }
            if (anchor) {
                link[0]=0;
                if (attribute(tag,end,"href",value)) resolve_url(link,url,value);
                continue;
            }
            if (image) {
                if (image_count==IMAGE_LIMIT || !attribute(tag,end,"src",value)) continue;
                char *src=resources[image_count].url;
                if (!resolve_url(src,url,value) || !same_origin(url,src)) continue;
                struct box *b=&boxes[count++];
                *b=(struct box){.style=normal,.image=++image_count};
                strlcpy(b->link,link,WEB_URL);
                strlcpy(b->text,"[Image]",sizeof(b->text));
                if (attribute(tag,end,"alt",value)) strlcpy(b->text,value,sizeof(b->text));
                continue;
            }
            if (!element(tag,"br")) st=normal;
            if (heading) {
                st.size=tag[1]=='1'?38:tag[1]=='2'?29:24;
                st.margin=9;
                st.ink=0x132646;
            }
            if (attribute(tag,end,"style",value)) css(&st,value);
            if (item) {
                st.indent=18;
                struct box *b=&boxes[count];
                *b=(struct box){.style=st};
                if (ordered && ordered<100) {
                    if (ordered>=10) b->text[used++]='0'+ordered/10;
                    b->text[used++]='0'+ordered++%10;
                    b->text[used++]='.';
                } else b->text[used++]='-';
                for (int j=0;j<used;j++) b->width+=glyph_width(st.size,b->text[j]);
                b->text[used++]=' ';
                b->width+=glyph_width(st.size,' ');
            }
            continue;
        }
        unsigned char c=*p++;
        if (!html && c=='\n') { if (used) count++; used=0; continue; }
        if (html && c=='&') {
            if (starts(p,"amp;")) { c='&'; p+=4; }
            else if (starts(p,"lt;")) { c='<'; p+=3; }
            else if (starts(p,"gt;")) { c='>'; p+=3; }
            else if (starts(p,"nbsp;")) { c=' '; p+=5; }
            else if (starts(p,"quot;")) { c='"'; p+=5; }
            else if (starts(p,"apos;")) { c=39; p+=5; }
            else if (starts(p,"#39;")) { c=39; p+=4; }
        }
        if (c<32 || c>126) c=' ';
        struct box *b=&boxes[count];
        if (c==' ' && ((!used && !offset) || (used && html && b->text[used-1]==' '))) continue;
        int step=glyph_width(st.size,c), available=764-2*(st.margin+st.padding)-st.indent;
        int word=step;
        if (c==' ' || (!used && offset)) {
            for (const char *q=p; *q>' ' && *q!='<' && word<available; q++)
                word+=glyph_width(st.size,*q);
        }
        if (used==159 || offset+(used?b->width:0)+word>available) {
            if (used && ++count==LIMIT) break;
            offset=0;
            used=0;
            b=&boxes[count];
            if (c==' ') continue;
        }
        if (!used) {
            *b=(struct box){.style=st,.offset=offset};
            strlcpy(b->link,link,WEB_URL);
        }
        b->text[used++]=c;
        b->width+=step;
    }
    if (used && count<LIMIT) count++;
    return count;
}

static int arrange(void) {
    int y=16;
    for (int i=0;i<count;i++) {
        struct box *b=&boxes[i];
        struct style st=b->style;
        struct picture *pic=b->image?&resources[b->image-1].image:NULL;
        int h=pic && pic->rgba?pic->height:st.size+4;
        int w=pic && pic->rgba?pic->width:b->width;
        int top = b->offset ? boxes[i-1].hit.y : y+st.margin+st.padding;
        b->hit=(struct gfx_rect){38+st.indent+st.margin+st.padding+b->offset,top,w,h};
        if (!b->offset) y+=h+2*(st.margin+st.padding);
    }
    return y+16;
}
int page_scroll(int scroll) {
    int max=arrange()-PAGE_HEIGHT;
    return scroll<0 || max<=0 ? 0 : scroll>max ? max : scroll;
}
const char *page_link(int x,int y,int scroll) {
    for (int i=0;i<count;i++)
        if (boxes[i].link[0] && gfx_rect_contains(boxes[i].hit,x,y-60+scroll))
            return boxes[i].link;
    return NULL;
}
void page_draw(struct gfx_surface *s,int scroll) {
    int height=arrange();
    struct gfx_rect area={0,60,840,PAGE_HEIGHT};
    gfx_set_clip(s,area);
    gfx_fill_rect(s,area,0xffffff);
    for (int i=0;i<count;i++) {
        struct box *b=&boxes[i];
        struct gfx_rect r=b->hit;
        struct style st=b->style;
        r.y+=60-scroll;
        if (r.y-st.padding>=510 || r.y+r.h+st.padding<60) continue;
        if (!b->offset && st.paper!=0xffffff)
            gfx_fill_rect(s,(struct gfx_rect){r.x-st.padding,r.y-st.padding,
                764-st.indent-2*st.margin,r.h+2*st.padding},st.paper);
        struct picture *pic=b->image?&resources[b->image-1].image:NULL;
        if (pic && pic->rgba) picture_draw(s,r.x,r.y,pic);
        else {
            if (i==match_box) {
                int x=r.x, w=0;
                for (int j=0;j<match_at;j++) x+=glyph_width(st.size,b->text[j]);
                for (int j=0;j<match_length;j++) w+=glyph_width(st.size,b->text[match_at+j]);
                gfx_fill_rect(s,(struct gfx_rect){x,r.y,w,r.h},0xffdb74);
            }
            draw_run(s,r.x,r.y,st.size,b->link[0]?0x135cce:st.ink,b->text);
        }
        if (b->link[0]) gfx_fill_rect(s,(struct gfx_rect){r.x,r.y+r.h-3,r.w,1},0x135cce);
    }
    if (height>PAGE_HEIGHT) {
        int thumb=PAGE_HEIGHT*PAGE_HEIGHT/height;
        if (thumb<12) thumb=12;
        int top=scroll*(PAGE_HEIGHT-thumb)/(height-PAGE_HEIGHT);
        gfx_fill_rect(s,(struct gfx_rect){831,60+top,5,thumb},0xb6c6da);
    }
    gfx_clear_clip(s);
}


/* Find within a rendered text run. Wrap once, including multiple hits on
 * the same line. The caller redraws only the content area and find bar. */
int page_find(const char *query, bool next) {
    int start = next && match_box>=0 ? match_box : 0;
    int from = next && match_box>=0 ? match_at+1 : 0;
    match_box=-1;
    int n=strlen(query);
    if (!n || n>=160 || !count) return -1;
    char lower[160];
    for (int i=0;i<=n;i++)
        lower[i]=query[i]>='A' && query[i]<='Z' ? query[i]+32 : query[i];
    for (int step=0;step<=count;step++) {
        int i=(start+step)%count;
        struct box *b=&boxes[i];
        if (b->image) continue;
        for (int j=step?0:from;b->text[j];j++) {
            if (!starts(b->text+j,lower)) continue;
            match_box=i;
            match_at=j;
            match_length=n;
            return page_scroll(b->hit.y-PAGE_HEIGHT/3);
        }
    }
    return -1;
}
