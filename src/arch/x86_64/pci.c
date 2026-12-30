#include "arch/x86_64/pci.h"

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
