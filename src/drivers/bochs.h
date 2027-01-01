#pragma once

/* Look for the graphics card of the emulators Bochs and QEMU, and change its resolution from then on
 * when somebody wants another one; see screen.h. */
void bochs_init(void);
