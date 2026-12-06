/*
 * EchOS — PS/2 controller, keyboard and mouse.
 *
 * The controller is the classic i8042: data on port 0x60, status/commands on
 * port 0x64. The keyboard is put into scancode set 1 (translation enabled in
 * the controller configuration byte, so the byte stream the CPU sees is
 * always set 1 regardless of what the device sends), and the mouse is put
 * into streaming mode with 3- or 4-byte packets (the 4th byte carries the
 * wheel when the device identifies as an IntelliMouse).
 *
 * IRQ1 and IRQ12 both drain the shared output buffer: the status register's
 * AUX bit says which device a byte belongs to, so a packet is never split
 * across the wrong decoder — a real problem when both devices are active.
 *
 * Keyboard events are queued with modifiers and a printable character;
 * mouse events with signed deltas and button state. The queues are
 * single-producer (interrupt) / single-consumer (main loop) ring buffers.
 */

#include <echos/ps2.h>
#include <echos/console_input.h>
#include <echos/gfxipc.h>
#include <echos/io.h>
#include <echos/pic.h>
#include <echos/pit.h>
#include <echos/types.h>
#include <echos/kprintf.h>

#define PS2_DATA    0x60
#define PS2_STATUS  0x64
#define PS2_COMMAND 0x64

#define PS2_STATUS_OUTPUT_FULL 0x01
#define PS2_STATUS_INPUT_FULL  0x02
#define PS2_STATUS_AUX_DATA    0x20

#define PS2_CMD_READ_CONFIG  0x20
#define PS2_CMD_WRITE_CONFIG 0x60
#define PS2_CMD_DISABLE_AUX  0xA7
#define PS2_CMD_ENABLE_AUX   0xA8
#define PS2_CMD_TEST_AUX     0xA9
#define PS2_CMD_SELF_TEST    0xAA
#define PS2_CMD_TEST_KEYBOARD 0xAB
#define PS2_CMD_DISABLE_KEYBOARD 0xAD
#define PS2_CMD_ENABLE_KEYBOARD  0xAE
#define PS2_CMD_WRITE_AUX    0xD4

#define PS2_CONFIG_IRQ1       0x01
#define PS2_CONFIG_IRQ12      0x02
#define PS2_CONFIG_KEYBOARD_CLOCK 0x10 /* set = clock disabled */
#define PS2_CONFIG_AUX_CLOCK  0x20     /* set = clock disabled */
#define PS2_CONFIG_TRANSLATE  0x40

#define PS2_ACK        0xFA
#define PS2_RESEND     0xFE
#define PS2_SELF_TEST_OK 0x55
#define PS2_ECHO       0xEE

#define PS2_KBD_SET_SCANCODE 0xF0
#define PS2_KBD_ENABLE       0xF4
#define PS2_MOUSE_SET_DEFAULTS 0xF6
#define PS2_MOUSE_SET_SAMPLE   0xF3
#define PS2_MOUSE_GET_ID       0xF2
#define PS2_MOUSE_SET_RESOLUTION 0xE8
#define PS2_MOUSE_ENABLE       0xF4

#define QUEUE_MASK(size) ((size) - 1)

static volatile uint32_t key_head;
static volatile uint32_t key_tail;
static volatile uint32_t mouse_head;
static volatile uint32_t mouse_tail;

static struct ps2_key_event key_queue[PS2_KEY_QUEUE_SIZE];
static struct ps2_mouse_event mouse_queue[PS2_MOUSE_QUEUE_SIZE];

static uint64_t keyboard_irqs;
static uint64_t mouse_irqs;
static uint64_t key_dropped;
static uint64_t mouse_dropped;

static bool trace;

/*
 * False while the driver self-test injects synthetic scancodes: those bytes
 * are decoded by the real handler (that is the point) but they are not user
 * typing, so they must never become console input for a waiting shell.
 */
static bool feed_console = true;
static bool keyboard_ready;
static bool mouse_ready;
static bool controller_ok;

/* Keyboard decoder state. */
static uint8_t modifiers;
static bool extended_prefix;
static uint8_t pause_bytes; /* remaining bytes of an 0xE1 Pause sequence */
static bool ctrl_left;
static bool ctrl_right;
static bool alt_left;
static bool alt_right;

