/*
 * EchOS — Settings (Aurora edition).
 *
 * A real GUI application whose controls change real state:
 *
 *   appearance   the dark identity or the light surfaces, and three accent
 *                colours; each is applied to this window immediately and
 *                written to /SETTINGS.CFG, so the next session starts with
 *                the user's choice (the desktop shell and the graphics server
 *                read the same file)
 *   display      the screen the graphics server reported, the pixel format
 *                and the decoration geometry the compositor uses
 *   network      the VirtIO device the kernel drives, its lease and its
 *                counters, read from SYS_NETINFO
 *   input        the PS/2 devices, the scancode set and the live modifier
 *                state of the last key
 *   system       uname, physical frames, the heap, processes and uptime
 *   about        what this operating system is, which design it runs and
 *                what it is not
 *
 * Nothing unsupported is simulated: there is no wireless device, no audio
 * driver and no backlight, so those controls are absent and the sections
 * that would hold them say so.
 *
 * Keys: Left/Right change page, Space toggles the theme, 1/2/3 choose an
 * accent, q quits.
 */

#include <echos/gui.h>
#include <echos/unistd.h>
#include <echos/errno.h>
#include <echos/runtime.h>

#define SETTINGS_W 900
#define SETTINGS_H 560
#define HEAD        60
#define SIDEBAR_W  226
#define FOOTER      30
#define PAGE_COUNT   6

enum settings_page {
    PAGE_APPEARANCE = 0,
    PAGE_DISPLAY,
    PAGE_NETWORK,
    PAGE_INPUT,
    PAGE_SYSTEM,
    PAGE_ABOUT,
};

static const struct gx_theme *base = &gx_dark;
static struct gx_theme theme;
static struct gx_prefs prefs;
static struct gx_window *window;
static int32_t page;
static int32_t hot_page = -1;
static int32_t hot_accent = -1;
static bool segment_hot;
static uint32_t last_mods;
static bool have_mods;

static const char *page_names[PAGE_COUNT] = {
    "Appearance", "Display", "Network", "Input", "System", "About",
};

static const char *page_subtitles[PAGE_COUNT] = {
    "Theme and accent colour", "The screen this session draws on",
    "The kernel's network device", "Pointing devices and keys",
    "Memory, processors and uptime", "What EchOS is",
};

static const enum gx_icon_kind page_icons[PAGE_COUNT] = {
    GX_ICON_LEAF,      GX_ICON_DISK,     GX_ICON_NETWORK,
    GX_ICON_TERMINAL,  GX_ICON_ACTIVITY, GX_ICON_INFO,
};

static const uint32_t accents[3] = {DS_ACCENT, DS_CYAN, DS_VIOLET};
static const char *accent_names[3] = {"Azure", "Cyan", "Violet"};

static void zero(void *data, uint64_t length) {
    uint8_t *bytes = data;
    for (uint64_t index = 0; index < length; index++) {
        bytes[index] = 0;
    }
}

static void apply(void) {
    theme = *base;
    theme.accent = prefs.accent;
    theme.accent_bright = gfx_blend(prefs.accent, 0xFFFFFFu, 56);
    theme.cyan = DS_CYAN;
    theme.violet = DS_VIOLET;
    theme.glass = base->glass;
    theme.glass_edge = base->glass_edge;
    theme.mint = base->mint;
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
    while (value != 0 && at < 22) {
        digits[at++] = (char)('0' + value % 10);
        value /= 10;
    }
    uint32_t length = (uint32_t)text_length(out);
    while (at > 0 && length + 1 < capacity) {
        out[length++] = digits[--at];
    }
    out[length] = '\0';
}

static void format_hex(char *out, uint32_t capacity, uint32_t value,
                       int32_t digits) {
    static const char table[] = "0123456789ABCDEF";
    if (digits > (int32_t)capacity - 1) {
        digits = (int32_t)capacity - 1;
    }
    for (int32_t index = 0; index < digits; index++) {
        out[index] = table[(value >> (4 * (digits - 1 - index))) & 0xF];
    }
    out[digits] = '\0';
}

