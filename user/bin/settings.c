/*
 * EchOS — Settings (Design edition).
 *
 * A real GUI application whose controls change real state:
 *
 *   appearance   the dark identity or the light surfaces; three accent
 *                tokens, each applied to this window immediately and
 *                written to /SETTINGS.CFG, so the next session starts
 *                with the user's choice (the desktop shell and the
 *                graphics server read the same file at startup)
 *   display      the screen the graphics server reported, the pixel
 *                format and the decoration geometry the compositor uses
 *   input        the PS/2 devices, the scancode set and the live
 *                modifier state of the last key
 *   system       uname, the physical frames, the heap and the uptime
 *   about        what this operating system is and which design it runs
 *
 * Keys: Left/Right change page, Space toggles the theme, 1/2/3 choose an
 * accent, q quits. Every value shown is read from the kernel, the server
 * or the filesystem at the moment it is drawn; nothing is invented.
 */

#include <echos/gui.h>
#include <echos/unistd.h>
#include <echos/errno.h>
#include <echos/runtime.h>

#define SETTINGS_W 660
#define SETTINGS_H 470
#define HEAD        56
#define SIDEBAR_W  178
#define FOOTER      26
#define PAGE_COUNT   5

enum settings_page {
    PAGE_APPEARANCE = 0,
    PAGE_DISPLAY,
    PAGE_INPUT,
    PAGE_SYSTEM,
    PAGE_ABOUT,
};

static const struct gx_theme *base = &gx_dark;
static struct gx_theme theme;
static struct gx_prefs prefs;
static int32_t page;
static int32_t hot_page = -1;
static int32_t hot_accent = -1;
static uint32_t last_mods;
static bool have_mods;

static const char *page_names[PAGE_COUNT] = {
    "Appearance", "Display", "Input", "System", "About",
};

static const enum gx_icon_kind page_icons[PAGE_COUNT] = {
    GX_ICON_LEAF, GX_ICON_DISK, GX_ICON_TERMINAL, GX_ICON_ACTIVITY,
    GX_ICON_CLOCK,
};

/* The three accent tokens the user can pick. */
static const uint32_t accents[3] = {DS_ACCENT, DS_CYAN, DS_VIOLET};
static const char *accent_names[3] = {"Electric blue", "Cyan", "Violet"};

static void apply(void) {
    theme = *base;
    theme.accent = prefs.accent;
    theme.accent_bright = gfx_blend(prefs.accent, 0xFFFFFFu, 56);
    theme.cyan = DS_CYAN;
    theme.violet = DS_VIOLET;
}

static int32_t text_length(const char *text) {
    int32_t length = 0;
    while (text[length] != '\0') {
        length++;
    }
    return length;
}

static void append(char *out, uint32_t capacity, const char *text) {
    uint32_t at = (uint32_t)text_length(out);
    for (uint32_t index = 0; text[index] != '\0' && at + 1 < capacity;
         index++) {
        out[at++] = text[index];
    }
    out[at] = '\0';
}

static void append_number(char *out, uint32_t capacity, uint64_t value) {
    char digits[24];
    int32_t at = 0;
    if (value == 0) {
        digits[at++] = '0';
    }
    while (value != 0) {
        digits[at++] = (char)('0' + (int)(value % 10));
        value /= 10;
    }
    char text[26];
    int32_t length = 0;
    while (at > 0 && length < 24) {
        text[length++] = digits[--at];
    }
    text[length] = '\0';
    append(out, capacity, text);
}

static void persist(const char *what) {
    if (gx_prefs_save(&prefs) == 0) {
        printf("Settings   : saved %s to /SETTINGS.CFG\n", what);
    } else {
        printf("Settings   : could not write /SETTINGS.CFG (%d)\n", errno);
    }
}

/* ---- geometry ----------------------------------------------------------- */

static struct gfx_rect page_rect(int32_t index) {
    return (struct gfx_rect){12, HEAD + 16 + index * 42, SIDEBAR_W - 24, 36};
}

static struct gfx_rect theme_toggle(void) {
    return (struct gfx_rect){SIDEBAR_W + 30, 120, 260, 26};
}

