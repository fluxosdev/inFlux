#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct block_device;
struct cache;

/*
 * Keeps in memory what was used last of a disk, and collects changes until they are complete.
 *
 * Changes only reach the disk with cache_commit(), and do so in the order in which they were
 * made. A file system that first makes a change that is harmless on its own, such as reserving
 * space, and then the one that relies on it, therefore stays intact even if the power fails in
 * between.
 *
 * Positions and sizes are in bytes and need no alignment. Functions return 0 or a negated error
 * number. The caller has to make sure that only one thread at a time uses a cache.
 */

/* Returns NULL if memory is exhausted. The disk must be open. */
struct cache *cache_create(struct block_device *device);

/* Changes that have not been committed are lost. */
void cache_destroy(struct cache *cache);

int cache_read(struct cache *cache, uint64_t offset, void *buffer, size_t size);
int cache_write(struct cache *cache, uint64_t offset, const void *buffer, size_t size);
int cache_write_zeros(struct cache *cache, uint64_t offset, uint64_t size);

/* Write all changes to the disk. If that fails, part of them can be there. */
int cache_commit(struct cache *cache);

/* Forget all changes since the last commit. Returns false if some of them are on the disk
 * already, either because a commit has failed or because there was no room to keep them all. */
bool cache_discard(struct cache *cache);
