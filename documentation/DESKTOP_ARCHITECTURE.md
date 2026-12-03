# The EchOS user-space desktop shell (DESKTOP.ELF)

`DESKTOP.ELF` is the first graphics client and the parent of the session. It
is an ordinary ring 3 program: it forks `GFXSERVER.ELF`, connects to it,
opens its own windows and forks applications with `fork()`/`exec()`. The
kernel knows nothing about a panel or a launcher.

## Startup

1. The session entry (`echos.gfx=1`) starts `/BIN/DESKTOP.ELF`.
2. The shell forks `GFXSERVER.ELF` and waits for its `HELLO_ACK`.
3. It opens the **panel** (1280x32 at `(0,0)`) and the **launcher**
   (280x136 at `(6,60)`), hides the launcher and draws the wallpaper.
4. It prints `Desktop    : user-space shell pid <n> on a 1280x800 screen` and
   starts three tasks.

## Panel, taskbar and launcher

The panel is `gx_panel` with the `Apps` button on the left, the task buttons
in the middle and `NO NET` + the clock on the right.

- **Apps**: a click opens the launcher (`Desktop    : launcher opened`); a
  second click hides it (`Desktop    : launcher closed`). The launcher window
  is below the panel, so the `Apps` button stays clickable.
- **Launcher**: a title bar, close box and three rows:
  `System Monitor`, `Files`, `Settings` (row 0 at `y = 60 + 32 + 6 + 30 + 14`).
  Clicking row `i` forks application `i`.
- **Task buttons**: one per running task (except `Panel` itself). A click on
  a task button raises that window (`Desktop    : launcher click -> 0`); a
  **right** click force quits it (`Desktop    : force quit 'System Monitor'
  pid 122`), which is the path the kernel's exit notification cleans up.
- **Start**: no traditional start menu, the `Apps` button is the menu.

Wallpaper: a vertical gradient behind every window, painted by the graphics
server when it repaints (the shell asks the server for the screen size so it
matches). The cursor is the server's (an arrow, 8x8, drawn last).

## Applications

The shell forks, execs and waits for its children:

```text
fork() -> exec("/BIN/MONITOR.ELF") -> tasks[i].pid
```

Reap: on every 25th loop iteration the shell calls `waitpid(-1, &status,
WNOHANG)`, prints `Desktop    : '<name>' exited, status <n>`, frees the task
slot and raises the panel (so the task button disappears), and if no task
remains the launcher is hidden again.

`echos_status()` distinguishes a normal exit (`status 0`) from a kill
(`18374686479671623689`, the raw signalled status); the shell prints what
the kernel returned, it does not invent a message.

## Input loop

The shell polls its two windows every iteration (`gx_poll`) and sleeps 5 ms.
Clicks are handled by the functions above; the `q` key quits. The task buttons
are hit-tested in task order, the clock is read from `sysinfo`, and the
`NO NET` label is the truth: there is no socket in the graphics session.

## What is not implemented

- **Application supervision**: there is no restart, no service manager, no
  desktop icons and no menu bar (the panel is the whole shell).
- **Minimise/restore** from a task button: a hidden window keeps its button
  and cannot be restored.
- **Multiple desktops, overview, animation**: not implemented.
- **Settings persistence for the desktop itself**: the Settings application
  writes `/SETTINGS.CFG`, but the shell does not read it at start-up.
