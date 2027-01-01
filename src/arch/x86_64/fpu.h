#pragma once

#include <stdint.h>

/*
 * The registers for floating-point numbers: those of the x87 and of SSE. Only programs use them. The
 * kernel is compiled without, so it only has to exchange them when it switches from one program to
 * another. AVX stays off, as its registers would need more room.
 */

struct fpu_state {
    uint8_t registers[512];
} __attribute__((aligned(16)));

/* Let programs use these registers. */
void fpu_init(void);

/* What a program starts with: all registers are zero, and errors do not cause exceptions. */
void fpu_clear(struct fpu_state *state);

/* Keep the registers in `previous` and load them from `next`. Both can be NULL, for threads that do
 * not use them. */
void fpu_switch(struct fpu_state *previous, const struct fpu_state *next);