/* Mouse packet decoder state. */
static uint8_t mouse_packet[4];
static uint8_t mouse_index;
static uint8_t mouse_packet_size = 3;

/* ---- controller helpers ------------------------------------------------- */

static bool wait_input_clear(void) {
    for (uint32_t i = 0; i < 100000; i++) {
        if ((inb(PS2_STATUS) & PS2_STATUS_INPUT_FULL) == 0) {
            return true;
        }
    }
    return false;
}

static bool wait_output_full(void) {
    for (uint32_t i = 0; i < 100000; i++) {
        if ((inb(PS2_STATUS) & PS2_STATUS_OUTPUT_FULL) != 0) {
            return true;
        }
    }
    return false;
}

static bool controller_write(uint16_t port, uint8_t value) {
    if (!wait_input_clear()) {
        return false;
    }
    outb(port, value);
    return true;
}

static bool controller_read(uint8_t *value, bool *from_mouse) {
    if (!wait_output_full()) {
        return false;
    }
    uint8_t status = inb(PS2_STATUS);
    *value = inb(PS2_DATA);
    if (from_mouse != NULL) {
        *from_mouse = (status & PS2_STATUS_AUX_DATA) != 0;
    }
    return true;
}

static void flush_input(void) {
    for (uint32_t i = 0; i < 1000; i++) {
        if ((inb(PS2_STATUS) & PS2_STATUS_OUTPUT_FULL) == 0) {
            return;
        }
        (void)inb(PS2_DATA);
    }
}

/*
 * Send one byte and wait for its reply. A 0xFE reply from the device means
 * "send that byte again", so the byte is retransmitted rather than the reply
 * being treated as an error or silently skipped.
 */
static bool controller_send_expect(uint16_t port, uint8_t byte,
                                   uint8_t expected) {
    for (uint32_t attempt = 0; attempt < 3; attempt++) {
        if (!controller_write(port, byte)) {
            return false;
        }
        uint8_t reply;
        if (!controller_read(&reply, NULL)) {
            return false;
        }
        if (reply == expected) {
            return true;
        }
        if (reply != PS2_RESEND) {
            return false;
        }
    }
    return false;
}

static bool keyboard_command(uint8_t command) {
    return controller_send_expect(PS2_DATA, command, PS2_ACK);
}

static bool keyboard_command_arg(uint8_t command, uint8_t argument) {
    return keyboard_command(command) && keyboard_command(argument);
}

/* A mouse byte is preceded by 0xD4 ("next byte goes to the aux port"). */
static bool mouse_write(uint8_t byte) {
    for (uint32_t attempt = 0; attempt < 3; attempt++) {
        if (!controller_write(PS2_COMMAND, PS2_CMD_WRITE_AUX) ||
            !controller_write(PS2_DATA, byte)) {
            return false;
        }
        uint8_t reply;
        if (!controller_read(&reply, NULL)) {
            return false;
        }
        if (reply == PS2_ACK) {
            return true;
        }
        if (reply != PS2_RESEND) {
            return false;
        }
    }
    return false;
}

static bool mouse_command(uint8_t command) {
    return mouse_write(command);
}

static bool mouse_command_arg(uint8_t command, uint8_t argument) {
    return mouse_write(command) && mouse_write(argument);
}

/* ---- keyboard decoding -------------------------------------------------- */

