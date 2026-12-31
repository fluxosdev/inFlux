#pragma once

/* Find the NVMe controllers and register the disks behind them. Needs a running scheduler and
 * enabled interrupts, and pci_init(). */
void nvme_init(void);

/* Before the computer is switched off or restarted: let the controllers prepare for that, as
 * otherwise they count it as a power failure. Whoever uses one of the disks after that has to wait
 * until nvme_resume(), which is for the case that the computer is still on. */
void nvme_stop(void);
void nvme_resume(void);
