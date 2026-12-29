#include "arch/x86_64/gdt.h"

#include <stdint.h>

#define IST_STACK_SIZE 16384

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

_Static_assert(__builtin_offsetof(struct gdt, kernel_code) == GDT_KERNEL_CODE, "selector");
_Static_assert(__builtin_offsetof(struct gdt, kernel_data) == GDT_KERNEL_DATA, "selector");
_Static_assert(__builtin_offsetof(struct gdt, user_data) == GDT_USER_DATA, "selector");
_Static_assert(__builtin_offsetof(struct gdt, user_code) == GDT_USER_CODE, "selector");
_Static_assert(__builtin_offsetof(struct gdt, tss_low) == GDT_TSS, "selector");

struct gdt_pointer {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

/* gdt_load.asm */
void gdt_load(const struct gdt_pointer *pointer, uint64_t code_selector,
              uint64_t data_selector, uint64_t tss_selector);

/* Base and limit are ignored for code/data in long mode; the rest is
 * present | DPL | code/data | accessed, plus L for 64-bit code. */
static struct gdt gdt __attribute__((aligned(16))) = {
    .kernel_code = 0x00AF9B000000FFFF,
    .kernel_data = 0x00CF93000000FFFF,
    .user_data   = 0x00CFF3000000FFFF,
    .user_code   = 0x00AFFB000000FFFF,
};

static struct tss tss __attribute__((aligned(16)));
static uint8_t ist_stacks[IST_COUNT][IST_STACK_SIZE] __attribute__((aligned(16)));

void gdt_init(void)
{
    /* These exceptions can strike while the current stack is unusable, so each
     * gets a known-good stack of its own. */
    for (int i = 0; i < IST_COUNT; i++)
        tss.ist[i] = (uint64_t)&ist_stacks[i][IST_STACK_SIZE];
    tss.iomap_base = sizeof(tss); /* no I/O permission bitmap */

    uint64_t base = (uint64_t)&tss;
    uint64_t limit = sizeof(tss) - 1;
    gdt.tss_low = (limit & 0xFFFF)
                | (base & 0xFFFFFF) << 16
                | 0x89ull << 40 /* present, available 64-bit TSS */
                | ((limit >> 16) & 0xF) << 48
                | ((base >> 24) & 0xFF) << 56;
    gdt.tss_high = base >> 32;

    struct gdt_pointer pointer = {
        .limit = sizeof(gdt) - 1,
        .base = (uint64_t)&gdt,
    };
    gdt_load(&pointer, GDT_KERNEL_CODE, GDT_KERNEL_DATA, GDT_TSS);
}

void gdt_set_kernel_stack(uint64_t top)
{
    tss.rsp[0] = top;
}
