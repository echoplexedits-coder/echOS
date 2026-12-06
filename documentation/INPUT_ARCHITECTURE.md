# EchOS input architecture

Input travels through four stages, and every stage is a separate process or a
separate kernel mechanism:

```text
PS/2 controller  IRQ 1 / IRQ 12 -> the kernel's serial and keyboard driver
kernel queue      a bounded ring of `struct echos_input_event` (64 entries)
client poll       SYS_INPUTPOLL: nonblocking, returns 0 when empty
graphics server   pointer position, focus, modifier state: routing
application       gx_poll()/gx_wait(): keys, clicks, wheel, close, focus
```

## The event

```c
struct echos_input_event {
    uint32_t kind;      /* KEY, MOVE, BUTTON, WHEEL */
    uint32_t code;      /* scancode, or changed button mask */
    int32_t  dx, dy;    /* relative movement */
    uint32_t modifiers; /* shift/control/alt, or the button mask */
    uint32_t pressed;   /* 1 press, 0 release */
    uint64_t tick;      /* PIT tick the driver queued it on */
    char     character[8];
};
```

The kernel stamps every event from the hardware itself: a client cannot inject
one, and the `pressed` field is the state it saw, not a guess. `tick` is the
arrival stamp: the PS/2 driver reads the PIT as it decodes the byte or packet,
so a consumer can measure how long the event waited in the queue as well as
how long it took to paint. It is set by the kernel, never by the sender. The button
mask is the **changed** buttons (bit 0 left, bit 1 right, bit 2 middle), so a
release is not reported as a second press; the server and its clients rely on
that, and the first run that got it wrong opened and closed the launcher with
one click.

## The kernel queue

The keyboard IRQ appends to a ring of 64 events; when it is full the oldest
event is overwritten and the newest is never silently reordered. Events are
drained in order by `SYS_INPUTPOLL`, so the server observes the same order
the hardware delivered. No IRQ handler calls a user-space function, and a
key that arrives while the server is drawing waits in the queue.

## The graphics server

The server polls the queue on every iteration and owns:

- the **pointer**: `cursor_x`, `cursor_y`, clamped to the screen. `mouse_move`
  from the QEMU monitor is delivered as **relative** deltas by the emulated
  PS/2 mouse, so the test saturates the pointer into the top-left corner
  before every targeted move and then adds one delta. A check that picks a
  pixel from a delta without saturating is wrong and flaky.
- the **modifiers**: shift (`0x02`), control (`0x04`), alt (`0x08`) tracked
  from their scan codes, attached to each click and key event.
- the **focus**: keys go to the focused window, clicks go to the window under
  the pointer, wheel events go to the window under the pointer. An
  application never sees input addressed to another window, so it can never
  route a key into a different process.

Clicks that land in a title bar are the server's (raise) or a decoration's
(close, maximise). Clicks inside a client rectangle are delivered in client
coordinates; the test's close click at `(46,16)` on the panel, `(46,16)` on
the launcher and `(508,100)` on the monitor's close box are all real screen
coordinates and hit their boxes by geometry.

## Synthetic input

The test injects input through the QEMU monitor's `sendkey` and
`mouse_move`/`mouse_button` commands. The kernel cannot tell synthetic PS/2
input from a keyboard: there is no test-only path in the kernel or the server,
and a hardcoded reply in a driver would be worthless because the test would
hide the bug it exists to find. `scripts/test-desktop.sh` (Milestone 19) and
`scripts/test-gfx.sh` (Milestone 20) both drive the real controller.

## What is not implemented

- a text input field or IME: characters are Latin-1 scan codes, with the
  character the kernel driver computes;
- key repeat, a keymap editor, or AltGr;
- absolute pointing devices or a tablet protocol;
- a hotplug path: the controller is initialised once at boot.
