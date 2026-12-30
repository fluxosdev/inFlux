#include "drivers/ps2.h"

#include <stdbool.h>
#include <stdint.h>

#include "abi/display.h"
#include "arch/x86_64/cpu.h"
#include "arch/x86_64/irq.h"
#include "drivers/input.h"
#include "drivers/keys.h"
#include "lib/kprintf.h"

/* The 8042 controller, which both devices are connected to. */
#define PORT_DATA    0x60
#define PORT_STATUS  0x64 /* reading */
#define PORT_COMMAND 0x64 /* writing */

#define STATUS_OUTPUT_FULL 0x01 /* there is a byte for us to read */
#define STATUS_INPUT_FULL  0x02 /* our last byte has not been consumed yet */
#define STATUS_FROM_MOUSE  0x20

#define COMMAND_READ_CONFIG    0x20
#define COMMAND_WRITE_CONFIG   0x60
#define COMMAND_DISABLE_MOUSE  0xA7
#define COMMAND_ENABLE_MOUSE   0xA8
#define COMMAND_DISABLE_KEYBOARD 0xAD
#define COMMAND_ENABLE_KEYBOARD  0xAE
#define COMMAND_TO_MOUSE         0xD4 /* the next byte of data is for it */

#define CONFIG_KEYBOARD_INTERRUPT 0x01
#define CONFIG_MOUSE_INTERRUPT    0x02
#define CONFIG_KEYBOARD_DISABLED  0x10
#define CONFIG_MOUSE_DISABLED     0x20
#define CONFIG_TRANSLATE          0x40 /* convert scancodes to set 1 */

/* Commands that the devices themselves understand, both of them unless noted. */
#define DEVICE_SET_DEFAULTS 0xF6
#define DEVICE_ENABLE       0xF4 /* start to report what happens */
#define MOUSE_GET_TYPE      0xF2
#define MOUSE_SET_RATE      0xF3 /* reports per second, in the next byte */
#define DEVICE_ACK          0xFA

#define SPIN_LIMIT 100000
#define MAX_STALE_BYTES 32

/* Set 1 scancodes. Bit 7 is set when a key is released. */
#define SCANCODE_RELEASED    0x80
#define SCANCODE_EXTENDED    0xE0 /* prefix of the keys the original PC lacked */
#define SCANCODE_PAUSE       0xE1 /* prefix of Pause: two more bytes follow */

/* --- Keyboard -------------------------------------------------------------- */

/* Decoder state, used only by the interrupt handler, like that of the mouse. */
static struct keys keys;
static bool extended;
static int skip_bytes;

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

    keys_handle(&keys, scancode & ~SCANCODE_RELEASED, extended,
                !(scancode & SCANCODE_RELEASED));
    extended = false;
}

/* --- Mouse ----------------------------------------------------------------- */

/* It sends packets of 3 bytes: flags, and how far it has been moved to the right and up. With a
 * wheel there is a fourth one for that. */
#define PACKET_ALWAYS_SET 0x08 /* in the flags */
#define PACKET_X_NEGATIVE 0x10
#define PACKET_Y_NEGATIVE 0x20
#define PACKET_OVERFLOW   0xC0 /* the distance was too long */

#define TYPE_WITH_WHEEL 3

static uint8_t packet[4];
static unsigned packet_size, packet_length; /* the latter is how much of it is there */

/* The buttons have the same bits as ours. */
_Static_assert(BUTTON_LEFT == 1 && BUTTON_RIGHT == 2 && BUTTON_MIDDLE == 4, "mouse buttons");

static void handle_mouse_byte(uint8_t byte)
{
    if (packet_size == 0 || (packet_length == 0 && !(byte & PACKET_ALWAYS_SET)))
        return; /* this cannot be the start, so we have missed something */
    packet[packet_length++] = byte;
    if (packet_length < packet_size)
        return;
    packet_length = 0;

    int x = packet[1] - (packet[0] & PACKET_X_NEGATIVE ? 0x100 : 0);
    int y = packet[2] - (packet[0] & PACKET_Y_NEGATIVE ? 0x100 : 0);
    if (packet[0] & PACKET_OVERFLOW)
        x = y = 0;
    input_mouse_moved(x, -y, packet[0] & 7, packet_size == 4 ? (int8_t)packet[3] : 0);
}