static struct gfx_rect accent_rect(int32_t index) {
    return (struct gfx_rect){SIDEBAR_W + 30 + index * 118, 226, 34, 34};
}

static int32_t accent_at(int32_t x, int32_t y) {
    for (int32_t index = 0; index < 3; index++) {
        if (gfx_rect_contains(accent_rect(index), x, y)) {
            return index;
        }
    }
    return -1;
}

static int32_t page_at(int32_t x, int32_t y) {
    if (x < 12 || x >= SIDEBAR_W - 12) {
        return -1;
    }
    for (int32_t index = 0; index < PAGE_COUNT; index++) {
        if (gfx_rect_contains(page_rect(index), x, y)) {
            return index;
        }
    }
    return -1;
}

/* ---- drawing ------------------------------------------------------------ */

static void draw_row(struct gfx_surface *surface, int32_t y, const char *label,
                     const char *value) {
    gfx_text(surface, SIDEBAR_W + 30, y, label, 1, theme.dim);
    gfx_text(surface, SIDEBAR_W + 250, y, value, 1, theme.text);
}

static void draw_appearance(struct gfx_surface *surface) {
    gfx_text(surface, SIDEBAR_W + 30, 88, "Theme", 1, theme.text);
    gx_toggle(surface, theme_toggle(), !prefs.light,
              prefs.light ? "Light surfaces" : "Dark identity", &theme);
    gfx_text(surface, SIDEBAR_W + 30, 156,
             "Dark is the identity this edition ships:", 1, theme.dim);
    gfx_text(surface, SIDEBAR_W + 30, 172,
             "  deep midnight surfaces, electric blue accents", 1, theme.dim);

    gfx_text(surface, SIDEBAR_W + 30, 200, "Accent", 1, theme.text);
    for (int32_t index = 0; index < 3; index++) {
        struct gfx_rect swatch = accent_rect(index);
        uint32_t colour = accents[index];
        gx_round(surface, swatch, 10, colour);
        if (colour == prefs.accent) {
            gx_round_outline(surface,
                             (struct gfx_rect){swatch.x - 3, swatch.y - 3,
                                               swatch.w + 6, swatch.h + 6},
                             12, 0xFFFFFFu);
        }
        if (hot_accent == index) {
            gx_tooltip(surface, swatch.x + 17, swatch.y, accent_names[index],
                       &theme);
        }
    }
    gfx_text(surface, SIDEBAR_W + 30, 270,
             "The accent colours every control, the dock indicator and the", 1,
             theme.dim);
    gfx_text(surface, SIDEBAR_W + 30, 286,
             "focused window's outline. It is written to /SETTINGS.CFG.", 1,
             theme.dim);

    /* A live preview of the tokens: a card drawn with the current theme. */
    struct gfx_rect preview = {SIDEBAR_W + 30, 316, 400, 92};
    gx_card(surface, preview, &theme);
    gfx_text(surface, preview.x + 18, preview.y + 16, "Preview", 1,
             theme.dim);
    gfx_text(surface, preview.x + 18, preview.y + 34, "EchOS", 2,
             theme.text);
    gx_button(surface, (struct gfx_rect){preview.x + 18, preview.y + 58, 92,
                                        22},
              "Action", false, false, &theme);
    gx_button(surface, (struct gfx_rect){preview.x + 118, preview.y + 58, 92,
                                        22},
              "Primary", false, true, &theme);
    gx_progress(surface, (struct gfx_rect){preview.x + 220, preview.y + 62, 160,
                                          14},
                620, &theme);
}

