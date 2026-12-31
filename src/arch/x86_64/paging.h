#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * 4-level page table manipulation. `root` is the physical address of a PML4.
 * Mappings are readable, supervisor-only, executable and write-back cached unless
 * flags say otherwise.
 */
enum page_flags {
    PAGE_WRITE = 1 << 0,
    PAGE_USER = 1 << 1,
    PAGE_NOEXEC = 1 << 2,
    PAGE_WRITE_COMBINING = 1 << 3,
    PAGE_UNCACHED = 1 << 4,
};

/* Allocate an empty PML4. Returns 0 if memory is exhausted. */
uint64_t paging_create_root(void);

/* Make sure that the PML4 entry covering `virt` exists. Returns false if memory is
 * exhausted. */
bool paging_reserve(uint64_t root, uint64_t virt);

/* Allocate a PML4 for a process. Its upper half is shared with `kernel_root`: changes
 * there show up in it, except for PML4 entries that did not exist yet. */
uint64_t paging_create_user_root(uint64_t kernel_root);

/* Free a PML4 for a process, with all page tables and frames of its lower half. */
void paging_destroy_user_root(uint64_t root);

/* Map one page of `size` PAGE_SIZE or LARGE_PAGE_SIZE. The address must not be
 * mapped yet. Returns false if there is no memory for a page table. */
bool paging_map(uint64_t root, uint64_t virt, uint64_t phys, uint64_t size, unsigned flags);

/* Remove a PAGE_SIZE mapping and return the physical address it pointed to. Page tables
 * are kept, even when they become empty. */
uint64_t paging_unmap(uint64_t root, uint64_t virt);

/* Free the last page table on the way to `virt`, unless it is needed for other addresses. */
void paging_free_table(uint64_t root, uint64_t virt);

/* Look up what `virt` maps to and, unless `flags` is NULL, how. Returns false if it is not
 * mapped. */
bool paging_translate(uint64_t root, uint64_t virt, uint64_t *phys, unsigned *flags);

/* How many frames the page tables themselves take up, including the PML4. */
size_t paging_count_tables(uint64_t root);

void paging_activate(uint64_t root);
