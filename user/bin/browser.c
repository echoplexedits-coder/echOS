/* A bounded, text-only HTTP and local document reader. */
#include <echos/gui.h>
#include <echos/unistd.h>
#include <echos/netutil.h>
#include <echos/string.h>
#include <echos/runtime.h>

#define URL 512
#define ROWS 18
#define MAX_LINES 640
#define HISTORY 24
static struct gx_window *win;
static struct gx_theme theme;
static char addresses[HISTORY][URL], input[URL], body[ECHOS_HTTP_LIMIT+1];
static struct line { char text[128], link[URL]; bool heading; } lines[MAX_LINES];
static int count, first, current, last;
static bool editing;
static const char *status;

static void paint(void) {
    struct gfx_surface *s = &win->surface;
    gfx_fill(s, theme.window);
    gfx_fill_rect(s,(struct gfx_rect){0,0,840,60},theme.header);
    const char *buttons[] = {"<",">","Home","Reload"};
    for (int i=0;i<4;i++)
        gx_button(s,(struct gfx_rect){10+i*64,13,60,34},buttons[i],false,false,&theme);
    gx_round(s,(struct gfx_rect){274,13,488,34},10,theme.window);
    gx_round_outline(s,(struct gfx_rect){274,13,488,34},10,editing?theme.accent:theme.border);
    const char *field = editing ? input : addresses[current];
    while (editing && gx_text_width(field,1)>454) field++;
    gx_text_fit(s,286,26,460,field,1,theme.text);
    if (editing) gfx_fill_rect(s,(struct gfx_rect){287+gx_text_width(field,1),22,1,16},theme.accent);
    gx_button(s,(struct gfx_rect){770,13,58,34},"Go",false,true,&theme);
    for (int i=0;i<ROWS && i+first<count;i++) {
        struct line *l = &lines[i+first];
        gx_text_fit(s,38,83+i*24,760,l->text,l->heading?2:1,l->link[0]?theme.accent:theme.text);
    }
    if (count>ROWS)
        gx_round(s,(struct gfx_rect){826,70+first*432/count,5,ROWS*432/count},2,theme.border);
    gfx_fill_rect(s,(struct gfx_rect){0,510,840,34},theme.header);
    gx_text_fit(s,18,523,570,status,1,theme.dim);
    gx_text(s,611,523,"Ctrl+L   Address      PgUp / PgDn",1,theme.dim);
    gx_present(win);
}

static bool starts(const char *p,const char *s) {
    while (*s) {
        char c=*p++;
        if (c>='A' && c<='Z') c+=32;
        if (c!=*s++) return false;
    }
    return true;
}

static void resolve(char *out,const char *href) {
    const char *base=addresses[current];
    int n=0;
    if (!*href || *href=='#') return;
    if (starts(href,"//")) { base="http:"; n=5; }
    else if (!starts(href,"http:") && !starts(href,"https:")) {
        if (starts(base,"http://") && *href=='/') {
            n=7;
            while (base[n] && base[n]!='/') n++;
        } else if (*href!='/') {
            n=strlen(base);
            while (n && base[n-1]!='/') n--;
            if (n==7 && starts(base,"http://")) {
                n=strlen(base);
                if (n+1+strlen(href)>=URL) return;
                memcpy(out,base,n);
                out[n++]='/';
                strlcpy(out+n,href,URL-n);
                return;
            }
        }
    }
    if (n+strlen(href)>=URL) return;
    memcpy(out,base,n);
    strlcpy(out+n,href,URL-n);
}

