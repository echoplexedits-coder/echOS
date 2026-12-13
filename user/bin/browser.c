/* Ring 3 browser. Only the worker touches the network. */
#include "../web/page.h"
#include <echos/gui.h>
#include <echos/unistd.h>
#include <echos/web.h>
#include <echos/string.h>
#include <echos/runtime.h>

#define URL 512
#define ROWS 410
#define HISTORY 24
static struct gx_window *win;
static struct gx_theme theme;
static char addresses[HISTORY][URL], input[URL], body[ECHOS_HTTP_LIMIT+1];
static int first, current, last;
static bool editing;
static const char *status;

static void toolbar(void) {
    struct gfx_surface *s = &win->surface;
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
}

static void paint(void) {
    struct gfx_surface *s=&win->surface;
    toolbar();
    page_draw(s,first);
    gfx_fill_rect(s,(struct gfx_rect){0,510,840,34},theme.header);
    gx_text_fit(s,18,523,570,status,1,theme.dim);
    gx_text(s,611,523,"Ctrl+L   Address      PgUp / PgDn",1,theme.dim);
    gx_present(win);
}

static const char *fetch(void) {
    const char *url=addresses[current];
    if (!strcmp(url,"about:home")) {
        status="Start page   /   echOS Browser";
        return "<h1 style='background-color:#eaf2ff;color:#184790;padding:14px'>Explore echOS</h1><p>Choose a page or press Ctrl+L to enter an address.</p>"
               "<h2>On this computer</h2><a href='/HELLO.TXT'>Welcome document</a>"
               "<a href='/LONG-FILENAME-DEMO.TXT'>Long filename example</a>"
               "<h2>On the web</h2><a href='https://example.com/'>Example Domain</a>"
               "<p>HTTPS requires VirtIO networking and RDRAND. Scripts are disabled.</p>";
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
    return "Use https://, http://, a local path or about:home.";
}

static struct web_reply reply;
static int worker, channel=-1, received;
static bool queued;
static int pending_image=-1, next_image;

static void cancel_download(void) {
    queued=false;
    pending_image=-1;
    next_image=0;
    page_clear();
    if (channel>=0) close(channel);
    channel=-1;
    if (worker>0) kill(worker,SIGKILL);
}

static bool download(const char *url, bool image) {
    /* One atomic request fits the 1 KiB pipe. Avoid exposing the unused
     * tail of an address when forking a new fetch process. */
    struct web_request request={.image=image};
    strlcpy(request.url,url,sizeof(request.url));
    int in[2], out[2];
    if (pipe(in)) return false;
    if (pipe(out)) { close(in[0]); close(in[1]); return false; }
    int pid=fork();
    if (!pid) {
        if (dup2(in[0],0)<0 || dup2(out[1],1)<0) exit(126);
        close(in[0]); close(in[1]); close(out[0]); close(out[1]);
        char *args[]={"/BIN/FETCH.ELF",NULL};
        execv(args[0],args);
        exit(127);
    }
    close(in[0]); close(out[1]);
    bool ok=pid>0 && write(in[1],&request,sizeof(request))==sizeof(request);
    close(in[1]);
    if (pid>0) worker=pid;
    if (!ok) { close(out[0]); return false; }
    channel=out[0];
    received=0;
    return true;
}

static void show(const char *page, bool html) {
    int count=page_layout(page,addresses[current],html);
    paint();
    printf("Browser    : rendered %d lines, %s\n",count,status);
}

static void load(void) {
    cancel_download();
    editing=false;
    first=0;
    status="Loading...";
    paint();
    const char *url=addresses[current];
    if (starts(url,"https://") || starts(url,"http://")) {
        if (worker) { queued=true; return; }
        if (download(url,false)) return;
        status="Page unavailable";
        show("Could not start download.",false);
        return;
    }
    status="Page unavailable";
    const char *page=fetch();
    show(page,*url!='/' || *page=='<');
}

static void complete(void) {
    close(channel);
    channel=-1;
    bool bad=received < (int)__builtin_offsetof(struct web_reply,bytes)+1 ||
        reply.length<0 || reply.length>WEB_LIMIT ||
        received!=(int)__builtin_offsetof(struct web_reply,bytes)+reply.length+1;
    if (pending_image>=0) {
        struct picture *pic=&resources[pending_image].image;
        pending_image=-1;
        if (!bad && !reply.error[0] && picture_load(pic,reply.bytes,reply.length)) {
            first=page_scroll(first);
            page_draw(&win->surface,first);
            gx_present_rect(win,(struct gfx_rect){0,60,840,PAGE_HEIGHT});
            printf("Browser    : inline image %dx%d decoded\n",pic->width,pic->height);
        }
        return;
    }
    status="Page unavailable";
    if (bad) {
        show("Download interrupted.",false);
    } else if (reply.error[0]) show(reply.error,false);
    else {
        strlcpy(addresses[current],reply.url,URL);
        status=reply.tls?"HTTPS   /   TLS 1.2 verified":"HTTP   /   Unencrypted";
        show(reply.bytes,true);
    }
}

static void pump(void) {
    if (worker) {
        uint64_t code;
        int done=waitpid_flags(worker,&code,ECHOS_WNOHANG);
        if (done==worker || (done<0 && errno==ECHOS_ECHILD)) {
            worker=0;
            if (queued) load();
        }
    }
    if (!worker && channel<0 && next_image<image_count) {
        int i=next_image++;
        if (download(resources[i].url,true)) pending_image=i;
    }
    int events=POLL_WINDOW | (channel>=0?POLL_PIPE:0);
    int ready=poll(events,channel,1);
    if (ready>0 && (ready&POLL_PIPE)) {
        int room=sizeof(reply)-received;
        int got=read(channel,(char *)&reply+received,room>1024?1024:room);
        if (got>0) received+=got;
        else complete();
    }
}

static void visit(const char *url) {
    if (!*url) return;
    char normalized[URL];
    if (!starts(url,"about:") && !starts(url,"http:") && !starts(url,"https:") && *url!='/') {
        if (strlen(url)+8 >= URL) return;
        strlcpy(normalized,"https://",URL);
        strlcpy(normalized+8,url,URL-8);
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
    if (!raster_init() || gx_connect()) return 1;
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
            if (e.type==ECHOS_GFX_EV_CLOSE) { cancel_download(); raster_close(); gx_close(win); return 0; }
            int before=first;
            if (e.type==ECHOS_GFX_EV_WHEEL) first+=e.pressed?72:-72;
            else if (e.type==ECHOS_GFX_EV_BUTTON && e.pressed && e.key==1) {
                if (e.y>=13 && e.y<47) {
                    if (e.x>=274 && e.x<762) { editing=true; input[0]=0; }
                    else if (e.x>=770) action(4);
                    else if (e.x>=10 && e.x<266) action((e.x-10)/64);
                } else if (e.y>=60 && e.y<510) {
                    const char *link=page_link(e.x,e.y,first);
                    if (link) visit(link);
                }
            } else if (e.type==ECHOS_GFX_EV_KEY && e.pressed) {
                int len=strlen(input);
                if ((e.mods&4) && e.key==0x26) { editing=true; input[0]=0; }
                else if (e.key==1) {
                    if (!editing && (worker || channel>=0)) {
                        cancel_download();
                        status="Cancelled";
                        paint();
                    }
                    editing=false;
                }
                else if (e.key==0x1c && editing) visit(input);
                else if (e.key==0x0e && editing && len) input[len-1]=0;
                else if (e.key==0x49) first-=ROWS;
                else if (e.key==0x51) first+=ROWS;
                else if (e.key==0x48) first-=32;
                else if (e.key==0x50) first+=32;
                else if ((e.mods&8) && e.key==0x4b) action(0);
                else if ((e.mods&8) && e.key==0x4d) action(1);
                else if (editing && e.character>=32 && e.character<127 && len<URL-1) {
                    input[len]=e.character;
                    input[len+1]=0;
                }
            } else continue;
            first=page_scroll(first);
            if (before!=first) {
                page_draw(&win->surface,first);
                gx_present_rect(win,(struct gfx_rect){0,60,840,PAGE_HEIGHT});
            } else {
                toolbar();
                gx_present_rect(win,(struct gfx_rect){0,0,840,60});
            }
        }
        pump();
    }
}
