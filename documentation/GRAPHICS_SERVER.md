# The EchOS graphics server (GFXSERVER.ELF)

`GFXSERVER.ELF` is the only process that may map the screen. It is an ordinary
ring 3 program: it owns no kernel-only privilege, and every operation it
performs goes through the syscalls any client may use. Its job is the window
system:

- compose every visible window onto the screen together with the desktop
  shell's wallpaper and cursor;
- own the z-order, the focus and the pointer position;
- draw the decorations (title bar, close box, maximise box);
- route input to the right client window;
- remove a crashed client's windows.

## Startup

The desktop shell forks the server with `SYS_GFXSERVER`, which starts
`/BIN/GFXSERVER.ELF` on a kernel-chosen pid. The server then:

1. `gx_connect()` — wait for its `HELLO_ACK` and the screen size.
2. `SYS_SCREENMAP` — map the physical framebuffer (`VMM_FOREIGN` device
   pages, read-only to nothing: the mapping is writable because it is the
   screen).
3. `ECHOS_GFX_ACTIVATE` — tell the kernel which pid the desktop shell is, so
   the first client is allowed to raise the windows it launched.
4. Print `GfxServer  : ready, compositing in ring 3` and send `HELLO_ACK` to
   the shell.

The shell's windows appear in the order they are created, so the server sees
`window 1 'Panel'` and `window 2 'Launcher'` before the first application.

## The protocol loop

The server blocks in `SYS_MSGRECV` and handles one request per iteration:

| Kind | Direction | What the server does |
| --- | --- | --- |
| `HELLO` | client → server | `HELLO_ACK` with the screen size |
| `CREATE` | client → server | a window, a `SYS_SHMCREATE` surface and a `CREATED` reply |
| `PRESENT` | client → server | paint the damaged region and clip to the client rectangle |
| `CONFIGURE` | client → server | clamp move/resize, damage old and new, re-clip |
| `TITLE` | client → server | copy the new title, redraw the title bar |
| `RAISE` | client → server | move the window to the top of the order and focus |
| `VISIBLE` | client → server | show or hide from the stack, damage the frame |
| `DESTROY` | client → server | remove the window and damage its frame |
| `ACTIVATE` | desktop → server | raise the top window owned by the given pid |
| `PING` | client → server | answered, so a client can check the server |
| `ECHOS_GFX_MSG_EXIT` | kernel → server | remove every window owned by the dead pid |

A request that fails validation **changes nothing**: the server prints a
refusal line, keeps the window, and the session keeps drawing. The test drives
window ids that do not exist and requests for windows owned by another pid.

## Composition

The screen is the shared 1280x800 surface the kernel mapped. The server:

1. paints the wallpaper (`paint_wallpaper()`: a vertical gradient) into every
   damaged rectangle before the windows, so a repaint never depends on what
   another process drew under it;
2. for every damaged rectangle: paints the wallpaper under it, then the windows
   in z-order, each clipped to its own frame, then the cursor;
3. presents through the framebuffer mapping.

`add_damage()` grows every region by the decorations and the shadow before
clipping it, so a window that moves leaves no dark outline behind.

Each window is a rectangle of three parts:

```text
title bar   24 px, gradient + title text + close box + maximise box
border       1 px
client      the client's own shared surface, drawn 1:1
shadow       4 px to the right and below, alpha 90 black
```

The decorations are drawn by the server, never by the client: an application
cannot paint over another's title bar, and a client that paints at (0,0) in its
own surface lands at the client origin on screen, not at the title bar.

## Windows and the z-order

`order[]` holds the visible windows bottom to top; `windows[]` holds every
slot. A new window is placed in a cascade (`64 + id*32`, `96 + id*28`), pushed
on top, and focused. Focus is set by the server when a client is created and
by the desktop when it starts an application; input is delivered only to the
focused window (keys) or to the window under the pointer (clicks, wheel).

Close box: 16x16 px, 6 px from the right edge of the title bar. Clicking it
sends `ECHOS_GFX_EV_CLOSE`; the client decides whether to exit, and a client
that exits closes its window. Maximise box: 16x16 px, 6 px from the close box;
clicking it restores the previous rectangle or fills the screen minus the
panel.

If a client never answers, the server does **not** close its window on its
own: a crashed client is cleaned up by the kernel's exit notification, and a
force quit from the desktop is what exercises that path.

## Input routing

The server blocks in `SYS_INPUTWAIT` between iterations: the PS/2 driver wakes
it the moment it queues an event, and client messages wake the same channel,
so it does not poll for input on a timer. `SYS_INPUTPOLL` then drains whatever
is already queued (a burst of mouse packets is handled in one pass):

- **key**: modifier scan codes update `modifiers` (shift, control, alt); other
  scan codes become `ECHOS_GFX_EV_KEY` with the modifier state, delivered to
  the focused window. The event carries the scancode (`0` for a synthetic
  key), the character, and the pressed state, so a client can tell a press
  from a release.
- **click**: left button presses that land on a close box close the window,
  on a maximise box restore/hide it, on a title bar raise it; anything else
  is delivered as `ECHOS_GFX_EV_BUTTON` to the window under the pointer with
  the **client** coordinates. Right clicks are delivered to the client as
  `key == 2` (the taskbar uses this for force quit); they are never treated
  as left clicks.
- **wheel**: `ECHOS_GFX_EV_WHEEL` to the window under the pointer.
- **focus**: a client receives `FOCUS` when it is raised and `BLUR` when it
  loses the focus, so an application can stop drawing a highlighted title.

The pointer position is the server's; clients never see absolute coordinates
and cannot move the cursor.

## Screen ownership

Only the server may call `SYS_SCREENMAP`, and only once. The mapping is a
`VMM_FOREIGN` device mapping, so:

- `fork` copies the mapping into a child and `munmap` never frees the
  firmware's frames;
- the kernel console detaches its own output when the server maps the screen
  (`console_detach_framebuffer()`), so kernel logging can never overwrite a
  composited frame;
- after the mapping, the server's keyboard input comes only from
  `SYS_INPUTWAIT`/`SYS_INPUTPOLL`, which drain the kernel queue in order.

## What the server does not do

- it does not run a second time (a second `SYS_SCREENMAP` is refused);
- it does not restart itself or recover from its own crash;
- it does not animate, double-buffer, or composite with alpha except the
  shadow;
- it does not receive networking, so `NO NET` in the panel and the monitor are
  truthful.
