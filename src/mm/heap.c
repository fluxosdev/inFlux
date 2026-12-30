#include "mm/heap.h"

#include <stdint.h>

#include "kernel/panic.h"
#include "mm/memory.h"
#include "mm/vmm.h"
#include "proc/spinlock.h"

/*
 * A first-fit free-list allocator. The heap is one contiguous virtual range that
 * grows on demand and is tiled by blocks, each a header followed by its payload.
 * Adjacent free blocks are always merged. Memory is not given back to the PMM.
 */

#define ALIGNMENT   16
#define MIN_GROWTH  0x10000ull
#define HEAP_LIMIT  (KERNEL_HEAP_BASE + KERNEL_HEAP_SIZE)

/* Unlikely bit patterns, so that a stray write over a header is noticed. */
#define STATE_USED 0xA110CA7EDB10C000ull
#define STATE_FREE 0xF4EEF4EEDB10C000ull

struct block {
    struct block *below; /* physically preceding block, NULL for the first */
    size_t size;         /* payload bytes, a multiple of ALIGNMENT */
    uint64_t state;
} __attribute__((aligned(ALIGNMENT)));

/* Kept in the payload of free blocks. */
struct free_links {
    struct block *previous;
    struct block *next;
};

#define MIN_PAYLOAD sizeof(struct free_links)

_Static_assert(sizeof(struct block) % ALIGNMENT == 0, "payloads must stay aligned");
_Static_assert(MIN_PAYLOAD % ALIGNMENT == 0, "payload sizes must stay aligned");

static struct spinlock lock; /* protects everything below, and the blocks */
static uint64_t heap_end = KERNEL_HEAP_BASE;
static struct block *top_block; /* the one that ends at heap_end */
static struct block *free_list;

static struct free_links *links(struct block *block)
{
    return (struct free_links *)(block + 1);
}

static struct block *block_above(struct block *block)
{
    if (block == top_block)
        return NULL;
    return (struct block *)((uint8_t *)(block + 1) + block->size);
}

static void free_list_insert(struct block *block)
{
    block->state = STATE_FREE;
    *links(block) = (struct free_links){ .previous = NULL, .next = free_list };
    if (free_list)
        links(free_list)->previous = block;
    free_list = block;
}

static void free_list_remove(struct block *block)
{
    struct free_links *own = links(block);
    if (own->previous)
        links(own->previous)->next = own->next;
    else
        free_list = own->next;
    if (own->next)
        links(own->next)->previous = own->previous;
}

/* Make `block` absorb the block right above it. */
static void absorb_above(struct block *block)
{
    struct block *above = block_above(block);
    struct block *beyond = block_above(above);
    block->size += sizeof(struct block) + above->size;
    if (beyond)
        beyond->below = block;
    else
        top_block = block;
}

/* Put a block that is on no list onto the free list, merged with its neighbours. */
static void release(struct block *block)
{
    block->state = STATE_FREE; /* also marks it for good if it gets absorbed */

    struct block *above = block_above(block);
    if (above && above->state == STATE_FREE) {
        free_list_remove(above);
        absorb_above(block);
    }
    struct block *below = block->below;
    if (below && below->state == STATE_FREE) {
        free_list_remove(below);
        absorb_above(below);
        block = below;
    }
    free_list_insert(block);
}

/* Shrink `block` to `size` bytes, releasing the rest if it can form a block. */
static void trim(struct block *block, size_t size)
{
    if (block->size - size < sizeof(struct block) + MIN_PAYLOAD)
        return;

    struct block *rest = (struct block *)((uint8_t *)(block + 1) + size);
    struct block *above = block_above(block);
    rest->below = block;
    rest->size = block->size - size - sizeof(struct block);
    block->size = size;
    if (above)
        above->below = rest;
    else
        top_block = rest;
    release(rest);
}

/* Extend the heap so that a free block of at least `size` bytes exists. */
static bool grow(size_t size)
{
    uint64_t bytes = align_up(size + sizeof(struct block), PAGE_SIZE);
    if (bytes < MIN_GROWTH)
        bytes = MIN_GROWTH;
    if (bytes > HEAP_LIMIT - heap_end)
        return false;
    if (!vmm_alloc(&kernel_space, heap_end, bytes, PAGE_WRITE | PAGE_NOEXEC))
        return false;

    struct block *block = (struct block *)heap_end;
    block->below = top_block;
    block->size = bytes - sizeof(struct block);
    top_block = block;
    heap_end += bytes;
    release(block);
    return true;
}

static struct block *find_free(size_t size)
{
    for (struct block *block = free_list; block; block = links(block)->next) {
        if (block->size >= size)
            return block;
    }
    return NULL;
}

void *kmalloc(size_t size)
{
    if (size > KERNEL_HEAP_SIZE) /* also keeps the arithmetic from overflowing */
        return NULL;
    size = align_up(size, ALIGNMENT);
    if (size < MIN_PAYLOAD)
        size = MIN_PAYLOAD;

    uint64_t flags = spin_lock(&lock);
    struct block *block = find_free(size);
    if (!block && grow(size))
        block = find_free(size);
    if (block) {
        free_list_remove(block);
        block->state = STATE_USED;
        trim(block, size);
    }
    spin_unlock(&lock, flags);
    return block ? block + 1 : NULL;
}

void kfree(void *pointer)
{
    if (!pointer)
        return;

    uint64_t flags = spin_lock(&lock);
    uint64_t address = (uint64_t)pointer;
    if (address < KERNEL_HEAP_BASE + sizeof(struct block) || address >= heap_end ||
        address % ALIGNMENT != 0)
        panic("heap: kfree(%p): not a heap pointer", pointer);

    struct block *block = (struct block *)pointer - 1;
    if (block->state == STATE_FREE)
        panic("heap: kfree(%p): double free", pointer);
    if (block->state != STATE_USED)
        panic("heap: kfree(%p): not an allocation, or its header was overwritten", pointer);

    /* Writing past the end of an allocation lands in the next header. */
    struct block *above = block_above(block);
    if (above && above->state != STATE_USED && above->state != STATE_FREE)
        panic("heap: kfree(%p): written past its end (%lu bytes)", pointer, block->size);

    release(block);
    spin_unlock(&lock, flags);
}

size_t heap_check(void)
{
    uint64_t flags = spin_lock(&lock);
    if (!top_block) {
        spin_unlock(&lock, flags);
        return 0;
    }

    size_t used_bytes = 0, free_blocks = 0;
    struct block *below = NULL;
    for (struct block *block = (struct block *)KERNEL_HEAP_BASE; block;
         block = block_above(block)) {
        if (block->state != STATE_USED && block->state != STATE_FREE)
            panic("heap: damaged header at %p", (void *)block);
        if (block->below != below)
            panic("heap: broken block chain at %p", (void *)block);
        if (block->state == STATE_FREE) {
            if (below && below->state == STATE_FREE)
                panic("heap: unmerged free blocks at %p", (void *)block);
            free_blocks++;
        } else {
            used_bytes += block->size;
        }
        below = block;
    }
    if ((uint64_t)(top_block + 1) + top_block->size != heap_end)
        panic("heap: blocks do not reach the end of the heap");

    for (struct block *block = free_list; block; block = links(block)->next)
        free_blocks--;
    if (free_blocks != 0)
        panic("heap: free list does not match the free blocks");
    spin_unlock(&lock, flags);
    return used_bytes;
}

size_t heap_size(void)
{
    uint64_t flags = spin_lock(&lock);
    size_t size = heap_end - KERNEL_HEAP_BASE;
    spin_unlock(&lock, flags);
    return size;
}