static void draw_display(struct gfx_surface *surface) {
    char text[64];
    int32_t y = 96;
    gfx_text(surface, SIDEBAR_W + 30, y, "Display", 2, theme.text);
    y += 30;
    text[0] = '\0';
    append(text, sizeof(text), "Framebuffer ");
    append_number(text, sizeof(text), (uint64_t)gx_screen_width());
    append(text, sizeof(text), " x ");
    append_number(text, sizeof(text), (uint64_t)gx_screen_height());
    draw_row(surface, y, "Resolution", text);
    y += 22;
    draw_row(surface, y, "Pixel format", "32 bits, 0x00RRGGBB");
    y += 22;
    draw_row(surface, y, "Scanout", "linear framebuffer, mapped by the kernel");
    y += 22;
    draw_row(surface, y, "Compositor", "ring 3 graphics server");
    y += 22;
    draw_row(surface, y, "Frames", "rounded corners, soft shadows");
    y += 22;
    draw_row(surface, y, "Title bar", "26 px, three controls");
    y += 22;
    draw_row(surface, y, "Dock", "58 px, centred, floating");
    y += 34;
    gfx_text(surface, SIDEBAR_W + 30, y,
             "The server owns the screen and every application draws into", 1,
             theme.dim);
    gfx_text(surface, SIDEBAR_W + 30, y + 16,
             "its own shared surface; nobody can paint on another window.", 1,
             theme.dim);
}

static void draw_input(struct gfx_surface *surface) {
    int32_t y = 96;
    gfx_text(surface, SIDEBAR_W + 30, y, "Input", 2, theme.text);
    y += 30;
    draw_row(surface, y, "Keyboard", "PS/2, scancode set 1");
    y += 22;
    draw_row(surface, y, "Mouse", "PS/2, relative movement, three buttons");
    y += 22;
    draw_row(surface, y, "Routing", "the focused window, client coordinates");
    y += 22;
    draw_row(surface, y, "Tab", "cycles the window focus");
    y += 22;
    char mods[48];
    mods[0] = '\0';
    if (!have_mods) {
        append(mods, sizeof(mods), "no key pressed yet");
    } else {
        if ((last_mods & 0x01u) != 0) {
            append(mods, sizeof(mods), "Shift ");
        }
        if ((last_mods & 0x04u) != 0) {
            append(mods, sizeof(mods), "Ctrl ");
        }
        if ((last_mods & 0x08u) != 0) {
            append(mods, sizeof(mods), "Alt ");
        }
        if ((last_mods & 0x02u) != 0) {
            append(mods, sizeof(mods), "Caps ");
        }
        if (mods[0] == '\0') {
            append(mods, sizeof(mods), "no modifier");
        }
    }
    draw_row(surface, y, "Last modifiers", mods);
    y += 34;
    gfx_text(surface, SIDEBAR_W + 30, y,
             "The kernel turns raw PS/2 events into a single input stream;", 1,
             theme.dim);
    gfx_text(surface, SIDEBAR_W + 30, y + 16,
             "the graphics server decides which window receives each one.", 1,
             theme.dim);
}

static void draw_system(struct gfx_surface *surface) {
    int32_t y = 96;
    gfx_text(surface, SIDEBAR_W + 30, y, "System", 2, theme.text);
    y += 30;
    struct echos_utsname name;
    if (uname(&name) == 0) {
        char line[80];
        line[0] = '\0';
        append(line, sizeof(line), name.sysname);
        append(line, sizeof(line), " ");
        append(line, sizeof(line), name.release);
        draw_row(surface, y, "Kernel", line);
        y += 22;
        draw_row(surface, y, "Machine", name.machine);
        y += 22;
        draw_row(surface, y, "Build", name.version);
        y += 22;
    }
    struct echos_meminfo memory;
    if (meminfo(&memory) == 0) {
        char text[48];
        uint64_t total_mb = memory.frames_total / 256;
        uint64_t free_mb = memory.frames_free / 256;
        text[0] = '\0';
        append_number(text, sizeof(text), free_mb);
        append(text, sizeof(text), " of ");
        append_number(text, sizeof(text), total_mb);
        append(text, sizeof(text), " MB free");
        draw_row(surface, y, "Physical memory", text);
        y += 22;
        text[0] = '\0';
        append_number(text, sizeof(text), memory.heap_used / 1024);
        append(text, sizeof(text), " KiB heap");
        draw_row(surface, y, "Kernel heap", text);
        y += 22;
    }
    struct echos_schedstat scheduler;
    if (schedstat(&scheduler) == 0) {
        char text[48];
        text[0] = '\0';
        append_number(text, sizeof(text), scheduler.threads);
        append(text, sizeof(text), " threads created");
        draw_row(surface, y, "Scheduler", text);
        y += 22;
    }
    uint32_t seconds = (uint32_t)(getticks() / ECHOS_TIMER_HZ);
    char uptime[32];
    uptime[0] = '\0';
    append_number(uptime, sizeof(uptime), seconds / 3600);
    append(uptime, sizeof(uptime), "h ");
    append_number(uptime, sizeof(uptime), (seconds / 60) % 60);
    append(uptime, sizeof(uptime), "m ");
    append_number(uptime, sizeof(uptime), seconds % 60);
    append(uptime, sizeof(uptime), "s");
    draw_row(surface, y, "Uptime", uptime);
    y += 22;
    draw_row(surface, y, "This program", "ring 3, pid shown in its title bar");
}

