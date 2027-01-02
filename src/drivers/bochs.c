#include "drivers/bochs.h"

#include <stdbool.h>
#include <stdint.h>

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/pci.h"
#include "drivers/screen.h"
#include "lib/kprintf.h"

/*
 * The standard graphics card of QEMU, which was made up for Bochs. Real cards take a lot of work to
 * change the resolution, and each kind its own, but this one has a few registers for that.
 */

#define CLASS_VGA 0x0300
#define ID_BOCHS  0x11111234

/* A register is chosen with the first port, and used with the second one. */
#define PORT_INDEX 0x1CE
#define PORT_DATA  0x1CF

enum {
    REGISTER_VERSION,
    REGISTER_WIDTH,
    REGISTER_HEIGHT,
    REGISTER_BITS, /* per pixel */
    REGISTER_ENABLE,
    REGISTER_BANK,
    REGISTER_ROW, /* how many pixels are between the starts of two rows */
    REGISTER_ROWS,
    REGISTER_X, /* where the screen starts in the picture */
    REGISTER_Y,
    REGISTER_MEMORY, /* how much there is, in units of 64 KiB */
};

#define VERSION_FAMILY 0xB0C0 /* and the version in the lowest digit */
#define VERSION_MEMORY 0xB0C5 /* the first one that tells how much memory it has */

#define MEMORY_UNIT 0x10000

#define ENABLE_ON     0x01
#define ENABLE_LINEAR 0x40 /* the picture is in one piece */

#define ADDRESS_MASK 0xFFFFFFF0u

static uint16_t read_register(uint16_t index)
{
    outw(PORT_INDEX, index);
    return inw(PORT_DATA);
}

static void write_register(uint16_t index, uint16_t value)
{
    outw(PORT_INDEX, index);
    outw(PORT_DATA, value);
}

static bool set_mode(const struct display_mode *mode, uint64_t pitch)
{
    uint16_t width = (uint16_t)mode->width, height = (uint16_t)mode->height;
    uint16_t row = (uint16_t)(pitch / sizeof(uint32_t));
    write_register(REGISTER_ENABLE, 0);
    write_register(REGISTER_WIDTH, width);
    write_register(REGISTER_HEIGHT, height);
    write_register(REGISTER_BITS, 32);
    write_register(REGISTER_BANK, 0);
    write_register(REGISTER_ENABLE, ENABLE_ON | ENABLE_LINEAR); /* this also clears the picture */
    write_register(REGISTER_ROW, row);
    write_register(REGISTER_X, 0);
    write_register(REGISTER_Y, 0);
    /* It changes what does not work to something that does. */
    return read_register(REGISTER_WIDTH) == width && read_register(REGISTER_HEIGHT) == height &&
           read_register(REGISTER_ROW) == row;
}

static void check_card(const struct pci_function *function)
{
    uint64_t picture, size;
    screen_find_memory(&picture, &size);
    uint32_t address = pci_read(function, PCI_BASE_ADDRESS) & ADDRESS_MASK;
    if (pci_read(function, PCI_ID) != ID_BOCHS || address == 0 || address != picture ||
        !screen_width() || screen_width() % 8)
        return;
    uint16_t version = read_register(REGISTER_VERSION);
    if ((version & 0xFFF0) != VERSION_FAMILY || version < VERSION_MEMORY) {
        kprintf("bochs: version %#x of the graphics card is not supported\n", version);
        return;
    }
    uint64_t memory = (uint64_t)read_register(REGISTER_MEMORY) * MEMORY_UNIT;
    kprintf("bochs: graphics card with %lu MiB, whose resolution can be changed\n", memory >> 20);
    /* The adapter rounds widths down to a multiple of eight pixels. */
    screen_add_driver(set_mode, address, memory, 8);
}

void bochs_init(void)
{
    pci_find(CLASS_VGA, check_card);
}