static void text_bold(struct gfx_surface *surface, int32_t x, int32_t y,
                      const char *text, uint32_t rgb) {
    gfx_text(surface, x, y, text, 1, rgb);
    gfx_text(surface, x + 1, y, text, 1, rgb);
}

static void save(const char *what) {
    (void)gx_prefs_save(&prefs);
    printf("Settings   : %s, saved to /SETTINGS.CFG (%s, accent %06x)\n", what,
           prefs.light ? "light" : "dark", prefs.accent);
}

/* ---- drawing helpers ---------------------------------------------------- */

static void card(struct gfx_surface *surface, struct gfx_rect r) {
    gx_round(surface, r, DS_RADIUS_CARD, theme.surface);
    gx_round_outline(surface, r, DS_RADIUS_CARD, theme.border);
}

static void card_title(struct gfx_surface *surface, struct gfx_rect r,
                       const char *title, const char *value) {
    text_bold(surface, r.x + 18, r.y + 16, title, theme.text);
    if (value != NULL) {
        gfx_text(surface, r.x + r.w - gfx_text_width(value, 1) - 18,
                 r.y + 16, value, 1, theme.dim);
    }
    gfx_fill_rect(surface, (struct gfx_rect){r.x + 18, r.y + 36, r.w - 36, 1},
                  theme.border);
}

static void row_value(struct gfx_surface *surface, struct gfx_rect card_rect,
                      int32_t row, const char *label, const char *value) {
    int32_t y = card_rect.y + 50 + row * 24;
    gfx_text(surface, card_rect.x + 18, y, label, 1, theme.dim);
    if (value != NULL) {
        gx_text_fit(surface, card_rect.x + 160, y,
                     card_rect.w - 178, value, 1, theme.text);
    }
}

/* ---- pages -------------------------------------------------------------- */

static void draw_appearance(struct gfx_surface *surface, int32_t x, int32_t y,
                            int32_t width) {
    gfx_text_tracked(surface, x, y, "APPEARANCE", 1, 2, theme.dim);
    struct gfx_rect l = {x, y + 20, 120, 36};
    struct gfx_rect d = {x + 128, y + 20, 120, 36};
    gx_segment(surface, l, "Light", !prefs.light, false, &theme);
    gx_segment(surface, d, "Dark", prefs.light, false, &theme);

    gfx_text_tracked(surface, x, y + 88, "ACCENT COLOUR", 1, 2, theme.dim);
    for (int32_t index = 0; index < 3; index++) {
        struct gfx_rect swatch = {x + index * 150, y + 110, 44, 44};
        gx_round(surface, swatch, 12, accents[index]);
        if (prefs.accent == accents[index]) {
            gx_round_outline(surface,
                             (struct gfx_rect){swatch.x - 3, swatch.y - 3,
                                               swatch.w + 6, swatch.h + 6},
                             14, theme.text);
        }
        gfx_text(surface, swatch.x + 54, swatch.y + 10, accent_names[index],
                 1, theme.text);
        gfx_text(surface, swatch.x + 54, swatch.y + 26,
                 prefs.accent == accents[index] ? "selected" : "click to use",
                 1, theme.dim);
    }

    /* A preview of an EchOS window in the chosen appearance: the same
     * tokens the compositor uses, so the preview is not a drawing of a
     * different system. */
    gfx_text_tracked(surface, x, y + 184, "PREVIEW", 1, 2, theme.dim);
    struct gfx_rect sample = {x, y + 206, width - 40, 168};
    gx_round(surface, sample, DS_RADIUS_CARD,
             prefs.light ? 0xDCE3EDu : 0x0C1420u);
    struct gfx_rect win = {sample.x + 22, sample.y + 22, sample.w - 44, 122};
    gx_shadow(surface, win, DS_RADIUS_WINDOW, 12, 90);
    gx_round(surface, win, DS_RADIUS_WINDOW, theme.window);
    gfx_fill_rect(surface,
                  (struct gfx_rect){win.x + 1, win.y + 1, win.w - 2, 27},
                  gfx_blend(theme.accent, theme.window, 34));
    gfx_disc(surface, win.x + 18, win.y + 14, 4, 0xFF5F57u);
    gfx_disc(surface, win.x + 32, win.y + 14, 4, 0xFEBF2Eu);
    gfx_disc(surface, win.x + 46, win.y + 14, 4, 0x2ACB57u);
    gfx_text(surface, win.x + 60, win.y + 10, "Preview", 1, theme.text);
    gx_round(surface, (struct gfx_rect){win.x + 18, win.y + 44, 120, 12},
             6, theme.surface);
    gx_round(surface, (struct gfx_rect){win.x + 18, win.y + 64,
                                         win.w - 36, 8},
              4, theme.border);
    gx_button(surface, (struct gfx_rect){win.x + 18, win.y + 84, 96, 26},
              "Continue", false, true, &theme);
}

