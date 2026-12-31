#include "mm/pmm.h"

#include <stdbool.h>

#include "kernel/boot.h"
#include "kernel/panic.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/memory.h"
#include "proc/spinlock.h"

#define BITS_PER_WORD 64

uint64_t hhdm_offset;

/* Protects everything below once other threads can run. */
static struct spinlock lock;

/* One bit per frame from physical address 0 up; set means "not available". */
static uint64_t *bitmap;
static size_t bitmap_words;
static size_t free_frames;
static size_t total_frames;
static size_t search_start; /* every word below this one is full */

static bool is_set(size_t frame)
{
    return bitmap[frame / BITS_PER_WORD] >> (frame % BITS_PER_WORD) & 1;
}

static void mark_used(size_t frame)
{
    bitmap[frame / BITS_PER_WORD] |= 1ull << (frame % BITS_PER_WORD);
    free_frames--;
}

static void mark_free(size_t frame)
{
    size_t word = frame / BITS_PER_WORD;
    bitmap[word] &= ~(1ull << (frame % BITS_PER_WORD));
    free_frames++;
    if (word < search_start)
        search_start = word;
}

static void add_region(const struct limine_memmap_entry *entry)
{
    size_t first = entry->base / PAGE_SIZE;
    size_t end = first + entry->length / PAGE_SIZE;
    /* Frame 0 is never handed out, so that 0 can mean "no memory". */
    for (size_t frame = first ? first : 1; frame < end; frame++)
        mark_free(frame);
}

void pmm_init(const struct boot_info *boot)
{
    hhdm_offset = boot->hhdm_offset;

    uint64_t top = 0;
    for (size_t i = 0; i < boot->memmap_count; i++) {
        const struct limine_memmap_entry *entry = &boot->memmap[i];
        if (entry->type == LIMINE_MEMMAP_USABLE ||
            entry->type == LIMINE_MEMMAP_BOOTLOADER_RECLAIMABLE ||
            entry->type == LIMINE_MEMMAP_EXECUTABLE_AND_MODULES) {
            top = entry->base + entry->length; /* entries are sorted by address */
            total_frames += entry->length / PAGE_SIZE;
        }
    }

    bitmap_words = align_up(top / PAGE_SIZE, BITS_PER_WORD) / BITS_PER_WORD;
    uint64_t bitmap_bytes = align_up(bitmap_words * sizeof(uint64_t), PAGE_SIZE);

    /* The bitmap lives in the first usable region with room for it. */
    uint64_t bitmap_phys = 0;
    for (size_t i = 0; i < boot->memmap_count && !bitmap_phys; i++) {
        const struct limine_memmap_entry *entry = &boot->memmap[i];
        uint64_t base = entry->base ? entry->base : PAGE_SIZE;
        if (entry->type == LIMINE_MEMMAP_USABLE &&
            base + bitmap_bytes <= entry->base + entry->length)
            bitmap_phys = base;
    }
    if (!bitmap_phys)
        panic("pmm: no room for a %lu-byte frame bitmap", bitmap_bytes);

    bitmap = phys_to_virt(bitmap_phys);
    memset(bitmap, 0xFF, bitmap_bytes);

    for (size_t i = 0; i < boot->memmap_count; i++) {
        if (boot->memmap[i].type == LIMINE_MEMMAP_USABLE)
            add_region(&boot->memmap[i]);
    }
    for (uint64_t offset = 0; offset < bitmap_bytes; offset += PAGE_SIZE)
        mark_used((bitmap_phys + offset) / PAGE_SIZE);

    kprintf("pmm: %lu MiB free, tracking frames up to %#lx, bitmap %lu KiB at %#lx\n",
            free_frames * PAGE_SIZE >> 20, top, bitmap_bytes >> 10, bitmap_phys);
}

void pmm_reclaim_bootloader(const struct boot_info *boot)
{
    size_t before = free_frames;
    for (size_t i = 0; i < boot->memmap_count; i++) {
        if (boot->memmap[i].type == LIMINE_MEMMAP_BOOTLOADER_RECLAIMABLE)
            add_region(&boot->memmap[i]);
    }
    kprintf("pmm: reclaimed %lu KiB from the bootloader, %lu MiB free\n",
            (free_frames - before) * PAGE_SIZE >> 10, free_frames * PAGE_SIZE >> 20);
}

void pmm_reclaim_module(uint64_t phys, uint64_t size)
{
    for (uint64_t offset = 0; offset < size; offset += PAGE_SIZE)
        pmm_free(phys + offset);
}

uint64_t pmm_alloc(void)
{
    uint64_t phys = 0;
    uint64_t flags = spin_lock(&lock);
    while (search_start < bitmap_words && bitmap[search_start] == UINT64_MAX)
        search_start++;
    if (search_start < bitmap_words) {
        uint64_t available = ~bitmap[search_start];
        size_t frame = search_start * BITS_PER_WORD + (size_t)__builtin_ctzll(available);
        mark_used(frame);
        phys = frame * PAGE_SIZE;
    }
    spin_unlock(&lock, flags);
    return phys;
}

void pmm_free(uint64_t phys)
{
    size_t frame = phys / PAGE_SIZE;
    if (phys % PAGE_SIZE != 0 || frame == 0 || frame >= bitmap_words * BITS_PER_WORD)
        panic("pmm: freeing invalid frame %#lx", phys);

    uint64_t flags = spin_lock(&lock);
    if (!is_set(frame))
        panic("pmm: double free of frame %#lx", phys);
    mark_free(frame);
    spin_unlock(&lock, flags);
}

size_t pmm_free_frames(void)
{
    return free_frames;
}

size_t pmm_total_frames(void)
{
    return total_frames;
}
