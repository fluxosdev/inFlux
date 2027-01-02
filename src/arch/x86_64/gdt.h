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

#define IST_STACK_SIZE 16384

/* Added to a selector to use it in ring 3. */
#define SELECTOR_RING3 3

struct tss {
    uint32_t reserved0;
    uint64_t rsp[3]; /* stacks loaded on a privilege change to ring 0-2 */
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;
} __attribute__((packed));

_Static_assert(sizeof(struct tss) == 104, "TSS layout is fixed by hardware");

struct gdt {
    uint64_t null;
    uint64_t kernel_code;
    uint64_t kernel_data;
    uint64_t user_data;
    uint64_t user_code;
    uint64_t tss_low; /* a TSS descriptor takes two slots in long mode */
    uint64_t tss_high;
} __attribute__((packed));

/* Each CPU needs its own, because of the stacks. */
struct cpu_tables {
    struct tss tss __attribute__((aligned(128))); /* must not cross the end of a page */
    struct gdt gdt __attribute__((aligned(16)));
};

struct cpu;

/* Load the tables of the running CPU, and have GS lead to `cpu`. */
void gdt_init(struct cpu *cpu);

/* Set the stack this CPU switches to when an interrupt arrives in user mode. */
void gdt_set_kernel_stack(uint64_t top);