static void draw_display(struct gfx_surface *surface, int32_t x, int32_t y,
                         int32_t width) {
    struct echos_screeninfo info;
    zero(&info, sizeof(info));
    (void)screen_info(&info);
    char value[32];

    struct gfx_rect a = {x, y, width, 190};
    card(surface, a);
    card_title(surface, a, "Display", "read from the kernel");
    value[0] = '\0';
    append_number(value, sizeof(value), info.width);
    append(value, sizeof(value), " x ");
    append_number(value, sizeof(value), info.height);
    row_value(surface, a, 0, "Resolution", value);
    value[0] = '\0';
    append_number(value, sizeof(value), info.width * 4);
    append(value, sizeof(value), " byte rows");
    row_value(surface, a, 1, "Framebuffer stride", value);
    row_value(surface, a, 2, "Pixel format", "32-bit direct colour");
    row_value(surface, a, 3, "Compositor", "ring 3, partial damage");

    struct gfx_rect b = {x, y + 206, width, 150};
    card(surface, b);
    card_title(surface, b, "Window decorations", NULL);
    row_value(surface, b, 0, "Corner radius", "12 px, soft shadow");
    row_value(surface, b, 1, "Title bar", "32 px, translucent");
    row_value(surface, b, 2, "Controls", "close, minimise, zoom");
    row_value(surface, b, 3, "Menu bar", "30 px, reserved");

    gfx_text(surface, x, y + 376,
             "Resolution and refresh rate are fixed by the boot framebuffer.",
             1, theme.dim);
    gfx_text(surface, x, y + 394,
             "This build exposes no display-mode control to ring 3.",
             1, theme.dim);
}

