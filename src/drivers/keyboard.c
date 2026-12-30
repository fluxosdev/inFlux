#include "drivers/keyboard.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/irq.h"
#include "lib/kprintf.h"

/* The 8042 PS/2 controller. */
#define PORT_DATA    0x60
#define PORT_STATUS  0x64 /* reading */
#define PORT_COMMAND 0x64 /* writing */

#define STATUS_OUTPUT_FULL 0x01 /* there is a byte for us to read */
#define STATUS_INPUT_FULL  0x02 /* our last byte has not been consumed yet */
#define STATUS_FROM_MOUSE  0x20

#define COMMAND_READ_CONFIG    0x20
#define COMMAND_WRITE_CONFIG   0x60
#define COMMAND_DISABLE_MOUSE  0xA7
#define COMMAND_DISABLE_KEYBOARD 0xAD
#define COMMAND_ENABLE_KEYBOARD  0xAE

#define CONFIG_KEYBOARD_INTERRUPT 0x01
#define CONFIG_MOUSE_INTERRUPT    0x02
#define CONFIG_KEYBOARD_DISABLED  0x10
#define CONFIG_TRANSLATE          0x40 /* convert scancodes to set 1 */

#define KEYBOARD_SET_DEFAULTS    0xF6
#define KEYBOARD_ENABLE_SCANNING 0xF4
#define KEYBOARD_ACK             0xFA

#define SPIN_LIMIT 100000
#define MAX_STALE_BYTES 32

/* Set 1 scancodes. Bit 7 is set when a key is released. */
#define SCANCODE_RELEASED    0x80
#define SCANCODE_CTRL        0x1D
#define SCANCODE_LEFT_SHIFT  0x2A
#define SCANCODE_RIGHT_SHIFT 0x36
#define SCANCODE_CAPS_LOCK   0x3A
#define SCANCODE_EXTENDED    0xE0 /* prefix of the keys the original PC lacked */
#define SCANCODE_PAUSE       0xE1 /* prefix of Pause: two more bytes follow */

/* US layout. */
static const char plain_keys[128] = {
    [0x01] = '\e', '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b',
    [0x0F] = '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',
    [0x1E] = 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
    [0x2B] = '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/',
    [0x37] = '*', [0x39] = ' ',
    [0x47] = '7', '8', '9', '-', '4', '5', '6', '+', '1', '2', '3', '0', '.',
    [0x56] = '\\',
};

static const char shifted_keys[128] = {
    [0x01] = '\e', '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b',
    [0x0F] = '\t', 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n',
    [0x1E] = 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~',
    [0x2B] = '|', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?',
    [0x37] = '*', [0x39] = ' ',
    [0x47] = '7', '8', '9', '-', '4', '5', '6', '+', '1', '2', '3', '0', '.',
    [0x56] = '|',
};

static const char *const extended_keys[128] = {
    [0x1C] = "\n",     /* keypad Enter */
    [0x35] = "/",      /* keypad / */
    [0x47] = "\e[H",   /* Home */
    [0x48] = "\e[A",   /* Up */
    [0x49] = "\e[5~",  /* Page Up */
    [0x4B] = "\e[D",   /* Left */
    [0x4D] = "\e[C",   /* Right */
    [0x4F] = "\e[F",   /* End */
    [0x50] = "\e[B",   /* Down */
    [0x51] = "\e[6~",  /* Page Down */
    [0x52] = "\e[2~",  /* Insert */
    [0x53] = "\e[3~",  /* Delete */
};

/* Decoder state, used only by the interrupt handler. */
static bool left_shift, right_shift, left_ctrl, right_ctrl;
static bool caps_lock, caps_lock_held;
static bool extended;
static int skip_bytes;

static void (*typed)(char c);

static void handle_extended_key(uint8_t key, bool pressed)
{
    if (key == SCANCODE_CTRL)
        right_ctrl = pressed;
    else if (pressed && extended_keys[key])
        for (const char *c = extended_keys[key]; *c; c++)
            typed(*c);
}

