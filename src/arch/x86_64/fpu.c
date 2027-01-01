#include "arch/x86_64/fpu.h"

#include <stddef.h>

#include "arch/x86_64/cpu.h"
#include "lib/string.h"

/* Where the control registers are in the saved state, and what they usually contain. */
#define X87_CONTROL       0
#define SSE_CONTROL       24
#define X87_CONTROL_USUAL 0x037F
#define SSE_CONTROL_USUAL 0x1F80

void fpu_init(void)
{
    write_cr0((read_cr0() & ~(CR0_EM | CR0_TS)) | CR0_MP | CR0_NE);
    write_cr4((read_cr4() & ~CR4_OSXSAVE) | CR4_OSFXSR | CR4_OSXMMEXCPT);
}

void fpu_clear(struct fpu_state *state)
{
    memset(state, 0, sizeof(*state));
    *(uint16_t *)&state->registers[X87_CONTROL] = X87_CONTROL_USUAL;
    *(uint32_t *)&state->registers[SSE_CONTROL] = SSE_CONTROL_USUAL;
}

void fpu_switch(struct fpu_state *previous, const struct fpu_state *next)
{
    if (previous)
        __asm__ volatile("fxsave64 %0" : "=m"(*previous));
    if (next)
        __asm__ volatile("fxrstor64 %0" : : "m"(*next));
}
