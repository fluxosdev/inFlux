#pragma once

#include <stdint.h>

/* Access to the configuration space of PCI devices. */

/* One function of a device; most devices have just one. */
struct pci_function {
    uint8_t bus, device, number;
};

/* Offsets in the configuration space, for registers of up to 32 bits. */
#define PCI_ID             0x00
#define PCI_COMMAND        0x04 /* the upper half is the status */
#define PCI_CLASS          0x08 /* class, subclass, programming interface, revision */
#define PCI_HEADER_TYPE    0x0C /* in bits 16-23 */
#define PCI_BASE_ADDRESS   0x10 /* the first of six */
#define PCI_INTERRUPT_LINE 0x3C /* in bits 0-7 */

#define PCI_COMMAND_IO            0x0001 /* respond to port accesses */
#define PCI_COMMAND_MEMORY        0x0002 /* the same for registers in memory */
#define PCI_COMMAND_BUS_MASTER    0x0004 /* access memory by itself */
#define PCI_COMMAND_NO_INTERRUPTS 0x0400

/* Look for devices. None of them can send interrupts from then on until a driver wants that,
 * because one that nobody takes care of would do so without end. This has no effect on the
 * lines that belong to parts of the original PC. */
void pci_init(void);

/* `offset` must be a multiple of 4. */
uint32_t pci_read(const struct pci_function *function, uint8_t offset);
void pci_write(const struct pci_function *function, uint8_t offset, uint32_t value);

/* Call `found` for every function of a class and subclass, such as 0x0101. */
void pci_find(uint16_t class, void (*found)(const struct pci_function *function));

/* Where a device has its registers in memory, according to one of its base addresses, counted from
 * 0. Returns 0 if the firmware has not set that up. */
uint64_t pci_memory_address(const struct pci_function *function, unsigned index, uint64_t *size);

/* The same for registers that are ports. */
uint16_t pci_port_address(const struct pci_function *function, unsigned index);

/* Let a device work: `access` consists of the PCI_COMMAND_ flags for what it has to do. It can
 * also send interrupts after that. */
void pci_enable(const struct pci_function *function, uint32_t access);

/* Switch a device fully on, in case that whoever used it before has put it to sleep. */
void pci_wake(const struct pci_function *function);

/* Have a PCI Express device always take care of what the processors have in their caches when it
 * accesses memory. It is allowed to leave that out otherwise, and then we do not see what it
 * writes. */
void pci_respect_caches(const struct pci_function *function);

/* Keep the connection to a PCI Express device from saving power, which some do not cope with. */
void pci_keep_link_awake(const struct pci_function *function);

/* The interrupt line that the firmware has chosen for a device, or 0 if there is no usable
 * one. */
unsigned pci_interrupt_line(const struct pci_function *function);
