# EchOS GUI toolkit and application development

`user/include/echos/gui.h` and `user/lib/gui.c` are the client side of the
window system. They are ordinary ring 3 code linked into each application, and
they talk to `GFXSERVER.ELF` through the `ECHOS_GFX_*` messages and a shared
surface. `user/include/echos/gfx.h` and `user/lib/surface.c` are the
rasterisers the client uses on its own surface (the same primitives the server
uses for the screen, plus the ones the Milestone 19 kernel engine used).

## Connecting and opening a window

```c
int gx_connect(void);                       /* HELLO / HELLO_ACK */
struct gx_window *gx_open(const char *title, int32_t w, int32_t h);
void gx_present(struct gx_window *window);   /* publish a damaged frame  */
void gx_close(struct gx_window *window);     /* DESTROY + PING wait    */
```

`gx_open()` sends `CREATE` and returns a `struct gx_window` whose `surface`
wraps the shared shm object the server created. Writing to
`window->surface` writes into the server's memory; `gx_present()` tells the
server that the region it marked with `gfx_set_clip()` or the whole surface
changed. A client may have at most **8** windows (`GX_MAX_WINDOWS`); a ninth
`gx_open()` returns `NULL`.

The client library never maps the screen, never sees another client's surface,
and never receives input that is not addressed to one of its windows.

## Events

```c
int gx_poll(struct gx_window *window, struct gx_event *event); /* 0 -> none */
int gx_wait(struct gx_window *window, struct gx_event *event, int32_t ms);
```

Every application runs one loop:

```c
gx_connect();
struct gx_window *window = gx_open("Example", 320, 200);
if (window == NULL) {
    return 1;
}
for (;;) {
    draw(window);
    gx_present(window);
    struct gx_event event;
    while (gx_poll(window, &event) > 0) {
        switch (event.type) {
            case GX_EVENT_CLOSE: gx_close(window); return 0;
            case GX_EVENT_KEY:   if (event.key == 'q') ... break;
        }
    }
    sleep(1);
}
```

`GX_EVENT_KEY`, `_MOVE`, `_BUTTON`, `_WHEEL`, `_FOCUS`, `_BLUR` and
`_CLOSE` are delivered in FIFO order through a 16-entry inbox (`GX_INBOX`); a
client that falls behind loses the newest events rather than blocking the
server. Mouse events carry **client** coordinates, never screen coordinates,
and a key event carries the pressed state, so a press and a release are not
confused.

## Widgets and theme

`gui.h` also draws widgets on the client's own surface, so a program looks
like a Windows-3.1-era application without a widget server:

| Function | Widget |
| --- | --- |
| `gx_panel` | sunken panel with a border and a gradient |
| `gx_heading` | title text |
| `gx_label`, `gx_label_right` | left and right aligned text |
| `gx_button` | push button with a dark rim |
| `gx_row` | list row, highlighted when `selected` |
| `gx_checkbox` | 16x16 box with a tick |
| `gx_progress` | bar with a filled portion |
| `gx_scrollbar` | track and thumb |
| `gx_tab` | tab strip item |
| `gx_separator` | horizontal rule |

`struct gx_theme` carries the colours (`back`, `face`, `light`, `shadow`,
`text`, `title`, accent colours) so three applications look coherent while
still being separate processes.

## A complete application

`user/bin/monitor.c` is the smallest complete example (about 130 lines):

1. `gx_connect()` and `gx_open("System Monitor", 460, 300)`;
2. it draws the `System Monitor` heading, a table of the kernel counters it
   reads through `sysinfo`, and the process list from `process_list`;
3. it polls every iteration for `q` (quit), `Tab` (next window) and `CLOSE`;
4. it exits through `gx_close()`, which sends `DESTROY` and waits for the
   server to forget the window before returning.

The other two applications are:

- `user/bin/files.c`: reads the root directory through `opendir`/`readdir`,
  scrolls with Up/Down, draws files and directories with different colours,
  and quits with `q` (it is the proof that a GUI program is still a program
  that reads a real filesystem);
- `user/bin/settings.c`: a theme picker that reads and writes
  `/SETTINGS.CFG`, with a checkbox (Enter/Space toggles), Up/Down moves the
  selection and left/right changes the value; the file is written when the
  value changes, so the change is real and survives a restart of the program.

All three draw into their own surface and present damaged rectangles. The
server composes them, draws their title bars and close boxes, and routes
input to the focused one: the test moves the focus through two windows and
injects `a` into the monitor.

## Rules an application must keep

- one `gx_connect()`, then one process per window is allowed: the server's
  `CREATE` limit is 16 windows, the client's is 8;
- a window is **not** a place for a copy of the desktop: an application
  draws only its own client area, and the server draws the frame;
- `sleep()` between draws lets other processes run; a busy loop that never
  yields still receives input (the server is a different process), but a
  redraw storm wastes the screen;
- an application never depends on a file system write to show state, except
  where it deliberately persists (Settings writes `/SETTINGS.CFG`).

## Limits and what does not exist

- no text input field, no scrollbars with a working thumb drag, no menus, no
  dialogs: widgets are drawn and a program handles keys itself;
- no clipboard, no drag and drop, no unicode: glyphs are 8x8 Latin-1;
- no toolkit for a terminal emulator or a browser: `TUI` is a separate
  text-mode layer, not a graphics client;
- no GPU acceleration and no vsync.
