#pragma once

/* Find the IDE controllers and register the hard disks and optical drives connected to them.
 * Needs a running scheduler and enabled interrupts, and pci_init(). */
void ide_init(void);
