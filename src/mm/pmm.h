#pragma once

#include <stddef.h>
#include <stdint.h>

struct boot_info;

/* Physical memory manager: hands out 4 KiB page frames. */
void pmm_init(const struct boot_info *boot);

/* Take over the memory the bootloader was using. Its page tables, GDT, stack and
 * protocol responses must no longer be in use. */
void pmm_reclaim_bootloader(const struct boot_info *boot);

/* Hand over the frames of a boot module that is no longer needed. */
void pmm_reclaim_module(uint64_t phys, uint64_t size);

/* Allocate a frame and return its physical address, or 0 if memory is exhausted.
 * The contents are undefined. */
uint64_t pmm_alloc(void);

void pmm_free(uint64_t phys);

size_t pmm_free_frames(void);

/* All frames that there are, including those with the kernel itself. */
size_t pmm_total_frames(void);
