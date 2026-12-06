# EchOS user-space graphics architecture (Milestone 20)

Milestone 19 put a graphics engine, a window manager and a desktop shell in the
kernel. Milestone 20 moves every part of that stack that is not hardware policy
out of the kernel and into ring 3:

```text
applications        MONITOR.ELF, FILES.ELF, SETTINGS.ELF (ring 3)
desktop shell       DESKTOP.ELF: wallpaper, panel, launcher, task buttons
graphics server     GFXSERVER.ELF: composition, focus, input routing, cleanup
-------------------- ECHOS_GFX_* messages + shared memory ----------------
kernel              shared-memory objects, message queues, screen mapping,
                    drained PS/2 input
```

The kernel no longer composes a picture, owns a window, or knows what a button
does. It provides four mechanisms:

1. **Shared-memory objects** (`SYS_SHMCREATE`): a zeroed, page-granular frame
   object that is mapped into any process that attaches to it. A `fork` shares
   the mapping; the frames are released when the last process detaches or exits.
2. **Message queues** (`SYS_MSGSEND`, `SYS_MSGRECV`): one bounded queue per
   process of fixed-size `struct echos_msg` entries (sender pid, length, 1000
   bytes of data). Sends are nonblocking and fail with `EBUSY` when the target
   queue is full, so a client that has stopped reading can never make the
   sender wait inside the kernel.
3. **The screen mapping** (`SYS_SCREENINFO`, `SYS_SCREENMAP`): the physical
   framebuffer is handed to exactly one process, the graphics server, as a
   `VMM_FOREIGN` device mapping. It is never a heap frame, so `fork` copies
   the mapping, `munmap` and process teardown can never return firmware
   memory to the allocator.
4. **Drained input** (`SYS_INPUTPOLL`): the kernel records PS/2 events into a
   bounded queue and hands them out on request; no IRQ handler calls into user
   space.

The old kernel-space desktop is **not removed**: it stays as boot entry 6, the
recovery console, and is still documented in
[GRAPHICS_DESKTOP.md](GRAPHICS_DESKTOP.md). The new session is entry 7
(`echos.gfx=1`), and it is the session the tests exercise.

## Why the split is real

The kernel side of Milestone 20 is only the four mechanisms above; everything
else is ordinary ring 3 code that goes through the same system calls any
program may use:

| Source | Lines | What it is |
| --- | --- | --- |
| `include/echos/abi.h` | 45 new | `echos_screeninfo`, `echos_input_event`, `echos_msg`, `echos_gfx_msg`, the `ECHOS_GFX_*` kinds |
| `include/echos/syscall_numbers.h` | 8 new | syscalls 56–63, `SYS_SYSCALL_COUNT` 64 |
| `kernel/gfx/gfxipc.c` | 428 | shm objects, message queues, screen map, input queue, self-test |
| `kernel/mm/vmm.c` | `VMM_FOREIGN` | device pages that a mapping never owns |
| `kernel/proc/process.c` | ~35 | shared shm maps, exit notification for windows |
| `user/bin/gfxserver.c` | ~640 | the graphics server: the whole window system |
| `user/bin/desktop.c` | ~560 | the shell |
| `user/lib/gui.c`, `user/include/echos/gui.h` | ~330 | the client library |
| `user/lib/surface.c`, `user/include/echos/gfx.h` | ~420 | rasterisers shared by every client |

The self-test at boot (`SELFTEST    : graphics IPC (shared memory, messages,
input) ok`) checks the four mechanisms against each other, not against a
picture: a shm object is written and read back through two mappings and
released, a message makes a round trip and a full queue refuses a send, the
screen map is refused for a second process, and the input queue is drained in
order.

## A client's path to a pixel

1. `gx_connect()` sends `ECHOS_GFX_HELLO` and waits for `HELLO_ACK`, which
   carries the screen size.
2. `gx_open(title, w, h)` sends `CREATE`; the server creates a window, a
   shared surface for it, and replies `CREATED` with the window id, the shm id
   and the surface size. The client attaches the shm object and wraps it as a
   `gfx_surface`, so its own writes land in the server's memory.
