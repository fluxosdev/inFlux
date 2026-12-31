#include "arch/x86_64/paging.h"

#include <stddef.h>

#include "arch/x86_64/cpu.h"
#include "kernel/panic.h"
#include "lib/string.h"
#include "mm/memory.h"
#include "mm/pmm.h"

#define PTE_PRESENT       (1ull << 0)
#define PTE_WRITE         (1ull << 1)
#define PTE_USER          (1ull << 2)
#define PTE_WRITE_THROUGH (1ull << 3)
#define PTE_CACHE_DISABLE (1ull << 4)
#define PTE_LARGE         (1ull << 7)  /* level 2 and 3 entries only */
#define PTE_PAT_4K        (1ull << 7)  /* the PAT bit moves with the page size */
#define PTE_PAT_LARGE     (1ull << 12)
#define PTE_NOEXEC        (1ull << 63)
#define PTE_ADDRESS       0x000FFFFFFFFFF000ull

#define LEVEL_PML4 4
#define LEVEL_PDPT 3
#define LEVEL_PD   2
#define LEVEL_PT   1

#define TABLE_ENTRIES     512
#define FIRST_KERNEL_ENTRY 256 /* in the PML4: the upper half */

static unsigned table_index(uint64_t virt, int level)
{
    return (virt >> (12 + 9 * (level - 1))) & 511;
}

static uint64_t allocate_table(void)
{
    uint64_t phys = pmm_alloc();
    if (phys)
        memset(phys_to_virt(phys), 0, PAGE_SIZE);
    return phys;
}

/* Find the entry for `virt` in the table at `level`, creating the tables above it
 * if `create` is set. Returns NULL if a table is missing and was not created. */
static uint64_t *find_entry(uint64_t root, uint64_t virt, int level, bool create, bool user)
{
    uint64_t *table = phys_to_virt(root);
    for (int current = LEVEL_PML4; current > level; current--) {
        uint64_t *entry = &table[table_index(virt, current)];
        if (!(*entry & PTE_PRESENT)) {
            if (!create)
                return NULL;
            uint64_t phys = allocate_table();
            if (!phys)
                return NULL;
            *entry = phys | PTE_PRESENT | PTE_WRITE;
        } else if (*entry & PTE_LARGE) {
            panic("paging: %#lx lies inside a large page", virt);
        }
        /* The CPU combines permissions over all levels, so the upper ones stay
         * permissive and the final entry decides. */
        if (user)
            *entry |= PTE_USER;
        table = phys_to_virt(*entry & PTE_ADDRESS);
    }
    return &table[table_index(virt, level)];
}

uint64_t paging_create_root(void)
{
    return allocate_table();
}

bool paging_reserve(uint64_t root, uint64_t virt)
{
    return find_entry(root, virt, LEVEL_PDPT, true, false) != NULL;
}

uint64_t paging_create_user_root(uint64_t kernel_root)
{
    uint64_t root = allocate_table();
    if (root) {
        uint64_t *entries = phys_to_virt(root);
        const uint64_t *kernel_entries = phys_to_virt(kernel_root);
        for (int i = FIRST_KERNEL_ENTRY; i < TABLE_ENTRIES; i++)
            entries[i] = kernel_entries[i];
    }
    return root;
}

/* Free a table and everything below it. User space has no large pages. */
static void free_table(uint64_t phys, int level)
{
    const uint64_t *table = phys_to_virt(phys);
    for (int i = 0; i < TABLE_ENTRIES; i++) {
        if (!(table[i] & PTE_PRESENT))
            continue;
        if (level == LEVEL_PT)
            pmm_free(table[i] & PTE_ADDRESS);
        else
            free_table(table[i] & PTE_ADDRESS, level - 1);
    }
    pmm_free(phys);
}

void paging_destroy_user_root(uint64_t root)
{
    const uint64_t *entries = phys_to_virt(root);
    for (int i = 0; i < FIRST_KERNEL_ENTRY; i++) {
        if (entries[i] & PTE_PRESENT)
            free_table(entries[i] & PTE_ADDRESS, LEVEL_PDPT);
    }
    pmm_free(root);
}

