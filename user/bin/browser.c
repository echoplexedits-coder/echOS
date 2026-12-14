/* Ring 3 browser. Only the worker touches the network. */
#include "../web/page.h"
#include "../web/start.h"
#include <echos/gui.h>
#include <echos/unistd.h>
#include <echos/web.h>
#include <echos/string.h>
#include <echos/runtime.h>

#define URL WEB_URL
#define ROWS 410
#define HISTORY 24
static struct gx_window *win;
static struct gx_theme theme;
static char addresses[HISTORY][URL], input[URL], body[ECHOS_HTTP_LIMIT+1];
static int first, current, last;
static bool editing, finding, selected, no_match, loading;
static int cursor, offsets[HISTORY];
static const char *recent[3];
static const char *status;

static bool home(void) { return !strcmp(addresses[current],"about:home"); }

static void toolbar(void) {
    struct gfx_surface *s = &win->surface;
    gfx_fill_rect(s,(struct gfx_rect){0,0,840,60},theme.header);
    const char *buttons[] = {"<",">","Home",loading ? "Stop" : "Reload"};
    for (int i=0;i<4;i++) {
        struct gfx_rect button={10+i*64,13,60,34};
        if ((!i && !current) || (i==1 && current==last)) {
            gx_round(s,button,9,theme.button);
            gx_text(s,button.x+26,26,buttons[i],1,theme.dim);
        } else gx_button(s,button,buttons[i],false,false,&theme);
    }
    gx_round(s,(struct gfx_rect){274,13,488,34},10,theme.window);
    gx_round_outline(s,(struct gfx_rect){274,13,488,34},10,
                     editing ? (no_match ? theme.bad : theme.accent) : theme.border);
    int left=finding ? 341 : 286, width=745-left;
    if (finding) gx_bold(s,286,26,"Find",theme.accent_bright);
    const char *field = editing ? input : addresses[current];
    int advance=0;
    if (editing) {
        /* Measure only the visible suffix before the caret. */
        int begin=cursor;
        while (begin>0) {
            char c[2]={input[begin-1],0};
            int step=gx_text_width(c,1);
            if (advance+step>width-4) break;
            advance+=step;
            begin--;
        }
        field+=begin;
        if (selected) gx_round(s,(struct gfx_rect){left-2,20,advance+5,20},4,
                               gfx_blend(theme.window,theme.accent,90));
        gfx_set_clip(s,(struct gfx_rect){left,15,width,30});
        gx_text(s,left,26,field,1,theme.text);
        if (!selected) gfx_fill_rect(s,(struct gfx_rect){left+advance,22,1,16},theme.accent);
        gfx_clear_clip(s);
    } else gx_text_fit(s,left,26,width,field,1,theme.text);
    gx_button(s,(struct gfx_rect){770,13,58,34},finding ? "Next" : "Go",false,true,&theme);
}

static void footer(void) {
    struct gfx_surface *s=&win->surface;
    gfx_fill_rect(s,(struct gfx_rect){0,510,840,34},theme.header);
    const char *label=finding ? (no_match ? "No match" : "Find on page") : status;
    gx_text_fit(s,18,523,548,label,1,no_match ? theme.bad : theme.dim);
    const char *hint=finding ? "Enter   Next match      Esc   Close" :
                     loading ? "Esc   Stop loading" : "Ctrl+L   Address      Ctrl+F   Find";
    gx_text(s,820-gx_text_width(hint,1),523,hint,1,theme.dim);
}

static void paint(void) {
    toolbar();
    if (home()) start_draw(&win->surface,&theme,recent);
    else page_draw(&win->surface,first);
    footer();
    gx_present(win);
}

static const char *fetch(void) {
    const char *url=addresses[current];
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
    next_image=image_count;
    loading=false;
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
    loading=false;
    int count=page_layout(page,addresses[current],html);
    first=page_scroll(offsets[current]);
    paint();
    printf("Browser    : rendered %d lines, %s\n",count,status);
}