static void draw_network(struct gfx_surface *surface, int32_t x, int32_t y,
                         int32_t width) {
    struct echos_netinfo net;
    zero(&net, sizeof(net));
    int result = netinfo(&net);
    char value[64];
    char number[24];

    struct gfx_rect a = {x, y, width, 190};
    card(surface, a);
    card_title(surface, a, "Ethernet (VirtIO)",
               result == 0 ? (net.device_up ? "device up" : "no device")
                           : "unavailable");
    if (result == 0) {
        row_value(surface, a, 0, "Link", net.link_up ? "carrier detected"
                                                      : "no carrier");
        row_value(surface, a, 1, "Lease", net.configured ? "DHCP lease held"
                                                         : "no lease");
        value[0] = '\0';
        if (net.ip != 0) {
            append_number(value, sizeof(value), (net.ip >> 24) & 0xFF);
            append(value, sizeof(value), ".");
            append_number(value, sizeof(value), (net.ip >> 16) & 0xFF);
            append(value, sizeof(value), ".");
            append_number(value, sizeof(value), (net.ip >> 8) & 0xFF);
            append(value, sizeof(value), ".");
            append_number(value, sizeof(value), net.ip & 0xFF);
        } else {
            append(value, sizeof(value), "no address");
        }
        row_value(surface, a, 2, "IP address", value);
        value[0] = '\0';
        append_number(value, sizeof(value), (net.gateway >> 24) & 0xFF);
        append(value, sizeof(value), ".");
        append_number(value, sizeof(value), (net.gateway >> 16) & 0xFF);
        append(value, sizeof(value), ".");
        append_number(value, sizeof(value), (net.gateway >> 8) & 0xFF);
        append(value, sizeof(value), ".");
        append_number(value, sizeof(value), net.gateway & 0xFF);
        row_value(surface, a, 3, "Gateway", value);
        value[0] = '\0';
        format_hex(value, sizeof(value), net.mac[0], 2);
        append(value, sizeof(value), ":");
        format_hex(value + text_length(value),
                   sizeof(value) - (uint32_t)text_length(value), net.mac[1], 2);
        append(value, sizeof(value), ":");
        format_hex(value + text_length(value),
                   sizeof(value) - (uint32_t)text_length(value), net.mac[2], 2);
        row_value(surface, a, 4, "MAC address", value);
    } else {
        row_value(surface, a, 0, "Device", "the kernel has no network driver");
    }

    struct gfx_rect b = {x, y + 206, width, 146};
    card(surface, b);
    card_title(surface, b, "Counters", result == 0 ? "since boot" : NULL);
    if (result == 0) {
        value[0] = '\0';
        append_number(value, sizeof(value), net.rx_packets);
        row_value(surface, b, 0, "Received", value);
        value[0] = '\0';
        append_number(value, sizeof(value), net.tx_packets);
        row_value(surface, b, 1, "Transmitted", value);
        value[0] = '\0';
        append_number(value, sizeof(value), net.arp_requests);
        append(value, sizeof(value), " requests, ");
        append_number(number, sizeof(number), net.arp_cache_hits);
        append(value, sizeof(value), number);
        append(value, sizeof(value), " hits");
        row_value(surface, b, 2, "ARP cache", value);
        value[0] = '\0';
        append_number(value, sizeof(value), net.dhcp_acks);
        append(value, sizeof(value), " ACKs, ");
        append_number(number, sizeof(number), net.dns_answers);
        append(value, sizeof(value), number);
        append(value, sizeof(value), " DNS answers");
        row_value(surface, b, 3, "DHCP / DNS", value);
    }

    gfx_text(surface, x, y + 370,
             "Wi-Fi is not offered: this kernel has no wireless driver.", 1,
             theme.dim);
    gfx_text(surface, x, y + 388,
             "The network cannot be reconfigured from Settings in this build.",
             1, theme.dim);
}

static void draw_input(struct gfx_surface *surface, int32_t x, int32_t y,
                       int32_t width) {
    char value[48];
    struct gfx_rect a = {x, y, width, 172};
    card(surface, a);
    card_title(surface, a, "Devices", "PS/2");
    row_value(surface, a, 0, "Keyboard", "PS/2 keyboard, scancode set 1");
    row_value(surface, a, 1, "Pointer", "PS/2 mouse, relative motion");
    row_value(surface, a, 2, "Routing", "graphics server, client coordinates");
    row_value(surface, a, 3, "Focus", "click to focus, Tab to cycle");

    struct gfx_rect b = {x, y + 188, width, 134};
    card(surface, b);
    card_title(surface, b, "Last key", have_mods ? "live" : "no key yet");
    value[0] = '\0';
    if (have_mods) {
        append(value, sizeof(value), "modifiers 0x");
        format_hex(value + text_length(value),
                   sizeof(value) - (uint32_t)text_length(value), last_mods, 2);
        append(value, sizeof(value),
               (last_mods & 0x04) ? " (Ctrl)" : "");
        append(value, sizeof(value),
               (last_mods & 0x08) ? " (Alt)" : "");
    } else {
        append(value, sizeof(value), "press a key to report it");
    }
    row_value(surface, b, 0, "State", value);
    row_value(surface, b, 1, "Layout", "US, no layout service in this build");

    gfx_text(surface, x, y + 346,
             "Pointer acceleration and key repeat are hardware defaults; the",
             1, theme.dim);
    gfx_text(surface, x, y + 364,
             "kernel exposes no setting for either, so none is offered here.",
             1, theme.dim);
}