/* Split at block boundaries and links. Hidden content never executes. */
static void layout(const char *p,bool html) {
    char link[URL]="";
    int used=0, width=0;
    bool heading=false;
    memset(lines,0,sizeof(lines));
    count=first=0;
    while (*p && count<MAX_LINES) {
        if (html && *p=='<') {
            const char *tag=++p;
            while (*p && *p!='>') p++;
            if (!*p) break;
            p++;
            if (starts(tag,"script") || starts(tag,"style") || starts(tag,"head>")) {
                const char *end=starts(tag,"script")?"</script>":starts(tag,"style")?"</style>":"</head>";
                while (*p && !starts(p,end)) p++;
                if (*p) p+=strlen(end);
                continue;
            }
            bool anchor=starts(tag,"a ");
            if (anchor || starts(tag,"/a>") || starts(tag,"h1") || starts(tag,"h2") ||
                starts(tag,"/h") || starts(tag,"p>") || starts(tag,"/p") ||
                starts(tag,"br") || starts(tag,"li") || starts(tag,"div")) {
                if (used) count++;
                used=width=0;
                heading=starts(tag,"h1") || starts(tag,"h2");
            }
            if (starts(tag,"/a>")) link[0]=0;
            if (anchor) {
                link[0]=0;
                while (tag<p && !starts(tag,"href=")) tag++;
                if (p-tag>5) {
                    tag+=5;
                    char quote=(*tag=='"' || *tag==39)?*tag++:' ';
                    char href[URL];
                    int n=0;
                    while (tag<p && *tag!=quote && *tag!='>' && n<URL-1) href[n++]=*tag++;
                    href[n]=0;
                    resolve(link,href);
                }
            }
            continue;
        }
        char c=*p++;
        if (!html && c=='\n') { count++; used=width=0; continue; }
        if (html && c=='&') {
            if (starts(p,"amp;")) { c='&'; p+=4; }
            else if (starts(p,"lt;")) { c='<'; p+=3; }
            else if (starts(p,"gt;")) { c='>'; p+=3; }
            else if (starts(p,"nbsp;")) { c=' '; p+=5; }
        }
        if (c<32 || c>126) c=' ';
        if (html && c==' ' && (!used || lines[count].text[used-1]==' ')) continue;
        char glyph[]={c,0};
        int advance=gx_text_width(glyph,heading?2:1);
        if (used==127 || width+advance>752) {
            if (++count==MAX_LINES) break;
            used=width=0;
        }
        if (!used) {
            strlcpy(lines[count].link,link,URL);
            lines[count].heading=heading;
        }
        lines[count].text[used++]=c;
        width+=advance;
    }
    if (used && count<MAX_LINES) count++;
    if (count==MAX_LINES) status="Display limit reached";
}

static const char *fetch(void) {
    const char *url=addresses[current];
    if (!strcmp(url,"about:home")) {
        status="Start page   /   Text browser";
        return "<h1>Explore echOS</h1><p>Choose a page or press Ctrl+L to enter an address.</p>"
               "<h2>On this computer</h2><a href='/HELLO.TXT'>Welcome document</a>"
               "<a href='/LONG-FILENAME-DEMO.TXT'>Long filename example</a>"
               "<h2>On the web</h2><a href='http://example.com/'>Example Domain</a>"
               "<p>Connect a VirtIO network adapter for HTTP. HTTPS and scripts are unsupported.</p>";
    }
    if (*url=='/') {
        int fd=open(url,O_RDONLY);
        if (fd<0) return "Cannot open this local file.";
        int n=0;
        while (n<ECHOS_HTTP_LIMIT) {
            int remaining=ECHOS_HTTP_LIMIT-n;
            int got=read(fd,body+n,remaining<512?remaining:512);
            if (got<0) {
                close(fd);
                return "Could not read file.";
            }
            if (!got) break;
            n+=got;
        }
        close(fd);
        body[n]=0;
        status=n==ECHOS_HTTP_LIMIT?"Local file limit reached":"Local document";
        return body;
    }
    if (!starts(url,"http://")) return "Use http://, a local path or about:home. HTTPS is unavailable.";
    struct echos_http_request req={0};
    url+=7;
    int n=0;
    while (*url && *url!='/') {
        if (n==253 || *url==':' || *url==' ') return "Enter a hostname without a port.";
        req.host[n++]=*url++;
    }
    if (!n) return "Missing hostname.";
    strlcpy(req.path,*url?url:"/",sizeof(req.path));
    req.ip=echos_parse_ip(req.host);
    if (!req.ip && echos_syscall3(SYS_NETDNS,(long)req.host,(long)&req.ip,0))
        return "No DNS answer. Check the VirtIO network adapter and address.";
    long size=echos_syscall3(SYS_HTTPGET,(long)&req,(long)body,0);
    if (size<=0) return "No HTTP response. Check the network and address.";
    body[size]=0;
    char *p=body;
    while (*p && !starts(p,"\r\n\r\n")) p++;
    if (!*p || !starts(body,"http/")) return "Incomplete HTTP response.";
    status=size==ECHOS_HTTP_LIMIT?"HTTP   /   First 32 KiB only":"HTTP   /   Unencrypted";
    return p+4;
}