static const char ascii_base[128] = {
    [0x01] = 0x1B, [0x02] = '1', [0x03] = '2', [0x04] = '3', [0x05] = '4',
    [0x06] = '5', [0x07] = '6', [0x08] = '7', [0x09] = '8', [0x0A] = '9',
    [0x0B] = '0', [0x0C] = '-', [0x0D] = '=', [0x0E] = '\b', [0x0F] = '\t',
    [0x10] = 'q', [0x11] = 'w', [0x12] = 'e', [0x13] = 'r', [0x14] = 't',
    [0x15] = 'y', [0x16] = 'u', [0x17] = 'i', [0x18] = 'o', [0x19] = 'p',
    [0x1A] = '[', [0x1B] = ']', [0x1C] = '\n', [0x1E] = 'a', [0x1F] = 's',
    [0x20] = 'd', [0x21] = 'f', [0x22] = 'g', [0x23] = 'h', [0x24] = 'j',
    [0x25] = 'k', [0x26] = 'l', [0x27] = ';', [0x28] = '\'', [0x29] = '`',
    [0x2B] = '\\', [0x2C] = 'z', [0x2D] = 'x', [0x2E] = 'c', [0x2F] = 'v',
    [0x30] = 'b', [0x31] = 'n', [0x32] = 'm', [0x33] = ',', [0x34] = '.',
    [0x35] = '/', [0x37] = '*', [0x39] = ' ', [0x4A] = '-', [0x4E] = '+',
};

static const char ascii_shifted[128] = {
    [0x02] = '!', [0x03] = '@', [0x04] = '#', [0x05] = '$', [0x06] = '%',
    [0x07] = '^', [0x08] = '&', [0x09] = '*', [0x0A] = '(', [0x0B] = ')',
    [0x0C] = '_', [0x0D] = '+', [0x1A] = '{', [0x1B] = '}', [0x27] = ':',
    [0x28] = '"', [0x29] = '~', [0x2B] = '|', [0x33] = '<', [0x34] = '>',
    [0x35] = '?',
};

/* Keypad digits and operators, used when Num Lock is on. */
static const char ascii_keypad[128] = {
    [0x47] = '7', [0x48] = '8', [0x49] = '9', [0x4A] = '-', [0x4B] = '4',
    [0x4C] = '5', [0x4D] = '6', [0x4E] = '+', [0x4F] = '1', [0x50] = '2',
    [0x51] = '3', [0x52] = '0', [0x53] = '.',
};

static char keyboard_ascii(uint8_t code, bool extended, bool shift, bool caps,
                           bool num_lock) {
    if (extended) {
        /* Keypad enter and slash are the only extended keys with ASCII. */
        if (code == 0x1C) {
            return '\n';
        }
        if (code == 0x35) {
            return '/';
        }
        return 0;
    }

    if (code >= 0x47 && code <= 0x53) {
        return num_lock ? ascii_keypad[code] : 0;
    }

    char character = ascii_base[code];
    if (character >= 'a' && character <= 'z') {
        bool upper = shift != caps;
        return upper ? (char)(character - 'a' + 'A') : character;
    }
    if (shift) {
        char shifted = ascii_shifted[code];
        if (shifted != 0) {
            return shifted;
        }
    }
    return character;
}

static void key_push(const struct ps2_key_event *event) {
    uint32_t head = key_head;
    if (head - key_tail >= PS2_KEY_QUEUE_SIZE) {
        key_dropped++;
        return;
    }
    key_queue[head & QUEUE_MASK(PS2_KEY_QUEUE_SIZE)] = *event;
    __asm__ volatile("" : : : "memory");
    key_head = head + 1;
}