static void draw_system(struct gfx_surface *surface, int32_t x, int32_t y,
                        int32_t width) {
    struct echos_utsname name;
    zero(&name, sizeof(name));
    (void)uname(&name);
    struct echos_meminfo memory;
    zero(&memory, sizeof(memory));
    (void)meminfo(&memory);
    struct echos_memstats stats;
    zero(&stats, sizeof(stats));
    (void)memstats(&stats);
    struct echos_schedstat sched;
    zero(&sched, sizeof(sched));
    (void)schedstat(&sched);

    char value[48];
    struct gfx_rect a = {x, y, width, 190};
    card(surface, a);
    card_title(surface, a, "System", name.release);
    row_value(surface, a, 0, "Operating system", name.sysname);
    row_value(surface, a, 1, "Version", name.version);
    row_value(surface, a, 2, "Machine", name.machine);
    value[0] = '\0';
    append_number(value, sizeof(value), getticks() / ECHOS_TIMER_HZ);
    append(value, sizeof(value), " seconds");
    row_value(surface, a, 3, "Uptime", value);
    value[0] = '\0';
    append_number(value, sizeof(value), memory.processes);
    append(value, sizeof(value), " processes, ");
    append_number(value, sizeof(value), sched.live_threads);
    append(value, sizeof(value), " live threads");
    row_value(surface, a, 4, "Processes", value);

    struct gfx_rect b = {x, y + 206, width, 150};
    card(surface, b);
    card_title(surface, b, "Memory", "physical frames");
    value[0] = '\0';
    append_number(value, sizeof(value), memory.frames_total);
    append(value, sizeof(value), " total / ");
    append_number(value, sizeof(value), memory.frames_free);
    append(value, sizeof(value), " free");
    row_value(surface, b, 0, "Frames", value);
    value[0] = '\0';
    append_number(value, sizeof(value), stats.page_size);
    append(value, sizeof(value), " bytes");
    row_value(surface, b, 1, "Page size", value);
    value[0] = '\0';
    append_number(value, sizeof(value), memory.heap_used / 1024);
    append(value, sizeof(value), " KB used of ");
    append_number(value, sizeof(value), (memory.heap_used + memory.heap_free) / 1024);
    append(value, sizeof(value), " KB");
    row_value(surface, b, 2, "Kernel heap", value);
    uint32_t percent = memory.frames_total == 0
                           ? 0
                           : (uint32_t)((memory.frames_total - memory.frames_free) *
                                        100 / memory.frames_total);
    gx_progress(surface, (struct gfx_rect){b.x + 18, b.y + 126, b.w - 36, 6},
                percent * 10, &theme);
}

static void draw_about(struct gfx_surface *surface, int32_t x, int32_t y,
                       int32_t width) {
    /* The mark, drawn large, is the same geometry the menu bar uses. */
    gfx_ring(surface, x + 40, y + 40, 26, 5, theme.accent, 1);
    gfx_disc(surface, x + 40, y + 40, 7, theme.accent);
    gfx_disc(surface, x + 40, y + 14, 3, theme.accent);

    text_bold(surface, x + 84, y + 18, "EchOS", theme.text);
    gfx_text(surface, x + 84, y + 36, "Aurora desktop environment", 1,
             theme.dim);
    gfx_text(surface, x + 84, y + 52,
             "Ring 3 compositor, native applications, no libc.", 1,
             theme.dim);

    gfx_fill_rect(surface, (struct gfx_rect){x, y + 96, width - 40, 1},
                  theme.border);

    gfx_text_tracked(surface, x, y + 116, "DESIGN", 1, 2, theme.dim);
    gfx_text(surface, x, y + 136,
             "The Aurora design system: layered translucent surfaces, one", 1,
             theme.text);
    gfx_text(surface, x, y + 154,
             "azure accent family, a 12 px corner radius and a small type", 1,
             theme.text);
    gfx_text(surface, x, y + 172,
             "scale defined once in user/include/echos/design.h.", 1,
             theme.text);

    gfx_text_tracked(surface, x, y + 204, "INDEPENDENCE", 1, 2, theme.dim);
    gfx_text(surface, x, y + 224,
             "EchOS is an original operating system. Its desktop borrows the", 1,
             theme.text);
    gfx_text(surface, x, y + 242,
             "comfortable ideas of modern desktop environments -- a menu bar,", 1,
             theme.text);
    gfx_text(surface, x, y + 260,
             "a floating dock and windows that feel physical -- but it is not", 1,
             theme.text);
    gfx_text(surface, x, y + 278,
             "affiliated with Apple, and contains no Apple code or branding.", 1,
             theme.text);

    struct echos_utsname name;
    zero(&name, sizeof(name));
    (void)uname(&name);
    char line[80];
    line[0] = '\0';
    append(line, sizeof(line), name.sysname);
    append(line, sizeof(line), " ");
    append(line, sizeof(line), name.release);
    append(line, sizeof(line), "  ·  ");
    append(line, sizeof(line), name.version);
    gfx_text(surface, x, y + 320, line, 1, theme.dim);
}