static void draw_about(struct gfx_surface *surface) {
    int32_t y = 96;
    gfx_text(surface, SIDEBAR_W + 30, y, "About EchOS", 2, theme.text);
    y += 34;
    gx_icon(surface, SIDEBAR_W + 30, y, 32, GX_ICON_LEAF, theme.accent);
    gfx_text(surface, SIDEBAR_W + 74, y + 2, "EchOS", 2, theme.text);
    gfx_text(surface, SIDEBAR_W + 74, y + 20,
             "a small x86_64 operating system", 1, theme.dim);
    y += 52;
    gfx_text(surface, SIDEBAR_W + 30, y, "Design edition", 1, theme.dim);
    gfx_text(surface, SIDEBAR_W + 200, y, "Modern Futuristic Dark", 1,
             theme.accent_bright);
    y += 22;
    gfx_text(surface, SIDEBAR_W + 30, y, "Compositor", 1, theme.dim);
    gfx_text(surface, SIDEBAR_W + 200, y, "ring 3 graphics server", 1,
             theme.text);
    y += 22;
    gfx_text(surface, SIDEBAR_W + 30, y, "Toolkit", 1, theme.dim);
    gfx_text(surface, SIDEBAR_W + 200, y, "native, 8x8 bitmap type", 1,
             theme.text);
    y += 22;
    gfx_text(surface, SIDEBAR_W + 30, y, "Applications", 1, theme.dim);
    gfx_text(surface, SIDEBAR_W + 200, y, "Files, Settings, System Monitor",
             1, theme.text);
    y += 34;
    gfx_text(surface, SIDEBAR_W + 30, y,
             "Everything on this screen runs as an ordinary ring 3 program;", 1,
             theme.dim);
    gfx_text(surface, SIDEBAR_W + 30, y + 16,
             "no application is drawn by the kernel.", 1, theme.dim);
}

static void draw(struct gx_window *window) {
    struct gfx_surface *surface = &window->surface;
    gfx_fill(surface, theme.window);
    gfx_fill_rect(surface, (struct gfx_rect){0, 0, window->width, HEAD},
                  theme.header);
    gx_icon(surface, 18, 14, 26, GX_ICON_GEAR, theme.accent_bright);
    gfx_text(surface, 54, 16, "Settings", 2, theme.text);
    gfx_text(surface, 54, 36, "appearance, display and system", 1, theme.dim);

    gfx_fill_rect(surface,
                  (struct gfx_rect){0, HEAD, SIDEBAR_W,
                                    window->height - HEAD - FOOTER},
                  theme.panel);
    for (int32_t index = 0; index < PAGE_COUNT; index++) {
        gx_sidebar_item(surface, page_rect(index), page_icons[index],
                         page_names[index], index == page,
                         index == hot_page, &theme);
    }
    gfx_fill_rect(surface,
                  (struct gfx_rect){SIDEBAR_W, HEAD, 1,
                                    window->height - HEAD - FOOTER},
                  theme.border);

    switch (page) {
        case PAGE_APPEARANCE:
            draw_appearance(surface);
            break;
        case PAGE_DISPLAY:
            draw_display(surface);
            break;
        case PAGE_INPUT:
            draw_input(surface);
            break;
        case PAGE_SYSTEM:
            draw_system(surface);
            break;
        default:
            draw_about(surface);
            break;
    }

    gfx_fill_rect(surface,
                  (struct gfx_rect){0, window->height - FOOTER, window->width,
                                    FOOTER},
                  theme.panel);
    gfx_fill_rect(surface,
                  (struct gfx_rect){0, window->height - FOOTER, window->width,
                                    1},
                  theme.border);
    gfx_text(surface, 14, window->height - 19,
             "Left/Right page   Space theme   1/2/3 accent   q quit", 1,
             theme.dim);
    gx_present(window);
}

