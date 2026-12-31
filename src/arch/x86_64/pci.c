#include "arch/x86_64/pci.h"

#include <stdbool.h>

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/irq.h"
#include "lib/kprintf.h"
#include "proc/spinlock.h"

#define PORT_ADDRESS 0xCF8
#define PORT_DATA    0xCFC

#define ADDRESS_ENABLE 0x80000000u

#define BUSES                256
#define DEVICES_PER_BUS      32
#define FUNCTIONS_PER_DEVICE 8
#define MAX_FUNCTIONS        256

#define NO_FUNCTION           0xFFFFFFFFu
#define HEADER_MULTI_FUNCTION 0x00800000u

#define BASE_ADDRESS_IO     0x01u /* these are ports */
#define BASE_ADDRESS_TYPE   0x06u
#define BASE_ADDRESS_64_BIT 0x04u /* the next one is the upper half */
#define BASE_ADDRESS_FLAGS  0x0Fu /* all of these */

static struct spinlock lock; /* protects the pair of ports */

static struct pci_function functions[MAX_FUNCTIONS]; /* all that exist */
static unsigned function_count;

static void select_register(const struct pci_function *function, uint8_t offset)
{
    outl(PORT_ADDRESS, ADDRESS_ENABLE | (uint32_t)function->bus << 16 |
                       (uint32_t)function->device << 11 | (uint32_t)function->number << 8 |
                       offset);
}

uint32_t pci_read(const struct pci_function *function, uint8_t offset)
{
    uint64_t flags = spin_lock(&lock);
    select_register(function, offset);
    uint32_t value = inl(PORT_DATA);
    spin_unlock(&lock, flags);
    return value;
}

void pci_write(const struct pci_function *function, uint8_t offset, uint32_t value)
{
    uint64_t flags = spin_lock(&lock);
    select_register(function, offset);
    outl(PORT_DATA, value);
    spin_unlock(&lock, flags);
}

static void add_function(const struct pci_function *function)
{
    if (function_count == MAX_FUNCTIONS) {
        kprintf("pci: ignoring %02x:%02x.%u, as there are too many devices\n", function->bus,
                function->device, function->number);
        return;
    }
    functions[function_count++] = *function;
    /* Writing 0 to the status, in the upper half, leaves it as it is. */
    pci_write(function, PCI_COMMAND,
              (pci_read(function, PCI_COMMAND) & 0xFFFF) | PCI_COMMAND_NO_INTERRUPTS);
}

void pci_init(void)
{
    for (unsigned slot = 0; slot < BUSES * DEVICES_PER_BUS; slot++) {
        struct pci_function function = {
            .bus = (uint8_t)(slot / DEVICES_PER_BUS),
            .device = (uint8_t)(slot % DEVICES_PER_BUS),
        };
        if (pci_read(&function, PCI_ID) == NO_FUNCTION)
            continue;
        add_function(&function);
        if (!(pci_read(&function, PCI_HEADER_TYPE) & HEADER_MULTI_FUNCTION))
            continue;
        for (function.number = 1; function.number < FUNCTIONS_PER_DEVICE; function.number++) {
            if (pci_read(&function, PCI_ID) != NO_FUNCTION)
                add_function(&function);
        }
    }
    kprintf("pci: %u devices\n", function_count);
}

void pci_find(uint16_t class, void (*found)(const struct pci_function *function))
{
    for (unsigned i = 0; i < function_count; i++) {
        if (pci_read(&functions[i], PCI_CLASS) >> 16 == class)
            found(&functions[i]);
    }
}

uint64_t pci_memory_address(const struct pci_function *function, unsigned index, uint64_t *size)
{
    uint8_t offset = (uint8_t)(PCI_BASE_ADDRESS + index * 4);
    uint32_t low = pci_read(function, offset);
    if (low & BASE_ADDRESS_IO)
        return 0;
    bool is_64_bit = (low & BASE_ADDRESS_TYPE) == BASE_ADDRESS_64_BIT;
    uint32_t high = is_64_bit ? pci_read(function, offset + 4) : 0;

    /* The bits that depend on the address can be changed, and the others stay 0. The device must
     * not respond to these addresses meanwhile. */
    uint32_t command = pci_read(function, PCI_COMMAND) & 0xFFFF;
    pci_write(function, PCI_COMMAND, command & ~(uint32_t)PCI_COMMAND_MEMORY);
    pci_write(function, offset, UINT32_MAX);
    uint64_t mask = pci_read(function, offset) & ~BASE_ADDRESS_FLAGS;
    pci_write(function, offset, low);
    if (is_64_bit) {
        pci_write(function, offset + 4, UINT32_MAX);
        mask |= (uint64_t)pci_read(function, offset + 4) << 32;
        pci_write(function, offset + 4, high);
    } else {
        mask |= (uint64_t)UINT32_MAX << 32;
    }
    pci_write(function, PCI_COMMAND, command);
    *size = ~mask + 1;
    return (uint64_t)high << 32 | (low & ~BASE_ADDRESS_FLAGS);
}

uint16_t pci_port_address(const struct pci_function *function, unsigned index)
{
    uint32_t value = pci_read(function, (uint8_t)(PCI_BASE_ADDRESS + index * 4));
    return value & BASE_ADDRESS_IO ? value & 0xFFFC : 0;
}

void pci_enable(const struct pci_function *function, uint32_t access)
{
    uint32_t command = pci_read(function, PCI_COMMAND) & 0xFFFF;
    pci_write(function, PCI_COMMAND, (command & ~PCI_COMMAND_NO_INTERRUPTS) | access);
}

unsigned pci_interrupt_line(const struct pci_function *function)
{
    unsigned line = pci_read(function, PCI_INTERRUPT_LINE) & 0xFF;
    return line > IRQ_KEYBOARD && line < IRQ_COUNT ? line : 0;
}