void ps2_keyboard_byte(uint8_t byte) {
    if (byte == 0xE0) {
        extended_prefix = true;
        return;
    }
    if (byte == 0xE1) {
        /* Pause/Break: 0xE1 followed by five bytes we do not decode. */
        extended_prefix = false;
        pause_bytes = 5;
        return;
    }
    if (pause_bytes > 0) {
        pause_bytes--;
        return;
    }

    bool pressed = (byte & 0x80) == 0;
    uint8_t code = (uint8_t)(byte & 0x7F);
    bool extended = extended_prefix;
    extended_prefix = false;

    if (code >= 128) {
        return;
    }

    /* 0xE0 0x2A / 0xE0 0x36 are the fake shifts Print Screen sends. */
    if (extended && (code == 0x2A || code == 0x36)) {
        return;
    }

    /* Track modifiers before building the event so the event sees them. */
    switch (code) {
        case 0x2A:
            if (pressed) modifiers |= PS2_MOD_LEFT_SHIFT;
            else modifiers &= (uint8_t)~PS2_MOD_LEFT_SHIFT;
            break;
        case 0x36:
            if (pressed) modifiers |= PS2_MOD_RIGHT_SHIFT;
            else modifiers &= (uint8_t)~PS2_MOD_RIGHT_SHIFT;
            break;
        case 0x1D:
            if (extended) ctrl_right = pressed;
            else ctrl_left = pressed;
            if (ctrl_left || ctrl_right) modifiers |= PS2_MOD_CTRL;
            else modifiers &= (uint8_t)~PS2_MOD_CTRL;
            break;
        case 0x38:
            if (extended) alt_right = pressed;
            else alt_left = pressed;
            if (alt_left || alt_right) modifiers |= PS2_MOD_ALT;
            else modifiers &= (uint8_t)~PS2_MOD_ALT;
            break;
        case 0x3A:
            if (pressed) modifiers ^= PS2_MOD_CAPS_LOCK;
            break;
        case 0x45:
            if (pressed) modifiers ^= PS2_MOD_NUM_LOCK;
            break;
        default:
            break;
    }

    bool shift = (modifiers & (PS2_MOD_LEFT_SHIFT | PS2_MOD_RIGHT_SHIFT)) != 0;
    bool caps = (modifiers & PS2_MOD_CAPS_LOCK) != 0;
    bool num_lock = (modifiers & PS2_MOD_NUM_LOCK) != 0;

    char ascii = keyboard_ascii(code, extended, shift, caps, num_lock);

    /*
     * Ctrl + a letter produces the matching control code, which is what makes
     * ^C, ^Z, ^D, ^\\ and the rest typable at all: the line discipline only
     * sees the byte, so without this translation the console received the
     * letter itself ("ctrl-c" arrived as a literal 'c') and VINTR, VQUIT,
     * VSUSP and VEOF could never fire.
     *
     * ascii_base is used rather than the shifted character, so Ctrl+Shift+C is
     * the same interrupt as Ctrl+C. Ctrl+[ is ESC, as on a real terminal.
     */
    if ((modifiers & PS2_MOD_CTRL) != 0 && !extended) {
        char base = ascii_base[code];
        if (base >= 'a' && base <= 'z') {
            ascii = (char)(base - 'a' + 1);
        } else if (base == '[') {
            ascii = 27;
        }
    }

    struct ps2_key_event event = {
        .scancode = code,
        .modifiers = modifiers,
        .ascii = ascii,
        .pressed = pressed,
        .extended = extended,
        /* Stamped as the byte stream is decoded, in the IRQ, so the wait a
         * later consumer sees includes the time spent in the queue. */
        .tick = timer_ticks(),
    };
    key_push(&event);
    /* A graphics server asleep in SYS_INPUTWAIT is woken here, on the tick the
     * key arrived, so it never has to poll for one. */
    gfxipc_input_notify();

    /*
     * Feed the console input path. This is the only work IRQ1 does for user
     * input: three cheap enqueues. Echoing, line editing and wakeups happen
     * in console_input_poll() in thread context.
     */
    if (event.pressed && feed_console) {
        /*
         * Enter and backspace are identified by scancode, because their ASCII
         * values ('\\n', 0x08) must not travel as ordinary characters: they
         * are line events, not bytes in the edit buffer. Everything else is
         * passed through, including control codes 0x01-0x1F.
         */
        if (!event.extended && event.scancode == 0x1C) {
            console_input_enter();
        } else if (!event.extended && event.scancode == 0x0E) {
            console_input_backspace();
        } else if (event.ascii >= 0x01 && event.ascii < 0x7F) {
            console_input_key(event.ascii);
        }
    }

    if (trace) {
        if (event.ascii >= 0x20 && event.ascii <= 0x7E) {
            kprintf("Input trace : key '%c' %s\n", event.ascii,
                    event.pressed ? "down" : "up");
        } else {
            kprintf("Input trace : key code 0x%x%s %s\n",
                    (unsigned)event.scancode, event.extended ? " ext" : "",
                    event.pressed ? "down" : "up");
        }
    }
}

/* ---- mouse decoding ----------------------------------------------------- */

static void mouse_push(const struct ps2_mouse_event *event) {
    uint32_t head = mouse_head;
    if (head - mouse_tail >= PS2_MOUSE_QUEUE_SIZE) {
        mouse_dropped++;
        return;
    }
    mouse_queue[head & QUEUE_MASK(PS2_MOUSE_QUEUE_SIZE)] = *event;
    __asm__ volatile("" : : : "memory");
    mouse_head = head + 1;
}