static void handle_key(uint8_t key, bool pressed)
{
    switch (key) {
    case SCANCODE_LEFT_SHIFT:
        left_shift = pressed;
        return;
    case SCANCODE_RIGHT_SHIFT:
        right_shift = pressed;
        return;
    case SCANCODE_CTRL:
        left_ctrl = pressed;
        return;
    case SCANCODE_CAPS_LOCK:
        if (pressed && !caps_lock_held) /* a held key repeats */
            caps_lock = !caps_lock;
        caps_lock_held = pressed;
        return;
    }
    if (!pressed)
        return;

    char plain = plain_keys[key];
    if (!plain)
        return;
    bool shift = left_shift || right_shift;
    if (plain >= 'a' && plain <= 'z' && caps_lock)
        shift = !shift;
    char c = shift ? shifted_keys[key] : plain;
    /* Ctrl clears the upper bits of @, A-Z, [, \, ], ^ and _, in either case. */
    if ((left_ctrl || right_ctrl) && c >= '@' && c <= '~')
        c &= 0x1F;
    typed(c);
}

static void handle_scancode(uint8_t scancode)
{
    if (skip_bytes > 0) {
        skip_bytes--;
        return;
    }
    if (scancode == SCANCODE_PAUSE) {
        skip_bytes = 2;
        return;
    }
    if (scancode == SCANCODE_EXTENDED) {
        extended = true;
        return;
    }

    uint8_t key = scancode & ~SCANCODE_RELEASED;
    bool pressed = !(scancode & SCANCODE_RELEASED);
    if (extended)
        handle_extended_key(key, pressed);
    else
        handle_key(key, pressed);
    extended = false;
}

static void on_interrupt(void)
{
    uint8_t status;
    while ((status = inb(PORT_STATUS)) & STATUS_OUTPUT_FULL) {
        uint8_t data = inb(PORT_DATA);
        if (!(status & STATUS_FROM_MOUSE))
            handle_scancode(data);
    }
}

/* --- Initialisation, by polling -------------------------------------------- */

static bool wait_status(uint8_t mask, uint8_t value)
{
    for (int i = 0; i < SPIN_LIMIT; i++) {
        if ((inb(PORT_STATUS) & mask) == value)
            return true;
        cpu_relax();
    }
    return false;
}

static bool write_port(uint16_t port, uint8_t value)
{
    if (!wait_status(STATUS_INPUT_FULL, 0))
        return false;
    outb(port, value);
    return true;
}

static bool read_data(uint8_t *value)
{
    if (!wait_status(STATUS_OUTPUT_FULL, STATUS_OUTPUT_FULL))
        return false;
    *value = inb(PORT_DATA);
    return true;
}

/* A key that was pressed or released just before can come in ahead of the reply. */
static bool send_to_keyboard(uint8_t command)
{
    if (!write_port(PORT_DATA, command))
        return false;
    uint8_t reply;
    for (int i = 0; i <= MAX_STALE_BYTES && read_data(&reply); i++) {
        if (reply == KEYBOARD_ACK)
            return true;
    }
    return false;
}

static bool set_up_controller(void)
{
    uint8_t config;

    if (inb(PORT_STATUS) == 0xFF) /* nothing on the bus */
        return false;

    /* Silence both devices, then drop whatever they had already sent. */
    if (!write_port(PORT_COMMAND, COMMAND_DISABLE_KEYBOARD) ||
        !write_port(PORT_COMMAND, COMMAND_DISABLE_MOUSE))
        return false;
    for (int i = 0; i < SPIN_LIMIT && inb(PORT_STATUS) & STATUS_OUTPUT_FULL; i++)
        inb(PORT_DATA);

    if (!write_port(PORT_COMMAND, COMMAND_READ_CONFIG) || !read_data(&config))
        return false;
    config |= CONFIG_KEYBOARD_INTERRUPT | CONFIG_TRANSLATE;
    config &= ~(CONFIG_MOUSE_INTERRUPT | CONFIG_KEYBOARD_DISABLED);
    return write_port(PORT_COMMAND, COMMAND_WRITE_CONFIG) && write_port(PORT_DATA, config) &&
           write_port(PORT_COMMAND, COMMAND_ENABLE_KEYBOARD) &&
           send_to_keyboard(KEYBOARD_SET_DEFAULTS) &&
           send_to_keyboard(KEYBOARD_ENABLE_SCANNING);
}

bool keyboard_init(void (*on_typed)(char c))
{
    typed = on_typed;
    if (!set_up_controller()) {
        kprintf("keyboard: no PS/2 keyboard found\n");
        return false;
    }
    irq_register(IRQ_KEYBOARD, on_interrupt);
    kprintf("keyboard: PS/2 keyboard ready\n");
    return true;
}
