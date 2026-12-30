#include <influx.h>

/*
 * malloc and free. Free blocks are in a list sorted by address, so that neighbours can be merged.
 * The first one that is large enough is used.
 */

struct block {
    size_t size; /* with this header, a multiple of 16 */
    struct block *next; /* only used while it is free */
};

_Static_assert(sizeof(struct block) == 16, "blocks have to stay aligned");

#define MIN_GROWTH 0x10000ul

int64_t system_call(uint64_t number, uint64_t a, uint64_t b, uint64_t c, uint64_t d);

static struct block *free_blocks;

static struct block *end_of(struct block *block)
{
    return (struct block *)((char *)block + block->size);
}

void free(void *pointer)
{
    if (!pointer)
        return;
    struct block *block = (struct block *)pointer - 1;
    struct block *below = NULL, *above = free_blocks;
    while (above && above < block) {
        below = above;
        above = above->next;
    }

    block->next = above;
    if (above && end_of(block) == above) {
        block->size += above->size;
        block->next = above->next;
    }
    if (!below) {
        free_blocks = block;
    } else if (end_of(below) == block) {
        below->size += block->size;
        below->next = block->next;
    } else {
        below->next = block;
    }
}

/* Get more memory from the kernel, as a free block. */
static bool grow(size_t size)
{
    if (size < MIN_GROWTH)
        size = MIN_GROWTH;
    size = (size + 0xFFF) & ~0xFFFul;
    int64_t address = system_call(SYS_GROW, size, 0, 0, 0);
    if (address < 0)
        return false;
    struct block *block = (struct block *)address;
    block->size = size;
    free(block + 1);
    return true;
}

static void *take(size_t size)
{
    for (struct block **link = &free_blocks; *link; link = &(*link)->next) {
        struct block *block = *link;
        if (block->size < size)
            continue;
        if (block->size - size > sizeof(struct block)) {
            struct block *rest = (struct block *)((char *)block + size);
            *rest = (struct block){ block->size - size, block->next };
            block->size = size;
            *link = rest;
        } else {
            *link = block->next;
        }
        return block + 1;
    }
    return NULL;
}

void *malloc(size_t size)
{
    if (size > PTRDIFF_MAX / 2) /* this also keeps the sums from overflowing */
        return NULL;
    size = ((size + 15) & ~15ul) + sizeof(struct block);
    void *result = take(size);
    if (!result && grow(size))
        result = take(size);
    return result;
}