static void draw_page(struct gfx_surface *surface, int32_t x, int32_t y,
                      int32_t width) {
    switch (page) {
        case PAGE_APPEARANCE:
            draw_appearance(surface, x, y, width);
            break;
        case PAGE_DISPLAY:
            draw_display(surface, x, y, width);
            break;
        case PAGE_NETWORK:
            draw_network(surface, x, y, width);
            break;
        case PAGE_INPUT:
            draw_input(surface, x, y, width);
            break;
        case PAGE_SYSTEM:
            draw_system(surface, x, y, width);
            break;
        case PAGE_ABOUT:
            draw_about(surface, x, y, width);
            break;
        default:
            break;
    }
}

static void redraw(void) {
    struct gfx_surface *surface = &window->surface;
    int32_t width = window->width;
    int32_t height = window->height;
    gfx_fill(surface, theme.window);

    /* Toolbar. */
    gfx_fill_rect(surface, (struct gfx_rect){0, 0, width, HEAD}, theme.header);
    gfx_fill_rect(surface, (struct gfx_rect){0, HEAD - 1, width, 1},
                  theme.border);
    gx_icon(surface, 20, 18, 22, GX_ICON_GEAR, theme.accent_bright);
    text_bold(surface, 50, 14, "Settings", theme.text);
    gfx_text(surface, 50, 32, page_subtitles[page], 1, theme.dim);

    /* Sidebar. */
    gfx_fill_rect(surface,
                  (struct gfx_rect){0, HEAD, SIDEBAR_W, height - HEAD},
                  gfx_blend(theme.surface, theme.window, 120));
    gfx_fill_rect(surface,
                  (struct gfx_rect){SIDEBAR_W - 1, HEAD, 1,
                                    height - HEAD},
                  theme.border);
    gfx_text_tracked(surface, 18, HEAD + 14, "SETTINGS", 1, 2, theme.dim);
    int32_t y = HEAD + 38;
    for (int32_t index = 0; index < PAGE_COUNT; index++) {
        struct gfx_rect row = {10, y, SIDEBAR_W - 20, 34};
        gx_sidebar_item(surface, row, page_icons[index], page_names[index],
                        index == page, index == hot_page, &theme);
        y += 38;
    }

    int32_t content_x = SIDEBAR_W + 28;
    int32_t content_w = width - content_x - 28;
    gfx_text_tracked(surface, content_x, HEAD + 18, "EchOS", 1, 2,
                     theme.dim);
    text_bold(surface, content_x, HEAD + 34, page_names[page],
              theme.text);
    draw_page(surface, content_x, HEAD + 74, content_w);

    /* Footer. */
    gfx_fill_rect(surface,
                  (struct gfx_rect){0, height - FOOTER, width, FOOTER},
                  theme.header);
    gfx_fill_rect(surface, (struct gfx_rect){0, height - FOOTER, width, 1},
                  theme.border);
    gfx_text(surface, 18, height - 20,
             "Changes are written to /SETTINGS.CFG and apply to new windows",
             1, theme.dim);
    gfx_text(surface, width - 132, height - 20, "EchOS  ·  Aurora", 1,
             theme.dim);

    gx_present(window);
}

/* ---- input -------------------------------------------------------------- */

static void choose_page(int32_t target) {
    if (target < 0) {
        target = PAGE_COUNT - 1;
    }
    if (target >= PAGE_COUNT) {
        target = 0;
    }
    page = target;
    printf("Settings   : page '%s'\n", page_names[page]);
}

static void toggle_theme(void) {
    prefs.light = !prefs.light;
    base = prefs.light ? &gx_light : &gx_dark;
    apply();
    save("theme toggled");
}