bool paging_map(uint64_t root, uint64_t virt, uint64_t phys, uint64_t size, unsigned flags)
{
    bool large = size == LARGE_PAGE_SIZE;
    if ((!large && size != PAGE_SIZE) || (virt | phys) % size != 0)
        panic("paging: bad mapping %#lx -> %#lx, size %#lx", virt, phys, size);

    uint64_t *entry = find_entry(root, virt, large ? LEVEL_PD : LEVEL_PT, true,
                                 flags & PAGE_USER);
    if (!entry)
        return false;
    if (*entry & PTE_PRESENT)
        panic("paging: %#lx is already mapped", virt);

    uint64_t value = phys | PTE_PRESENT;
    if (large)
        value |= PTE_LARGE;
    if (flags & PAGE_WRITE)
        value |= PTE_WRITE;
    if (flags & PAGE_USER)
        value |= PTE_USER;
    if (flags & PAGE_NOEXEC)
        value |= PTE_NOEXEC;
    if (flags & PAGE_WRITE_COMBINING) /* PAT entry 5, set up by the bootloader */
        value |= PTE_WRITE_THROUGH | (large ? PTE_PAT_LARGE : PTE_PAT_4K);
    if (flags & PAGE_UNCACHED) /* PAT entry 3, which always means this */
        value |= PTE_WRITE_THROUGH | PTE_CACHE_DISABLE;
    *entry = value; /* was not present, so there is no stale TLB entry to flush */
    return true;
}

uint64_t paging_unmap(uint64_t root, uint64_t virt)
{
    uint64_t *entry = find_entry(root, virt, LEVEL_PT, false, false);
    if (!entry || !(*entry & PTE_PRESENT))
        panic("paging: unmapping %#lx, which is not mapped", virt);
    uint64_t phys = *entry & PTE_ADDRESS;
    *entry = 0;
    invlpg(virt);
    return phys;
}

void paging_free_table(uint64_t root, uint64_t virt)
{
    uint64_t *entry = find_entry(root, virt, LEVEL_PD, false, false);
    if (!entry || !(*entry & PTE_PRESENT) || *entry & PTE_LARGE)
        return;
    uint64_t phys = *entry & PTE_ADDRESS;
    const uint64_t *table = phys_to_virt(phys);
    for (int i = 0; i < TABLE_ENTRIES; i++) {
        if (table[i] & PTE_PRESENT)
            return;
    }
    *entry = 0;
    invlpg(virt); /* this is also about the entries of upper tables that the CPU has kept */
    pmm_free(phys);
}

bool paging_translate(uint64_t root, uint64_t virt, uint64_t *phys, unsigned *flags)
{
    const uint64_t *table = phys_to_virt(root);
    for (int level = LEVEL_PML4;; level--) {
        uint64_t entry = table[table_index(virt, level)];
        if (!(entry & PTE_PRESENT))
            return false;
        if (level == LEVEL_PT || entry & PTE_LARGE) {
            uint64_t offset_mask = (PAGE_SIZE << (9 * (level - 1))) - 1;
            *phys = (entry & PTE_ADDRESS & ~offset_mask) | (virt & offset_mask);
            if (flags)
                *flags = (entry & PTE_WRITE ? PAGE_WRITE : 0) |
                         (entry & PTE_USER ? PAGE_USER : 0) |
                         (entry & PTE_NOEXEC ? PAGE_NOEXEC : 0);
            return true;
        }
        table = phys_to_virt(entry & PTE_ADDRESS);
    }
}

/* Count a table and everything below it. */
static size_t count_tables(uint64_t phys, int level)
{
    size_t count = 1;
    if (level == LEVEL_PT)
        return count;
    const uint64_t *table = phys_to_virt(phys);
    for (int i = 0; i < TABLE_ENTRIES; i++) {
        if (table[i] & PTE_PRESENT && !(table[i] & PTE_LARGE))
            count += count_tables(table[i] & PTE_ADDRESS, level - 1);
    }
    return count;
}

size_t paging_count_tables(uint64_t root)
{
    return count_tables(root, LEVEL_PML4);
}

void paging_activate(uint64_t root)
{
    write_cr3(root);
}
