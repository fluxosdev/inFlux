#include "fs/cache.h"

#include "abi/errno.h"
#include "drivers/block.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/memory.h"
#include "mm/pmm.h"

#define BLOCK_SIZE  PAGE_SIZE
#define MAX_BLOCKS  1024 /* 4 MiB */
#define HASH_SIZE   256
#define RUN_BLOCKS  16   /* how many neighbours are transferred at once */
#define SPARE_FRAMES 256 /* below that, memory has better uses than a larger cache */

struct block {
    uint64_t number; /* its position on the disk, in blocks */
    uint64_t frame;  /* physical address of the contents */
    bool changed;
    struct block *next_in_hash;
    struct block *newer, *older; /* by when they were used last */
    struct block *next_changed;
};

struct cache {
    struct block_device *device;
    uint64_t size; /* of the disk */
    unsigned count;
    struct block *hash[HASH_SIZE];
    struct block *newest, *oldest;
    struct block *first_changed, *last_changed; /* in the order of the changes */
    bool partly_written; /* some changes since the last commit are on the disk */
    /* Buffers for transfers. There are two because making room for what was read can mean that
     * changes have to be written. */
    uint8_t loaded[RUN_BLOCKS * BLOCK_SIZE], stored[RUN_BLOCKS * BLOCK_SIZE];
};

static uint8_t *contents(const struct block *block)
{
    return phys_to_virt(block->frame);
}

/* The last block can be cut off by the end of the disk. */
static size_t size_of_block(const struct cache *cache, uint64_t number)
{
    uint64_t left = cache->size - number * BLOCK_SIZE;
    return left < BLOCK_SIZE ? left : BLOCK_SIZE;
}

/* --- Bookkeeping ----------------------------------------------------------- */

static void link_as_newest(struct cache *cache, struct block *block)
{
    block->newer = NULL;
    block->older = cache->newest;
    if (cache->newest)
        cache->newest->newer = block;
    else
        cache->oldest = block;
    cache->newest = block;
}

static void unlink_by_age(struct cache *cache, struct block *block)
{
    if (block->newer)
        block->newer->older = block->older;
    else
        cache->newest = block->older;
    if (block->older)
        block->older->newer = block->newer;
    else
        cache->oldest = block->newer;
}

static struct block *find(struct cache *cache, uint64_t number)
{
    struct block *block = cache->hash[number % HASH_SIZE];
    while (block && block->number != number)
        block = block->next_in_hash;
    return block;
}

/* Take a block out of everything but the list of changes. */
static void remove(struct cache *cache, struct block *block)
{
    struct block **link = &cache->hash[block->number % HASH_SIZE];
    while (*link != block)
        link = &(*link)->next_in_hash;
    *link = block->next_in_hash;
    unlink_by_age(cache, block);
    cache->count--;
}

static void free_block(struct block *block)
{
    pmm_free(block->frame);
    kfree(block);
}

static struct block *allocate_block(struct cache *cache)
{
    if (cache->count >= MAX_BLOCKS || (cache->count > 0 && pmm_free_frames() < SPARE_FRAMES))
        return NULL;
    struct block *block = kmalloc(sizeof(*block));
    uint64_t frame = block ? pmm_alloc() : 0;
    if (!frame) {
        kfree(block);
        return NULL;
    }
    block->frame = frame;
    return block;
}

/* Take away the block that has not been used for the longest time, except for changed ones. */
static struct block *recycle_block(struct cache *cache)
{
    struct block *block = cache->oldest;
    while (block && block->changed)
        block = block->newer;
    if (block)
        remove(cache, block);
    return block;
}

/* Add a block that is not there yet, with undefined contents. */
static int add(struct cache *cache, uint64_t number, struct block **result)
{
    struct block *block = allocate_block(cache);
    if (!block)
        block = recycle_block(cache);
    if (!block && cache->first_changed) {
        int error = cache_commit(cache);
        if (error)
            return error;
        cache->partly_written = true;
        block = recycle_block(cache);
    }
    if (!block)
        return -ENOMEM;

    block->number = number;
    block->changed = false;
    block->next_in_hash = cache->hash[number % HASH_SIZE];
    cache->hash[number % HASH_SIZE] = block;
    link_as_newest(cache, block);
    cache->count++;
    *result = block;
    return 0;
}

static void mark_changed(struct cache *cache, struct block *block)
{
    if (block->changed)
        return;
    block->changed = true;
    block->next_changed = NULL;
    if (cache->last_changed)
        cache->last_changed->next_changed = block;
    else
        cache->first_changed = block;
    cache->last_changed = block;
}

/* --- Access ---------------------------------------------------------------- */

/* Read a missing block, along with those that follow up to `last` as long as they are missing
 * too. */
