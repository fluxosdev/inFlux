#include "drivers/keyboard.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/irq.h"
#include "drivers/keys.h"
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
#define SCANCODE_EXTENDED    0xE0 /* prefix of the keys the original PC lacked */
#define SCANCODE_PAUSE       0xE1 /* prefix of Pause: two more bytes follow */

/* Decoder state, used only by the interrupt handler. */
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
    keys.typed = on_typed;
    if (!set_up_controller()) {
        kprintf("keyboard: no PS/2 keyboard found\n");
        return false;
    }
    irq_register(IRQ_KEYBOARD, on_interrupt);
    kprintf("keyboard: PS/2 keyboard ready\n");
    return true;
}