static void mouse_decode_packet(void) {
    uint8_t flags = mouse_packet[0];

    if ((flags & 0x08) == 0) {
        mouse_index = 0; /* lost sync: drop this packet and resynchronise */
        return;
    }

    int16_t dx = (int16_t)(mouse_packet[1] |
                           ((flags & 0x10) ? 0xFF00 : 0x0000));
    int16_t dy = (int16_t)(mouse_packet[2] |
                           ((flags & 0x20) ? 0xFF00 : 0x0000));

    struct ps2_mouse_event event = {
        .dx = dx,
        .dy = dy,
        .wheel = mouse_packet_size == 4 ? (int8_t)mouse_packet[3] : 0,
        .buttons = (uint8_t)(flags & 0x07),
        .overflow = (flags & 0xC0) != 0,
        .tick = timer_ticks(),
    };
    mouse_push(&event);
    gfxipc_input_notify();

    if (trace) {
        kprintf("Input trace : mouse dx=%d dy=%d buttons=0x%x wheel=%d\n",
                (int)event.dx, (int)event.dy, (unsigned)event.buttons,
                (int)event.wheel);
    }
}

void ps2_mouse_byte(uint8_t byte) {
    if (mouse_index == 0 && (byte & 0x08) == 0) {
        return; /* first byte without the always-one bit: not a packet start */
    }

    mouse_packet[mouse_index++] = byte;
    if (mouse_index == mouse_packet_size) {
        mouse_decode_packet();
        mouse_index = 0;
    }
}

/* ---- queues ------------------------------------------------------------- */

bool ps2_poll_key(struct ps2_key_event *event) {
    uint32_t tail = key_tail;
    if (tail == key_head) {
        return false;
    }
    *event = key_queue[tail & QUEUE_MASK(PS2_KEY_QUEUE_SIZE)];
    __asm__ volatile("" : : : "memory");
    key_tail = tail + 1;
    return true;
}

bool ps2_poll_mouse(struct ps2_mouse_event *event) {
    uint32_t tail = mouse_tail;
    if (tail == mouse_head) {
        return false;
    }
    *event = mouse_queue[tail & QUEUE_MASK(PS2_MOUSE_QUEUE_SIZE)];
    __asm__ volatile("" : : : "memory");
    mouse_tail = tail + 1;
    return true;
}

void ps2_flush_output(void) {
    for (uint32_t i = 0; i < 64; i++) {
        uint8_t status = inb(PS2_STATUS);
        if ((status & PS2_STATUS_OUTPUT_FULL) == 0) {
            return;
        }
        uint8_t byte = inb(PS2_DATA);
        if ((status & PS2_STATUS_AUX_DATA) != 0) {
            ps2_mouse_byte(byte);
        } else {
            ps2_keyboard_byte(byte);
        }
    }
}

void ps2_keyboard_irq(void) {
    keyboard_irqs++;
    ps2_flush_output();
}

void ps2_mouse_irq(void) {
    mouse_irqs++;
    ps2_flush_output();
}

void ps2_set_trace(bool enabled) {
    trace = enabled;
}

uint64_t ps2_keyboard_irqs(void) {
    return keyboard_irqs;
}

uint64_t ps2_mouse_irqs(void) {
    return mouse_irqs;
}

uint64_t ps2_key_events_dropped(void) {
    return key_dropped;
}

uint64_t ps2_mouse_events_dropped(void) {
    return mouse_dropped;
}

bool ps2_keyboard_present(void) {
    return keyboard_ready;
}

bool ps2_mouse_present(void) {
    return mouse_ready;
}

/* ---- initialisation ----------------------------------------------------- */