static void load(void) {
    editing=false;
    count=first=0;
    status="Loading...";
    paint();
    status="Page unavailable";
    const char *page=fetch();
    layout(page,*addresses[current]!='/' || *page=='<');
    paint();
    printf("Browser    : rendered %d lines, %s\n",count,status);
}

static void visit(const char *url) {
    if (!*url) return;
    char normalized[URL];
    if (!starts(url,"about:") && !starts(url,"http:") && !starts(url,"https:") && *url!='/') {
        if (strlen(url)+7 >= URL) return;
        strlcpy(normalized,"http://",URL);
        strlcpy(normalized+7,url,URL-7);
        url=normalized;
    }
    if (current==HISTORY-1) {
        memmove(addresses,addresses+1,sizeof(addresses)-URL);
        current--;
    }
    strlcpy(addresses[++current],url,URL);
    last=current;
    load();
}

static void action(int button) {
    if (button==2) visit("about:home");
    else if (button==4 && editing) visit(input);
    else {
        if (button==0 && current) current--;
        if (button==1 && current<last) current++;
        load();
    }
}

int main(int argc,char **argv,char **envp) {
    (void)argc; (void)argv; (void)envp;
    if (gx_connect()) return 1;
    struct gx_prefs prefs;
    gx_prefs_load(&prefs);
    theme=gx_theme_for(&prefs);
    win=gx_open("Browser",840,544);
    if (!win) return 1;
    strlcpy(addresses[0],"about:home",URL);
    load();
    for (;;) {
        struct gx_event e;
        while (gx_poll(win,&e)>0) {
            if (e.type==ECHOS_GFX_EV_CLOSE) { gx_close(win); return 0; }
            if (e.type==ECHOS_GFX_EV_WHEEL) first+=e.pressed?3:-3;
            else if (e.type==ECHOS_GFX_EV_BUTTON && e.pressed && e.key==1) {
                if (e.y>=13 && e.y<47) {
                    if (e.x>=274 && e.x<762) { editing=true; input[0]=0; }
                    else if (e.x>=770) action(4);
                    else if (e.x>=10 && e.x<266) action((e.x-10)/64);
                } else if (e.y>=76 && e.y<508) {
                    int row=first+(e.y-76)/24;
                    if (row<count && lines[row].link[0]) visit(lines[row].link);
                }
            } else if (e.type==ECHOS_GFX_EV_KEY && e.pressed) {
                int len=strlen(input);
                if ((e.mods&4) && e.key==0x26) { editing=true; input[0]=0; }
                else if (e.key==1) editing=false;
                else if (e.key==0x1c && editing) visit(input);
                else if (e.key==0x0e && editing && len) input[len-1]=0;
                else if (e.key==0x49) first-=ROWS;
                else if (e.key==0x51) first+=ROWS;
                else if (e.key==0x48) first--;
                else if (e.key==0x50) first++;
                else if ((e.mods&8) && e.key==0x4b) action(0);
                else if ((e.mods&8) && e.key==0x4d) action(1);
                else if (editing && e.character>=32 && e.character<127 && len<URL-1) {
                    input[len]=e.character;
                    input[len+1]=0;
                }
            } else continue;
            if (first>count-ROWS) first=count-ROWS;
            if (first<0) first=0;
            paint();
        }
        sleep_ms(10);
    }
}
