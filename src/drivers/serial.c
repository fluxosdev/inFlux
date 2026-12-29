#include "drivers/serial.h"

#include <stdint.h>

#include "arch/x86_64/cpu.h"

#define COM1 0x3F8

/* 16550 register offsets. */
#define REG_DATA          0 /* divisor low byte while DLAB is set */
#define REG_INT_ENABLE    1 /* divisor high byte while DLAB is set */
#define REG_FIFO_CONTROL  2
#define REG_LINE_CONTROL  3
#define REG_MODEM_CONTROL 4
#define REG_LINE_STATUS   5

#define LCR_8N1  0x03
#define LCR_DLAB 0x80

#define FCR_ENABLE_AND_CLEAR 0xC7 /* 14-byte receive threshold */

#define MCR_DTR      0x01
#define MCR_RTS      0x02
#define MCR_OUT2     0x08 /* gates the UART's interrupt line on PCs */
#define MCR_LOOPBACK 0x10

#define LSR_DATA_READY 0x01
#define LSR_THR_EMPTY  0x20

#define BAUD_DIVISOR 1 /* 115200 / 1 */

/* Bounds every wait so that broken hardware cannot hang the kernel. */
#define SPIN_LIMIT 1000000

static bool present;

static bool wait_line_status(uint8_t mask)
{
    for (int i = 0; i < SPIN_LIMIT; i++) {
        if (inb(COM1 + REG_LINE_STATUS) & mask)
            return true;
        cpu_relax();
    }
    return false;
}

bool serial_init(void)
{
    outb(COM1 + REG_INT_ENABLE, 0);
    outb(COM1 + REG_LINE_CONTROL, LCR_DLAB);
    outb(COM1 + REG_DATA, BAUD_DIVISOR & 0xFF);
    outb(COM1 + REG_INT_ENABLE, BAUD_DIVISOR >> 8);
    outb(COM1 + REG_LINE_CONTROL, LCR_8N1);
    outb(COM1 + REG_FIFO_CONTROL, FCR_ENABLE_AND_CLEAR);

    /* Send a byte to ourselves to find out whether a UART is there at all. */
    const uint8_t probe = 0xAE;
    outb(COM1 + REG_MODEM_CONTROL, MCR_LOOPBACK);
    outb(COM1 + REG_DATA, probe);
    present = wait_line_status(LSR_DATA_READY) && inb(COM1 + REG_DATA) == probe;

    outb(COM1 + REG_MODEM_CONTROL, MCR_DTR | MCR_RTS | MCR_OUT2);
    return present;
}

static void write_byte(uint8_t byte)
{
    if (wait_line_status(LSR_THR_EMPTY))
        outb(COM1 + REG_DATA, byte);
}

void serial_putc(char c)
{
    if (!present)
        return;
    if (c == '\n')
        write_byte('\r');
    write_byte((uint8_t)c);
}