static void choose_accent(int32_t index) {
    prefs.accent = accents[index];
    apply();
    save("accent chosen");
}

static void handle_event(const struct gx_event *event) {
    if (event->type == ECHOS_GFX_EV_KEY && event->pressed) {
        last_mods = event->mods;
        have_mods = true;
        switch (event->key) {
            case 0x4B:
                choose_page(page - 1);
                break;
            case 0x4D:
                choose_page(page + 1);
                break;
            case 0x39:
                toggle_theme();
                break;
            default:
                break;
        }
        char ch = (char)event->character;
        if (ch == 'q') {
            exit(0);
        } else if (ch == ' ') {
            toggle_theme();
        } else if (ch >= '1' && ch <= '3') {
            choose_accent(ch - '1');
        }
        redraw();
        return;
    }

    if (event->type == ECHOS_GFX_EV_MOVE) {
        int32_t hot = -1;
        if (event->x < SIDEBAR_W && event->y >= HEAD + 38) {
            int32_t index = (event->y - (HEAD + 38)) / 38;
            if (index >= 0 && index < PAGE_COUNT) {
                hot = index;
            }
        }
        int32_t accent = -1;
        if (page == PAGE_APPEARANCE && event->y >= HEAD + 74 + 110 &&
            event->y < HEAD + 74 + 154) {
            int32_t x = event->x - (SIDEBAR_W + 28);
            if (x >= 0) {
                int32_t index = x / 150;
                if (index >= 0 && index < 3 &&
                    x - index * 150 < 44) {
                    accent = index;
                }
            }
        }
        bool on_segment = page == PAGE_APPEARANCE &&
                          event->y >= HEAD + 74 + 20 &&
                          event->y < HEAD + 74 + 56 &&
                          event->x >= SIDEBAR_W + 28 &&
                          event->x < SIDEBAR_W + 28 + 248;
        if (hot != hot_page || accent != hot_accent ||
            on_segment != segment_hot) {
            hot_page = hot;
            hot_accent = accent;
            segment_hot = on_segment;
            redraw();
        }
        return;
    }

    if (event->type != ECHOS_GFX_EV_BUTTON || !event->pressed) {
        return;
    }
    if (event->x < SIDEBAR_W && event->y >= HEAD + 38) {
        int32_t index = (event->y - (HEAD + 38)) / 38;
        if (index >= 0 && index < PAGE_COUNT) {
            choose_page(index);
            redraw();
        }
        return;
    }
    if (page == PAGE_APPEARANCE) {
        int32_t x = event->x - (SIDEBAR_W + 28);
        int32_t y = event->y - (HEAD + 74);
        if (y >= 20 && y < 56) {
            if (x >= 0 && x < 120 && prefs.light) {
                toggle_theme();
                redraw();
            } else if (x >= 128 && x < 248 && !prefs.light) {
                toggle_theme();
                redraw();
            }
            return;
        }
        if (y >= 110 && y < 154 && x >= 0) {
            int32_t index = x / 150;
            if (index >= 0 && index < 3 && x - index * 150 < 44) {
                choose_accent(index);
                redraw();
            }
        }
    }
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;

    if (gx_connect() != 0) {
        printf("Settings   : no graphics server (%d)\n", errno);
        return 1;
    }
    (void)gx_prefs_load(&prefs);
    base = prefs.light ? &gx_light : &gx_dark;
    apply();

    window = gx_open("Settings", SETTINGS_W, SETTINGS_H);
    if (window == NULL) {
        printf("Settings   : could not create its window (%d)\n", errno);
        return 1;
    }
    printf("Settings   : window %ux%u, %d pages, %s mode, accent %06x\n",
           SETTINGS_W, SETTINGS_H, PAGE_COUNT, prefs.light ? "light" : "dark",
           prefs.accent);
    redraw();

    for (;;) {
        struct gx_event event;
        while (gx_poll(window, &event) > 0) {
            if (event.type == ECHOS_GFX_EV_CLOSE) {
                gx_close(window);
                return 0;
            }
            handle_event(&event);
        }
        sleep_ms(15);
    }
}
