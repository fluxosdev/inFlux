#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "arch/x86_64/paging.h"
#include "proc/spinlock.h"

struct boot_info;

struct address_space {
    uint64_t root; /* physical address of the top-level page table; must come first */
    struct spinlock lock; /* protects the page tables */
    uint64_t pages; /* how many vmm_alloc() has mapped in it */
};

extern struct address_space kernel_space;

/* Build the kernel's own page tables and switch to them. */
void vmm_init(const struct boot_info *boot);

/* Create an address space for a process. The kernel is mapped in it, but not accessible to
 * user mode. Returns false if memory is exhausted. */
bool address_space_create(struct address_space *space);

/* Free an address space and all its user memory. It must not be in use. */
void address_space_destroy(struct address_space *space);

/* Back [virt, virt + size) with newly allocated frames, whose contents are zero if PAGE_USER
 * is set, and undefined otherwise. Both must be page-aligned. Returns false and leaves
 * nothing mapped if memory runs out. */
bool vmm_alloc(struct address_space *space, uint64_t virt, uint64_t size, unsigned flags);

/* Undo vmm_alloc(). */
void vmm_free(struct address_space *space, uint64_t virt, uint64_t size);

/* The same, and also free the page tables that are empty then. This is only for processes. */
void vmm_free_with_tables(struct address_space *space, uint64_t virt, uint64_t size);

/* Make the registers of a device accessible to the kernel, for ever. Returns NULL if memory is
 * exhausted. */
volatile void *vmm_map_device(uint64_t phys, uint64_t size);

/* The same for the memory of a graphics card, where the order of what is written does not matter,
 * so that it is faster. */
void *vmm_map_picture(uint64_t phys, uint64_t size);
