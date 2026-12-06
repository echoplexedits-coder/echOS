/* EchOS — PS/2 controller, keyboard and mouse */
#ifndef ECHOS_PS2_H
#define ECHOS_PS2_H

#include <echos/types.h>

#define PS2_KEY_QUEUE_SIZE   64
#define PS2_MOUSE_QUEUE_SIZE 64

/* Modifier state carried with every key event. */
#define PS2_MOD_LEFT_SHIFT  (1u << 0)
#define PS2_MOD_RIGHT_SHIFT (1u << 1)
#define PS2_MOD_CTRL        (1u << 2)
#define PS2_MOD_ALT         (1u << 3)
#define PS2_MOD_CAPS_LOCK   (1u << 4)
#define PS2_MOD_NUM_LOCK    (1u << 5)

struct ps2_key_event {
    uint8_t scancode;  /* set 1 code with the release bit removed */
    uint8_t modifiers; /* PS2_MOD_* */
    char ascii;        /* printable character, or 0 for non-printing keys */
    bool pressed;
    bool extended;     /* 0xE0-prefixed key */
    /* PIT tick the key was decoded on: the earliest moment the guest knows
     * about the event. Queue wait is measured from here, not from the
     * graphics server's receipt. */
    uint64_t tick;
};

struct ps2_mouse_event {
    int16_t dx;      /* positive right */
    int16_t dy;      /* positive up, as the hardware reports it */
    int8_t wheel;    /* wheel movement, 0 on a 3-byte mouse */
    uint8_t buttons; /* bit 0 left, bit 1 right, bit 2 middle */
    bool overflow;   /* the mouse reported a movement overflow */
    uint64_t tick;   /* PIT tick the packet was decoded on */
};

/*
 * Initialise the controller, enable the keyboard and mouse, put the keyboard
 * in set 2 with controller translation so the CPU receives set 1, and unmask
 * IRQ1, IRQ2 (the cascade) and IRQ12. Interrupts must still be disabled;
 * device replies are polled here.
 *
 * Returns true when the controller passed its self-test.
 */
bool ps2_init(void);

/* Verbose per-event logging for the QEMU input test (off by default). */
void ps2_set_trace(bool enabled);

/* Pop one decoded event; returns false when the queue is empty. */
bool ps2_poll_key(struct ps2_key_event *event);
bool ps2_poll_mouse(struct ps2_mouse_event *event);

/* Byte-level entry points: the IRQ handlers, also used by the boot test. */
void ps2_keyboard_byte(uint8_t byte);
void ps2_mouse_byte(uint8_t byte);

/* IRQ1 and IRQ12 entry points (count the interrupt, then drain the buffer). */
void ps2_keyboard_irq(void);
void ps2_mouse_irq(void);

/* Drain the controller's output buffer (shared by both IRQs). */
void ps2_flush_output(void);

/* Decode a synthetic scancode sequence and mouse packet through the real
 * handlers; proves the translation path without needing physical input. */
bool ps2_self_test(void);

uint64_t ps2_keyboard_irqs(void);
uint64_t ps2_mouse_irqs(void);
uint64_t ps2_key_events_dropped(void);
uint64_t ps2_mouse_events_dropped(void);
bool ps2_keyboard_present(void);
bool ps2_mouse_present(void);

#endif /* ECHOS_PS2_H */