3. The client draws with the Milestone 19 rasterisers and calls
   `gx_present()`, which sends `PRESENT`; the server copies the window's
   shared surface into the screen **only inside the damaged rectangles**.
4. The server sends `EVENT` messages for the input that belongs to the
   client's window: focus, key, click, wheel, close, and blur on teardown.
5. `gx_close()` sends `DESTROY`; the server forgets the window and its shm
   mapping. If the client exits without closing, the kernel tells the server
   (`from == 0`, `ECHOS_GFX_MSG_EXIT`) and the server removes every window
   the dead process owned.

The server maps **every** client's screen into its own address space, so the
protocol never copies a window's pixels between processes: both sides write the
same shared frames, and only a write interrupts the kernel.

## Safe refusal of invalid requests

The server is not a stub that accepts anything. Every request is validated
against state that grew from earlier requests, and a refusal never damages a
window:

- a non-known kind, a `HELLO` outside a fresh connection, or a `HELLO`
  repeated is refused;
- `CREATE` is refused with no slot, a zero/oversized size, or a title that is
  not NUL-terminated inside the 48-byte field;
- `PRESENT` / `CONFIGURE` / `TITLE` for a window the sender does not own, or
  for a window id that does not exist, is refused;
- `ACTIVATE` is only obeyed for the desktop pid (the first client), so an
  application cannot steal the z-order;
- a move or resize that leaves the screen is clamped to it, and a client
  cannot paint outside its own client rectangle because the server clips the
  composition to it.

The test drives these cases (window ids that do not exist, frames for other
pids) and the session keeps drawing.

## Input

PS/2 → the kernel's IRQ handler drains the controller into a 64-entry queue →
`SYS_INPUTWAIT` sleeps the server until the driver queues an event (the driver
wakes the server's channel), `SYS_INPUTPOLL` then returns the next
`echos_input_event` (nonblocking; `0` when empty) → the server routes a
keyboard event to the focused window, a click to
the window under the pointer, and a wheel event to the window under the
pointer → the client receives `ECHOS_GFX_EV_*` events through its inbox.

The server owns the pointer position and the focus, so an application can never
fake input: events only come from the kernel. Modifier state (shift, control,
alt) is tracked from the scan codes the server sees, and buttons are recorded
by the kernel with a changed-button mask and a real pressed state.

## Limits

| Limit | Value | Enforced by |
| --- | --- | --- |
| windows | 16 | the server (`SERVER_WINDOWS`) |
| clients | 32 | the kernel process table |
| messages per queue | 32 | the kernel queue |
| message data | 1000 bytes | `struct echos_msg` |
| client's inbox | 16 events | `GX_INBOX` |
| a client's open windows | 8 | `GX_MAX_WINDOWS` |
| title | 48 bytes | `echos_gfx_msg.title` |
| damage rectangles | 24 | `DAMAGE_MAX` |

A 17th window is refused by the server, a full server queue refuses a send
with `EBUSY`, and a client that does not drain its inbox loses the newest
events rather than blocking the server.

## What is not implemented

- **Restart recovery.** If the server exits, the clients keep running with a
  dead window system; there is no supervisor that restarts it. The server is
  forked by the desktop shell, so a crash is visible as that shell's exit and
  the kernel idle state; it is recorded here rather than papered over.
- **UEFI.** The graphics session has only been verified on the BIOS path;
  the UEFI boot test has not been run inside this environment's 300 s command
  limit (the earlier no-NIC UEFI boot still passes).
- **Minimise.** A window can be hidden (`ECHOS_GFX_VISIBLE false`), and the
  panel keeps its task button, but there is no restore path yet: clicking a
  task button for a hidden window does nothing.
- **Window dragging and resizing from the title bar** are not implemented;
  Windows are placed by the cascade and moved with `gx_move()`.
- **No clipboard, no DND, no GPU, no VSync, no damage coalescing beyond
  the 24-rectangle list.**
