/* EchOS — multi-window stress test (Project AURORA III). */

#include <echos/gui.h>
#include <echos/unistd.h>
#include <echos/errno.h>
#include <echos/runtime.h>

#define WIN_W 320
#define WIN_H 200

static struct gx_window *windows[8];
static int window_count;

static void draw_window(struct gx_window *window, int index) {
    struct gfx_surface *surface = &window->surface;
    gfx_fill(surface, 0x1A2333u);
    gfx_fill_rect(surface, (struct gfx_rect){0, 0, window->width, 24}, 0x23304Au);
    char buf[8];
    buf[0] = 'W'; buf[1] = 'i'; buf[2] = 'n'; buf[3] = ' ';
    buf[4] = (char)('0' + (index % 10));
    buf[5] = '\0';
    gfx_text(surface, 8, 8, buf, 1, 0xE6ECF5u);
    for (int row = 0; row < 8; row++) {
        for (int col = 0; col < 4; col++) {
            int x = 8 + col * 72;
            int y = 28 + row * 16;
            gfx_text(surface, x, y, "EchOS Aurora", 1, 0x9AA6B8u);
        }
    }
    gfx_fill_rect_alpha(surface, (struct gfx_rect){8, 160, WIN_W - 16, 24},
                        0x5B8CFFu, 90);
    gx_present(window);
}

int main(int argc, char **argv, char **envp) {
    (void)argc; (void)argv; (void)envp;
    if (gx_connect() != 0) {
        printf("StressTest : no graphics server\n");
        return 1;
    }
    int requested = 4;
    if (argc > 1 && argv[1][0] >= '1' && argv[1][0] <= '8') {
        requested = argv[1][0] - '0';
    }
    if (requested > 8) requested = 8;

    /*
     * "settle" is the test mode: the windows are laid out in a grid so each
     * one is fully visible, drawn once, and then left alone until input
     * arrives. A screendump of a continuously repainting screen can catch
     * the compositor between erasing and repainting a region; a settled,
     * non-overlapping layout lets a test compare every window's real pixels.
     */
    int settle = argc > 2 && argv[2] != NULL && argv[2][0] == 's' &&
                 argv[2][1] == 'e' && argv[2][2] == 't';
    for (int i = 0; i < requested; i++) {
        struct gx_window *w = gx_open("Stress", WIN_W, WIN_H);
        if (w == NULL) {
            printf("StressTest : could not open window %d\n", i);
            break;
        }
        if (settle) {
            gx_move(w, 60 + (i % 2) * 400, 120 + (i / 2) * 300);
        } else {
            gx_move(w, 120 + i * 30, 80 + i * 24);
        }
        windows[window_count++] = w;
        draw_window(w, i);
        printf("StressTest : window %u opened\n", w->id);
    }
    printf("StressTest : %d windows open\n", window_count);

    int dirty = 0;

    uint64_t last = getticks();
    for (;;) {
        struct gx_event event;
        int any_closed = 0;
        for (int i = 0; i < window_count; i++) {
            if (windows[i] == NULL) continue;
            int waited = gx_wait(windows[i], &event, 0);
            if (waited == 1 && event.type == ECHOS_GFX_EV_CLOSE) {
                gx_close(windows[i]);
                windows[i] = NULL;
                any_closed = 1;
            }
        }
        if (any_closed) {
            int remaining = 0;
            for (int i = 0; i < window_count; i++) if (windows[i]) remaining++;
            if (remaining == 0) break;
            dirty = 1;
        }
        uint64_t now = getticks();
        if (settle) {
            if (dirty) {
                dirty = 0;
                for (int i = 0; i < window_count; i++) {
                    if (windows[i]) draw_window(windows[i], i);
                }
            }
        } else if (now - last >= 5) {
            last = now;
            for (int i = 0; i < window_count; i++) {
                if (windows[i]) draw_window(windows[i], i);
            }
        }
        struct echos_timespec ts = {0, 20000000LL};
        nanosleep(&ts);
    }

    for (int i = 0; i < window_count; i++) {
        if (windows[i]) gx_close(windows[i]);
    }
}