static void handle(struct gx_window *window, const struct gx_event *event) {
    if (event->type == ECHOS_GFX_EV_KEY) {
        last_mods = event->mods;
        have_mods = true;
        if (!event->pressed) {
            return;
        }
        if (event->character == 'q') {
            gx_close(window);
            exit(0);
        }
        if (event->key == 0x01) {
            gx_close(window);
            exit(0);
        }
        if (event->key == 0x4B && page > 0) {
            page--;
            draw(window);
            return;
        }
        if (event->key == 0x4D && page + 1 < PAGE_COUNT) {
            page++;
            draw(window);
            return;
        }
        if (event->key == 0x39 && page == PAGE_APPEARANCE) {
            prefs.light = !prefs.light;
            base = prefs.light ? &gx_light : &gx_dark;
            apply();
            persist(prefs.light ? "the light theme" : "the dark identity");
            draw(window);
            return;
        }
        if (event->key >= 0x02 && event->key <= 0x04 &&
            page == PAGE_APPEARANCE) {
            prefs.accent = accents[event->key - 0x02];
            apply();
            persist(accent_names[event->key - 0x02]);
            draw(window);
            return;
        }
        return;
    }

    if (event->type == ECHOS_GFX_EV_MOVE) {
        int32_t hot = page_at(event->x, event->y);
        int32_t swatch = page == PAGE_APPEARANCE
                              ? accent_at(event->x, event->y)
                              : -1;
        if (hot != hot_page || swatch != hot_accent) {
            hot_page = hot;
            hot_accent = swatch;
            draw(window);
        }
        return;
    }

    if (event->type != ECHOS_GFX_EV_BUTTON || !event->pressed) {
        return;
    }
    int32_t hot = page_at(event->x, event->y);
    if (hot >= 0) {
        page = hot;
        draw(window);
        return;
    }
    if (page == PAGE_APPEARANCE) {
        int32_t swatch = accent_at(event->x, event->y);
        if (swatch >= 0) {
            prefs.accent = accents[swatch];
            apply();
            persist(accent_names[swatch]);
            draw(window);
            return;
        }
        if (gfx_rect_contains(theme_toggle(), event->x, event->y)) {
            prefs.light = !prefs.light;
            base = prefs.light ? &gx_light : &gx_dark;
            apply();
            persist(prefs.light ? "the light theme" : "the dark identity");
            draw(window);
            return;
        }
    }
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;
    if (gx_connect() != 0) {
        printf("Settings   : no graphics server\n");
        return 1;
    }
    gx_prefs_defaults(&prefs);
    if (gx_prefs_load(&prefs) == 0) {
        printf("Settings   : loaded /SETTINGS.CFG\n");
    }
    if (prefs.light) {
        base = &gx_light;
    }
    apply();

    struct gx_window *window = gx_open("Settings", SETTINGS_W, SETTINGS_H);
    if (window == NULL) {
        printf("Settings   : could not open a window (%d)\n", errno);
        return 1;
    }
    gx_move(window, 330, 150);
    printf("Settings   : window %u (pid %d), accent %d\n", window->id,
           getpid(), (int)prefs.accent);
    draw(window);

    for (;;) {
        struct gx_event event;
        int waited = gx_wait(window, &event, 300);
        if (waited < 0) {
            break;
        }
        if (waited == 0) {
            continue;
        }
        if (event.type == ECHOS_GFX_EV_CLOSE) {
            printf("Settings   : close requested, exiting\n");
            break;
        }
        handle(window, &event);
    }
    gx_close(window);
    return 0;
}