static void load(void) {
    cancel_download();
    page_clear();
    next_image=0;
    editing=finding=selected=no_match=false;
    first=0;
    const char *url=addresses[current];
    if (home()) {
        for (int i=0;i<3;i++) recent[i]=NULL;
        int n=0;
        for (int i=current-1;i>=0 && n<3;i--) {
            if (!strcmp(addresses[i],"about:home")) continue;
            bool seen=false;
            for (int j=0;j<n;j++) if (!strcmp(recent[j],addresses[i])) seen=true;
            if (!seen) recent[n++]=addresses[i];
        }
        status="Start page   /   echOS Browser";
        paint();
        printf("Browser    : Start page, %d recent pages\n",n);
        return;
    }
    if (web_scheme(url)) {
        struct echos_netinfo net={0};
        if (netinfo(&net) || !net.device_up || !net.link_up || !net.configured) {
            status="Offline";
            show(!net.device_up ? "Attach an E1000 or VirtIO Ethernet adapter to the VM." :
                 !net.link_up ? "Connect the virtual network cable and restart echOS." :
                 "No DHCP lease. Check the VM network settings and restart echOS.",false);
            return;
        }
        loading=true;
        status="Loading...";
        paint();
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
            first=page_scroll(offsets[current]);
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
    int ready=poll(events,channel,worker || channel>=0 || next_image<image_count ? 1 : ECHOS_TIMER_HZ);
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
    size_t prefix=(!starts(url,"about:") && !starts(url,"http:") &&
                   !starts(url,"https:") && *url!='/') ? 8 : 0;
    if (strlen(url)+prefix >= URL) return;
    if (prefix) memcpy(normalized,"https://",prefix);
    strlcpy(normalized+prefix,url,URL-prefix);
    if (!strcmp(normalized,addresses[current])) { load(); return; }
    if (current==HISTORY-1) {
        memmove(addresses,addresses+1,sizeof(addresses)-URL);
        memmove(offsets,offsets+1,sizeof(offsets)-sizeof(offsets[0]));
        current--;
    }
    strlcpy(addresses[++current],normalized,URL);
    offsets[current]=0;
    last=current;
    load();
}

static void stop(void) {
    cancel_download();
    status="Cancelled";
    paint();
}

static void search(bool next) {
    int pos=page_find(input,next);
    no_match=*input && pos<0;
    if (pos>=0) offsets[current]=first=pos;
    paint();
}

static void action(int button) {
    switch (button) {
        case 0: if (current) { current--; load(); } break;
        case 1: if (current<last) { current++; load(); } break;
        case 2: visit("about:home"); break;
        case 3: if (loading) stop(); else load(); break;
        case 4:
            if (finding) search(true);
            else if (editing) visit(input);
            else load();
            break;
    }
}

static void refresh_field(void) {
    toolbar();
    gx_present_rect(win,(struct gfx_rect){0,0,840,60});
}

static void focus_field(bool find) {
    if (find && (home() || loading)) return;
    bool was_finding=finding;
    if (was_finding) page_find("",false);
    editing=true;
    finding=find;
    no_match=false;
    strlcpy(input,find ? "" : addresses[current],URL);
    cursor=strlen(input);
    selected=cursor>0;
    if (was_finding || finding) paint();
    else refresh_field();
}

static void blur(void) {
    bool repaint=finding;
    editing=finding=selected=no_match=false;
    if (repaint) { page_find("",false); paint(); }
    else refresh_field();
}

static void scroll(int position) {
    int next=page_scroll(position);
    if (next==first) return;
    offsets[current]=first=next;
    page_draw(&win->surface,first);
    gx_present_rect(win,(struct gfx_rect){0,60,840,PAGE_HEIGHT});
}

static void edit_key(const struct gx_event *e) {
    int len=strlen(input);
    bool changed=false;
    if ((e->mods&4) && e->key==0x1e) {
        selected=true;
        cursor=len;
        refresh_field();
        return;
    }
    if (e->key==0x4b) cursor=selected ? 0 : cursor>0 ? cursor-1 : 0;
    else if (e->key==0x4d) cursor=selected ? len : cursor<len ? cursor+1 : len;
    else if (e->key==0x47) cursor=0;
    else if (e->key==0x4f) cursor=len;
    else if (e->key==0x0e || e->key==0x53) {
        if (selected) { cursor=0; input[0]=0; }
        else {
            if (e->key==0x0e) {
                if (!cursor) return;
                cursor--;
            }
            if (cursor==len) return;
            memmove(input+cursor,input+cursor+1,len-cursor);
        }
        changed=true;
    } else if (e->character>=32 && e->character<127) {
        if (selected) { cursor=len=0; input[0]=0; }
        if (len>=URL-1) return;
        memmove(input+cursor+1,input+cursor,len-cursor+1);
        input[cursor++]=e->character;
        changed=true;
    } else return;
    selected=false;
    if (finding && changed) search(false);
    else refresh_field();
}

static void key_press(const struct gx_event *e) {
    if ((e->mods&4) && e->key==0x26) focus_field(false);
    else if ((e->mods&4) && e->key==0x21) focus_field(true);
    else if (((e->mods&4) && e->key==0x13) || e->key==0x3f) load();
    else if ((e->mods&8) && e->key==0x4b) action(0);
    else if ((e->mods&8) && e->key==0x4d) action(1);
    else if ((e->mods&8) && e->key==0x47) action(2);
    else if (e->key==1) {
        if (editing) blur();
        else if (loading || channel>=0) stop();
    } else if (e->key==0x1c && editing) action(4);
    else if (e->key==0x49) scroll(first-ROWS);
    else if (e->key==0x51) scroll(first+ROWS);
    else if (e->key==0x48) scroll(first-32);
    else if (e->key==0x50) scroll(first+32);
    else if (editing) edit_key(e);
    else if (e->key==0x47) scroll(0);
    else if (e->key==0x4f) scroll(0x7fffffff);
}

int main(int argc, char **argv, char **envp) {
    (void)argc; (void)argv; (void)envp;
    if (!raster_init() || gx_connect()) return 1;
    struct gx_prefs prefs;
    gx_prefs_load(&prefs);
    theme=gx_theme_for(&prefs);
    win=gx_open("Browser",840,544);
    if (!win) { raster_close(); return 1; }
    strlcpy(addresses[0],"about:home",URL);
    load();
    for (;;) {
        struct gx_event e;
        while (gx_poll(win,&e)>0) {
            if (e.type==ECHOS_GFX_EV_CLOSE) {
                cancel_download();
                page_clear();
                raster_close();
                gx_close(win);
                return 0;
            }
            if (e.type==ECHOS_GFX_EV_WHEEL) scroll(first+(e.pressed?72:-72));
            else if (e.type==ECHOS_GFX_EV_BUTTON && e.pressed && e.key==1) {
                if (e.y>=13 && e.y<47) {
                    if (e.x>=274 && e.x<762) focus_field(false);
                    else if (e.x>=770 && e.x<828) action(4);
                    else if (e.x>=10 && e.x<266 && (e.x-10)%64<60) action((e.x-10)/64);
                } else if (e.y>=60 && e.y<510) {
                    if (editing) blur();
                    const char *link=home() ? start_hit(e.x,e.y,recent) : page_link(e.x,e.y,first);
                    if (link) visit(link);
                }
            } else if (e.type==ECHOS_GFX_EV_KEY && e.pressed) key_press(&e);
        }
        pump();
    }
}
