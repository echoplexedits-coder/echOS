#include <echos/gui.h>
#include <echos/fiber.h>
#include <echos/unistd.h>
#include <echos/runtime.h>

static struct gx_window *window;
extern void render_row(uint32_t *, int, int, int, int);
extern long module_pid(void);
extern long module_unknown(void);
static uint8_t stacks[2][16384];
static int zoom = 1;
static int rows[2];

static void worker(void *arg) {
    int id = (int)(uintptr_t)arg;
    struct gfx_surface *s = &window->surface;
    for (int y = id; y < s->height - 42; y += 2) {
        render_row(s->pixels + y * s->stride, s->width, s->height - 42, y, zoom);
        rows[id]++;
        if (!(rows[id] % 8)) fiber_yield();
    }
}

static void draw(void) {
    struct fiber workers[2];
    gfx_fill(&window->surface, 0x101328);
    for (int i = 0; i < 2; i++) {
        rows[i] = 0;
        fiber_init(&workers[i], stacks[i], sizeof(stacks[i]), worker, (void *)(uintptr_t)i);
    }
    while (!workers[0].done || !workers[1].done) {
        fiber_resume(&workers[0]);
        fiber_resume(&workers[1]);
    }
    gx_text(&window->surface, 18, 420, "Mandelbrot     Click to zoom in     Space to reset", 1, 0xffffff);
    gx_present(window);
    printf("Fractal    : zoom %d, workers rendered %d + %d rows\n", zoom, rows[0], rows[1]);
}

int main(int argc, char **argv, char **envp) {
    (void)argc; (void)argv; (void)envp;
    if (module_pid() != getpid() || module_unknown() != -ECHOS_ENOSYS) {
        printf("Fractal    : symbol or Linux syscall check failed\n");
        return 1;
    }
    printf("Fractal    : Linux getpid, yield and ENOSYS passed\n");
    if (gx_connect() || !(window = gx_open("Fractal", 720, 442))) return 1;
    draw();
    for (;;) {
        struct gx_event e;
        while (gx_poll(window, &e) > 0) {
            if (e.type == ECHOS_GFX_EV_CLOSE) {
                gx_close(window);
                return 0;
            }
            if (e.type == ECHOS_GFX_EV_BUTTON && e.pressed && e.key == 1) {
                zoom = zoom == 1024 ? 1 : zoom * 2;
                draw();
            } else if (e.type == ECHOS_GFX_EV_KEY && e.pressed && e.character == ' ') {
                zoom = 1;
                draw();
            }
        }
        (void)poll(POLL_WINDOW, -1, ECHOS_TIMER_HZ * 5);
    }
}
