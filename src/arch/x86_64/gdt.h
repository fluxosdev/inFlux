#pragma once

#include <stdint.h>

/*
 * Selector order is dictated by SYSCALL/SYSRET, which derive selectors from the
 * STAR MSR by fixed offsets: kernel data must follow kernel code, and user code
 * must follow user data.
 */
#define GDT_KERNEL_CODE 0x08
#define GDT_KERNEL_DATA 0x10
#define GDT_USER_DATA   0x18
#define GDT_USER_CODE   0x20
#define GDT_TSS         0x28

/* Interrupt Stack Table slots (1-based, 0 means "do not switch stacks"). */
#define IST_NONE          0
#define IST_DOUBLE_FAULT  1
#define IST_NMI           2
#define IST_MACHINE_CHECK 3
#define IST_COUNT         3

/* Added to a selector to use it in ring 3. */
#define SELECTOR_RING3 3

void gdt_init(void);

/* Set the stack the CPU switches to when an interrupt arrives in user mode. */
void gdt_set_kernel_stack(uint64_t top);