static bool keyboard_init(void) {
    /* Echo first: the simplest proof that the device decodes commands. */
    if (!controller_send_expect(PS2_DATA, PS2_ECHO, PS2_ECHO)) {
        return false;
    }
    /*
     * Ask the device for set 2 and let the controller translate it to set 1
     * (configuration bit 6, set below). That is the combination every
     * PS/2 keyboard and USB-legacy emulation implements; asking for set 1 on
     * the device while translation is on would garble the stream.
     */
    if (!keyboard_command_arg(PS2_KBD_SET_SCANCODE, 0x02)) {
        return false;
    }
    if (!keyboard_command(PS2_KBD_ENABLE)) {
        return false;
    }
    return true;
}

static bool mouse_init(void) {
    uint8_t device_id = 0;
    bool from_mouse = false;

    if (!mouse_command(PS2_MOUSE_SET_DEFAULTS)) {
        return false;
    }

    /*
     * Sample-rate magic (200/100/80) makes an IntelliMouse switch to
     * 4-byte packets carrying the wheel; a plain mouse ignores it.
     */
    if (mouse_command_arg(PS2_MOUSE_SET_SAMPLE, 200) &&
        mouse_command_arg(PS2_MOUSE_SET_SAMPLE, 100) &&
        mouse_command_arg(PS2_MOUSE_SET_SAMPLE, 80) &&
        mouse_command(PS2_MOUSE_GET_ID) &&
        controller_read(&device_id, &from_mouse) && from_mouse) {
        mouse_packet_size = (device_id == 0x03 || device_id == 0x04) ? 4 : 3;
    } else {
        mouse_packet_size = 3;
    }

    if (!mouse_command_arg(PS2_MOUSE_SET_SAMPLE, 100) ||
        !mouse_command_arg(PS2_MOUSE_SET_RESOLUTION, 0x03) ||
        !mouse_command(PS2_MOUSE_ENABLE)) {
        return false;
    }

    return true;
}

bool ps2_init(void) {
    key_head = key_tail = 0;
    mouse_head = mouse_tail = 0;
    modifiers = 0;
    extended_prefix = false;
    pause_bytes = 0;
    ctrl_left = ctrl_right = alt_left = alt_right = false;
    mouse_index = 0;
    keyboard_ready = false;
    mouse_ready = false;
    controller_ok = false;

    /* Stop both devices and discard whatever firmware left in the buffer. */
    (void)controller_write(PS2_COMMAND, PS2_CMD_DISABLE_KEYBOARD);
    (void)controller_write(PS2_COMMAND, PS2_CMD_DISABLE_AUX);
    flush_input();

    if (!controller_send_expect(PS2_COMMAND, PS2_CMD_SELF_TEST,
                               PS2_SELF_TEST_OK)) {
        kprintf("PS/2        : controller self-test FAILED\n");
        return false;
    }
    controller_ok = true;

    if (!controller_send_expect(PS2_COMMAND, PS2_CMD_TEST_KEYBOARD, 0x00)) {
        kprintf("PS/2        : keyboard interface test failed\n");
    } else {
        keyboard_ready = true;
    }

    if (!controller_send_expect(PS2_COMMAND, PS2_CMD_TEST_AUX, 0x00)) {
        kprintf("PS/2        : mouse interface test failed\n");
        mouse_ready = false;
    } else {
        mouse_ready = true;
    }

    /*
     * Enable both interrupt lines and both clocks, keep controller
     * translation on so the CPU always receives scancode set 1.
     */
    uint8_t config = 0;
    if (!controller_write(PS2_COMMAND, PS2_CMD_READ_CONFIG) ||
        !controller_read(&config, NULL)) {
        kprintf("PS/2        : could not read the controller configuration\n");
        return false;
    }
    config |= PS2_CONFIG_IRQ1 | PS2_CONFIG_IRQ12 | PS2_CONFIG_TRANSLATE;
    config &= (uint8_t)~(PS2_CONFIG_KEYBOARD_CLOCK | PS2_CONFIG_AUX_CLOCK);
    if (!controller_write(PS2_COMMAND, PS2_CMD_WRITE_CONFIG) ||
        !controller_write(PS2_DATA, config)) {
        kprintf("PS/2        : could not write the controller configuration\n");
        return false;
    }

    if (!controller_write(PS2_COMMAND, PS2_CMD_ENABLE_KEYBOARD)) {
        keyboard_ready = false;
    }
    if (!controller_write(PS2_COMMAND, PS2_CMD_ENABLE_AUX)) {
        mouse_ready = false;
    }

    if (keyboard_ready) {
        keyboard_ready = keyboard_init();
    }
    if (mouse_ready) {
        mouse_ready = mouse_init();
    }

    flush_input();

    /*
     * IRQ1 and IRQ12, plus IRQ2: the slave PIC reaches the CPU only through
     * the master's cascade line, so unmasking IRQ12 alone would never deliver
     * a mouse interrupt.
     */
    pic_unmask(2);
    pic_unmask(1);
    pic_unmask(12);

    kprintf("PS/2        : controller OK, keyboard %s, mouse %s%s, "
            "PIC mask %p\n",
            keyboard_ready ? "present" : "absent",
            mouse_ready ? "present" : "absent",
            mouse_packet_size == 4 ? " (wheel)" : "",
            (void *)(uintptr_t)pic_get_mask());
    return controller_ok;
}

