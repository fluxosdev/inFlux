#pragma once

/* Find the AHCI controllers and register the SATA hard disks and optical drives connected to
 * them. Needs a running scheduler and enabled interrupts, and pci_init(). */
void ahci_init(void);