static void on_interrupt(void)
{
    uint8_t status;
    while ((status = inb(PORT_STATUS)) & STATUS_OUTPUT_FULL) {
        uint8_t data = inb(PORT_DATA);
        if (status & STATUS_FROM_MOUSE)
            handle_mouse_byte(data);
        else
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

/* Read a byte from one of the devices, dropping what comes from the other one. */
static bool read_data(uint8_t *value, bool from_mouse)
{
    for (int i = 0; i < MAX_STALE_BYTES; i++) {
        if (!wait_status(STATUS_OUTPUT_FULL, STATUS_OUTPUT_FULL))
            return false;
        bool is_from_mouse = inb(PORT_STATUS) & STATUS_FROM_MOUSE;
        *value = inb(PORT_DATA);
        if (is_from_mouse == from_mouse)
            return true;
    }
    return false;
}

/* Something that was done with the device just before can come in ahead of the reply. */
static bool send(uint8_t byte, bool to_mouse)
{
    if ((to_mouse && !write_port(PORT_COMMAND, COMMAND_TO_MOUSE)) || !write_port(PORT_DATA, byte))
        return false;
    uint8_t reply;
    for (int i = 0; i <= MAX_STALE_BYTES && read_data(&reply, to_mouse); i++) {
        if (reply == DEVICE_ACK)
            return true;
    }
    return false;
}

static bool set_up_controller(uint8_t *config)
{
    if (inb(PORT_STATUS) == 0xFF) /* nothing on the bus */
        return false;

    /* Silence both devices, then drop whatever they had already sent. */
    if (!write_port(PORT_COMMAND, COMMAND_DISABLE_KEYBOARD) ||
        !write_port(PORT_COMMAND, COMMAND_DISABLE_MOUSE))
        return false;
    for (int i = 0; i < SPIN_LIMIT && inb(PORT_STATUS) & STATUS_OUTPUT_FULL; i++)
        inb(PORT_DATA);

    /* The reply to this counts as coming from the keyboard. */
    return write_port(PORT_COMMAND, COMMAND_READ_CONFIG) && read_data(config, false);
}

static bool write_config(uint8_t config)
{
    return write_port(PORT_COMMAND, COMMAND_WRITE_CONFIG) && write_port(PORT_DATA, config);
}

static bool set_up_keyboard(void)
{
    return write_port(PORT_COMMAND, COMMAND_ENABLE_KEYBOARD) &&
           send(DEVICE_SET_DEFAULTS, false) && send(DEVICE_ENABLE, false);
}

static bool set_mouse_rate(uint8_t rate)
{
    return send(MOUSE_SET_RATE, true) && send(rate, true);
}

static bool set_up_mouse(void)
{
    uint8_t type = 0;
    if (!write_port(PORT_COMMAND, COMMAND_ENABLE_MOUSE) || !send(DEVICE_SET_DEFAULTS, true))
        return false;
    /* A mouse with a wheel only admits that after these rates have been set, one after another. */
    if (!set_mouse_rate(200) || !set_mouse_rate(100) || !set_mouse_rate(80) ||
        !send(MOUSE_GET_TYPE, true) || !read_data(&type, true))
        return false;
    packet_size = type == TYPE_WITH_WHEEL ? 4 : 3;
    return set_mouse_rate(100) && send(DEVICE_ENABLE, true);
}

void ps2_init(void)
{
    uint8_t config;
    if (!set_up_controller(&config)) {
        kprintf("ps2: no controller found\n");
        return;
    }
    config |= CONFIG_KEYBOARD_INTERRUPT | CONFIG_MOUSE_INTERRUPT | CONFIG_TRANSLATE;
    config &= ~(CONFIG_KEYBOARD_DISABLED | CONFIG_MOUSE_DISABLED);
    bool keyboard = write_config(config) && set_up_keyboard();
    bool mouse = set_up_mouse();
    if (!mouse) {
        packet_size = 0;
        config &= ~CONFIG_MOUSE_INTERRUPT;
        write_port(PORT_COMMAND, COMMAND_DISABLE_MOUSE);
        write_config(config | CONFIG_MOUSE_DISABLED);
    }
    if (keyboard)
        irq_register(IRQ_KEYBOARD, on_interrupt);
    if (mouse)
        irq_register(IRQ_MOUSE, on_interrupt);
    kprintf("ps2: %s, %s\n", keyboard ? "keyboard ready" : "no keyboard",
            mouse ? "mouse ready" : "no mouse");
}