/* ---- self-test ---------------------------------------------------------- */

static bool key_is(const struct ps2_key_event *event, char ascii, bool pressed) {
    return event->ascii == ascii && event->pressed == pressed &&
           !event->extended;
}

bool ps2_self_test(void) {
    struct ps2_key_event keys[16];
    uint64_t key_count = 0;
    bool ok = true;

    /* Decode a short but varied sequence through the real keyboard handler. */
    bool saved_feed = feed_console;
    feed_console = false;
    key_head = key_tail = 0;
    modifiers = 0;
    extended_prefix = false;
    pause_bytes = 0;
    ctrl_left = ctrl_right = alt_left = alt_right = false;

    ps2_keyboard_byte(0x1E);                            /* a down */
    ps2_keyboard_byte(0x9E);                            /* a up */
    ps2_keyboard_byte(0x2A);                            /* left shift */
    ps2_keyboard_byte(0x30);                            /* B down */
    ps2_keyboard_byte(0xB0);                            /* b up */
    ps2_keyboard_byte(0xAA);                            /* shift up */
    ps2_keyboard_byte(0xE0);                            /* extended */
    ps2_keyboard_byte(0x48);                            /* arrow up */

    while (key_count < 16 && ps2_poll_key(&keys[key_count])) {
        key_count++;
    }

    ok = ok && key_count == 7;
    ok = ok && key_is(&keys[0], 'a', true);
    ok = ok && keys[1].scancode == 0x1E && !keys[1].pressed &&
         keys[1].ascii == 'a';
    ok = ok && keys[2].scancode == 0x2A && keys[2].pressed;
    ok = ok && key_is(&keys[3], 'B', true);
    ok = ok && keys[4].scancode == 0x30 && !keys[4].pressed &&
         keys[4].ascii == 'B';
    ok = ok && keys[5].scancode == 0x2A && !keys[5].pressed;
    ok = ok && keys[6].extended && keys[6].scancode == 0x48 &&
         keys[6].pressed && keys[6].ascii == 0;

    /* Decode a mouse packet: left button, +16 right, -32 down. */
    struct ps2_mouse_event motion;
    uint8_t saved_packet_size = mouse_packet_size;

    mouse_head = mouse_tail = 0;
    mouse_packet_size = 3;
    mouse_index = 0;
    ps2_mouse_byte(0x29); /* valid + left button + negative Y sign */
    ps2_mouse_byte(0x10); /* dx = +16 */
    ps2_mouse_byte(0xE0); /* 9-bit value 0x1E0 with the sign bit -> -32 */
    ok = ok && ps2_poll_mouse(&motion);
    ok = ok && motion.dx == 16 && motion.dy == -32 &&
         motion.buttons == 0x01 && !motion.overflow;
    ok = ok && !ps2_poll_mouse(&motion);

    /* Leave the decoder clean for real input. */
    feed_console = saved_feed;
    mouse_packet_size = saved_packet_size;
    mouse_index = 0;
    key_head = key_tail = 0;
    mouse_head = mouse_tail = 0;
    modifiers = 0;
    extended_prefix = false;
    pause_bytes = 0;
    ctrl_left = ctrl_right = alt_left = alt_right = false;
    return ok;
}