static int load(struct cache *cache, uint64_t number, uint64_t last, struct block **result)
{
    size_t count = 1, size = size_of_block(cache, number);
    while (count < RUN_BLOCKS && number + count <= last && !find(cache, number + count)) {
        size += size_of_block(cache, number + count);
        count++;
    }
    int error = block_read(cache->device, number * BLOCK_SIZE, cache->loaded, size);
    /* The one that is needed now comes last, so that none of the others can replace it. */
    while (count-- > 0 && !error) {
        error = add(cache, number + count, result);
        if (!error)
            memcpy(contents(*result), cache->loaded + count * BLOCK_SIZE,
                   size_of_block(cache, number + count));
    }
    return error;
}

/* Get a block. If the caller is going to replace all of it anyway, it is not read. */
static int get(struct cache *cache, uint64_t number, uint64_t last, bool replace,
               struct block **result)
{
    struct block *block = find(cache, number);
    if (!block)
        return replace ? add(cache, number, result) : load(cache, number, last, result);
    unlink_by_age(cache, block);
    link_as_newest(cache, block);
    *result = block;
    return 0;
}

static bool in_range(const struct cache *cache, uint64_t offset, uint64_t size)
{
    return offset <= cache->size && size <= cache->size - offset;
}

int cache_read(struct cache *cache, uint64_t offset, void *buffer, size_t size)
{
    if (!in_range(cache, offset, size))
        return -EIO;
    uint8_t *target = buffer;
    uint64_t last = size > 0 ? (offset + size - 1) / BLOCK_SIZE : 0;
    while (size > 0) {
        struct block *block;
        int error = get(cache, offset / BLOCK_SIZE, last, false, &block);
        if (error)
            return error;
        size_t within = offset % BLOCK_SIZE;
        size_t chunk = size < BLOCK_SIZE - within ? size : BLOCK_SIZE - within;
        memcpy(target, contents(block) + within, chunk);
        target += chunk;
        offset += chunk;
        size -= chunk;
    }
    return 0;
}

/* Write zeros if `source` is NULL. */
static int write(struct cache *cache, uint64_t offset, const uint8_t *source, uint64_t size)
{
    if (!in_range(cache, offset, size))
        return -EIO;
    while (size > 0) {
        uint64_t number = offset / BLOCK_SIZE;
        size_t within = offset % BLOCK_SIZE;
        size_t chunk = size < BLOCK_SIZE - within ? size : BLOCK_SIZE - within;
        struct block *block;
        int error = get(cache, number, number, chunk == size_of_block(cache, number), &block);
        if (error)
            return error;
        if (source) {
            memcpy(contents(block) + within, source, chunk);
            source += chunk;
        } else {
            memset(contents(block) + within, 0, chunk);
        }
        mark_changed(cache, block);
        offset += chunk;
        size -= chunk;
    }
    return 0;
}

int cache_write(struct cache *cache, uint64_t offset, const void *buffer, size_t size)
{
    return write(cache, offset, buffer, size);
}

int cache_write_zeros(struct cache *cache, uint64_t offset, uint64_t size)
{
    return write(cache, offset, NULL, size);
}

/* --- Changes --------------------------------------------------------------- */

/* Write the first changes, as many as have neighbouring places on the disk. */
static int write_run(struct cache *cache)
{
    uint64_t number = cache->first_changed->number;
    size_t count = 0, size = 0;
    struct block *end = cache->first_changed;
    while (end && count < RUN_BLOCKS && end->number == number + count) {
        size_t block_size = size_of_block(cache, end->number);
        memcpy(cache->stored + size, contents(end), block_size);
        size += block_size;
        count++;
        end = end->next_changed;
    }
    int error = block_write(cache->device, number * BLOCK_SIZE, cache->stored, size);
    if (error)
        return error;
    while (cache->first_changed != end) {
        cache->first_changed->changed = false;
        cache->first_changed = cache->first_changed->next_changed;
    }
    if (!end)
        cache->last_changed = NULL;
    return 0;
}

int cache_commit(struct cache *cache)
{
    while (cache->first_changed) {
        int error = write_run(cache);
        if (error) {
            cache->partly_written = true;
            return error;
        }
    }
    cache->partly_written = false;
    return 0;
}

bool cache_discard(struct cache *cache)
{
    while (cache->first_changed) {
        struct block *block = cache->first_changed;
        cache->first_changed = block->next_changed;
        remove(cache, block);
        free_block(block);
    }
    cache->last_changed = NULL;
    bool complete = !cache->partly_written;
    cache->partly_written = false;
    return complete;
}

/* --- Creation -------------------------------------------------------------- */

struct cache *cache_create(struct block_device *device)
{
    struct cache *cache = kmalloc(sizeof(*cache));
    if (!cache)
        return NULL;
    memset(cache, 0, sizeof(*cache));
    cache->device = device;
    cache->size = block_size(device);
    return cache;
}

void cache_destroy(struct cache *cache)
{
    while (cache->newest) {
        struct block *block = cache->newest;
        remove(cache, block);
        free_block(block);
    }
    kfree(cache);
}
