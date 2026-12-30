#pragma once

#include <stdint.h>

#define PAGE_SIZE       0x1000ul
#define LARGE_PAGE_SIZE 0x200000ul

/*
 * Address space:
 *   0x0000000000010000  programs; what lies below stays unmapped to catch null pointers
 *   0x00007ffffffcf000  user stack: 64 KiB, and above that up to 128 KiB for the arguments of
 *                       the program. If they take less, the stack starts higher up.
 *   0x00007ffffffff000  end of user space. The page above it is left out because SYSRET
 *                       misbehaves when returning to the very end of the lower half.
 *   0xffff800000000000  higher-half direct map (HHDM) of physical memory; the
 *                       exact base is chosen by the bootloader
 *   0xffffc00000000000  kernel heap
 *   0xffffc08000000000  kernel thread stacks
 *   0xffffc10000000000  registers of devices
 *   0xffffffff80000000  kernel image
 */
#define USER_BASE           0x0000000000010000ul
#define USER_END            0x00007FFFFFFFF000ul
#define USER_ARGUMENTS_SIZE 0x20000ul
#define USER_STACK_SIZE     0x10000ul
#define USER_STACK_BASE     (USER_END - USER_ARGUMENTS_SIZE - USER_STACK_SIZE)

/* Programs, and the memory that they allocate after that, end below the stack, with an unmapped
 * page in between. */
#define USER_PROGRAM_END (USER_STACK_BASE - PAGE_SIZE)

#define KERNEL_HEAP_BASE 0xFFFFC00000000000ul
#define KERNEL_HEAP_SIZE 0x0000008000000000ul /* 512 GiB: one PML4 entry */

#define KERNEL_STACKS_BASE 0xFFFFC08000000000ul
#define KERNEL_STACKS_SIZE 0x0000008000000000ul

#define KERNEL_DEVICES_BASE 0xFFFFC10000000000ul
#define KERNEL_DEVICES_SIZE 0x0000008000000000ul

/* Virtual address at which physical address 0 is mapped. Set by pmm_init(). */
extern uint64_t hhdm_offset;

static inline void *phys_to_virt(uint64_t phys)
{
    return (void *)(phys + hhdm_offset);
}

/* `alignment` must be a power of two. */
static inline uint64_t align_down(uint64_t value, uint64_t alignment)
{
    return value & ~(alignment - 1);
}

static inline uint64_t align_up(uint64_t value, uint64_t alignment)
{
    return align_down(value + alignment - 1, alignment);
}
