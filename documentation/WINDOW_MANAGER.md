# EchOS window management policy

The window manager is not a separate process: it is the policy half of
`GFXSERVER.ELF`, because the server already owns the screen, the z-order and
the input. The policy is deliberately small:

```text
place       cascade at 64 + id*32, 96 + id*28, then clamp inside the screen
stack       every client's window; the desktop shell's panel stays on top
focus       newest raised window; clicks raise, keys go to the focus
decorate    title bar 24 px, close box 16 px, maximise box 16 px
resize      clamp so at least 80x60 stays on screen
hide        `ECHOS_GFX_VISIBLE false` keeps the window, the task button
            remains in the panel, and there is no restore path yet
```

## Placement

A new window is placed at `64 + id*32, 96 + id*28` and then clamped so it
stays completely inside the screen (`x` between 0 and `width - w - 6`, and the
same vertically with the panel height). The cascade is the only placement
policy: an application cannot ask for a position, because `gx_open()` sends
only a size. `gx_move()` and `gx_resize()` exist and are clamped the same
way, which is what an application uses for its own layout (the monitor does not
move itself).

## Stacking and focus

`order[]` is the visible stack, bottom to top, and `windows[]` holds every
slot. The desktop shell's windows (the panel at `(0,0) 1280x32`) are created
first and the panel is raised by the shell after every launch, so the "panel
stays drawn when the application appears" check reads the panel's own pixels
in front of the application's window.

- A click raises the window it lands on and focuses it.
- A client cannot raise another client's window: `RAISE` applies to the
  sender's own window, and `ACTIVATE` is only obeyed from the desktop pid.
- The kernel's `EXIT` notification never depends on cooperation: a process
  killed while its window is open loses that window on the next server loop.

## Decorations and the close box

The title bar is part of the server's frame, not the client's surface:

- the title bar is a horizontal gradient with the title text (`gx_label`) and
  `pid <n>` on the right;
- the close box is 16x16 px, 6 px from the right edge of the title bar; a
  click posts `ECHOS_GFX_EV_CLOSE` to the owner;
- the maximise box is 16x16 px, 6 px to the left of the close box; a click
  restores the saved rectangle or hides the window by filling the screen;
- the client's own surface is drawn 1:1 below the title bar, clipped to the
  client rectangle.

`gx_close()` sends `DESTROY`, and the client exits; if the client exits
without closing, the kernel notification removes the window. The test drives
both paths: the close box (`window 3 close requested`) and a force quit from
the taskbar (`force quit 'System Monitor'`, then `client pid 122 exited, 1
window(s) removed`).

## Task buttons

The panel task buttons belong to the desktop shell, not to the server. For
every task (panel, launcher, applications) the shell asks the server for the
task's window (`ACTIVATE`) and draws its own button; a click on a running
application's button raises its window, a right click force quits it. The
launcher itself is a separate window: a click on `Apps` opens it, a second
click hides it, and it is always placed below the panel so it never hides the
`Apps` button.

## Resize and maximise

`CONFIGURE` is clamped: a resize that would leave less than 80x60 visible is
reduced; a move is clamped to the screen. The maximise box fills the screen
minus the panel (the saved `restore` rectangle is restored on a second click).
The monitor is created at 460x300 and is never resized by itself.

## What is not implemented

- **Dragging** a window by its title bar and **resizing** from an edge:
  there is no such input in the protocol (the title bar is the server's).
- **Minimise/restore**: hiding exists (`VISIBLE false`) and the panel keeps
  the task button, but a task button for a hidden window does not restore it.
- **Snap, overview, multiple workspaces, keyboard shortcuts**: not
  implemented, and not pretended to exist.
