#include "abi/errno.h"
#include "drivers/block.h"
#include "fs/cache.h"
#include "fs/fat32/volume.h"
#include "lib/kprintf.h"
#include "mm/heap.h"

int fat_report_damage(struct volume *volume)
{
    if (!volume->damage_reported)
        kprintf("fat32: %s is damaged and should be repaired, for example with fsck.fat\n",
                volume->device->name);
    volume->damage_reported = true;
    return -EIO;
}

bool fat_is_cluster(const struct volume *volume, uint32_t cluster)
{
    return cluster >= FIRST_CLUSTER && cluster < volume->end_cluster;
}

uint64_t fat_cluster_position(const struct volume *volume, uint32_t cluster)
{
    return volume->data_start + (uint64_t)(cluster - FIRST_CLUSTER) * volume->cluster_size;
}

/* --- The table ------------------------------------------------------------- */

static uint64_t entry_position(const struct volume *volume, unsigned copy, uint32_t cluster)
{
    return volume->fat_start + copy * volume->fat_size + (uint64_t)cluster * sizeof(uint32_t);
}

static int read_entry(struct volume *volume, uint32_t cluster, uint32_t *value)
{
    int error = cache_read(volume->cache, entry_position(volume, volume->first_fat, cluster),
                           value, sizeof(*value));
    *value &= ENTRY_MASK;
    return error;
}

static int write_entry(struct volume *volume, uint32_t cluster, uint32_t value)
{
    uint32_t old;
    int error = cache_read(volume->cache, entry_position(volume, volume->first_fat, cluster),
                           &old, sizeof(old));
    value |= old & ~ENTRY_MASK;
    for (unsigned copy = volume->first_fat; copy <= volume->last_fat && !error; copy++)
        error = cache_write(volume->cache, entry_position(volume, copy, cluster), &value,
                            sizeof(value));
    return error;
}

/* Gives 0 at the end of a chain. */
static int find_next(struct volume *volume, uint32_t cluster, uint32_t *next)
{
    int error = read_entry(volume, cluster, next);
    if (error)
        return error;
    if (*next >= ENTRY_END)
        *next = 0;
    else if (!fat_is_cluster(volume, *next))
        return fat_report_damage(volume);
    return 0;
}

/* --- Chains ---------------------------------------------------------------- */

int fat_chain_find(struct volume *volume, struct chain *chain, uint32_t index,
                   uint32_t *cluster)
{
    struct chain place = *chain;
    if (!place.cluster || place.index > index) {
        place.index = 0;
        place.cluster = place.first;
    }
    while (place.cluster && place.index < index) {
        int error = find_next(volume, place.cluster, &place.cluster);
        if (error)
            return error;
        place.index++;
    }
    if (place.cluster)
        *chain = place;
    *cluster = place.cluster;
    return 0;
}

int fat_chain_find_end(struct volume *volume, struct chain *chain)
{
    if (!chain->cluster) {
        chain->index = 0;
        chain->cluster = chain->first;
    }
    while (chain->cluster) {
        uint32_t next;
        int error = find_next(volume, chain->cluster, &next);
        if (error)
            return error;
        if (!next)
            break;
        chain->cluster = next;
        if (++chain->index >= volume->cluster_count) /* it goes round in circles */
            return fat_report_damage(volume);
    }
    return 0;
}

/* Look for a free cluster in [start, end). Gives 0 if there is none. */
static int find_free(struct volume *volume, uint32_t start, uint32_t end, uint32_t *cluster)
{
    uint32_t entries[128];
    *cluster = 0;
    while (start < end) {
        uint32_t count = end - start;
        if (count > sizeof(entries) / sizeof(entries[0]))
            count = sizeof(entries) / sizeof(entries[0]);
        int error = cache_read(volume->cache, entry_position(volume, volume->first_fat, start),
                               entries, count * sizeof(entries[0]));
        if (error)
            return error;
        for (uint32_t i = 0; i < count; i++) {
            if ((entries[i] & ENTRY_MASK) == ENTRY_FREE) {
                *cluster = start + i;
                return 0;
            }
        }
        start += count;
    }
    return 0;
}

int fat_chain_append(struct volume *volume, struct chain *chain)
{
    if (volume->free_clusters == 0)
        return -ENOSPC;
    int error = fat_chain_find_end(volume, chain);
    if (error)
        return error;

    /* It is best to have the clusters of a file next to each other. */
    uint32_t last = chain->cluster, new;
    uint32_t start = last ? last + 1 : volume->next_free;
    error = find_free(volume, start, volume->end_cluster, &new);
    if (!error && !new)
        error = find_free(volume, FIRST_CLUSTER, start, &new);
    if (!error && !new)
        error = -ENOSPC;
    if (!error)
        error = write_entry(volume, new, ENTRY_LAST);
    if (!error && last)
        error = write_entry(volume, last, new);
    if (error)
        return error;

    volume->free_clusters--;
    volume->next_free = new + 1 < volume->end_cluster ? new + 1 : FIRST_CLUSTER;
    if (last) {
        chain->index++;
    } else {
        chain->first = new;
        chain->index = 0;
    }
    chain->cluster = new;
    return 0;
}

int fat_free_chain(struct volume *volume, uint32_t first)
{
    uint32_t cluster = first;
    while (fat_is_cluster(volume, cluster)) {
        uint32_t next;
        int error = read_entry(volume, cluster, &next);
        if (error)
            return error;
        if (next == ENTRY_FREE) {
            /* The damage does not matter any more, now that the chain goes away. */
            fat_report_damage(volume);
            return 0;
        }
        error = write_entry(volume, cluster, ENTRY_FREE);
        if (error)
            return error;
        volume->free_clusters++;
        cluster = next;
    }
    return 0;
}

/* --- Free space ------------------------------------------------------------ */

int fat_count_free(struct volume *volume)
{
    enum { COUNT = 0x4000 };
    uint32_t *entries = kmalloc(COUNT * sizeof(*entries));
    if (!entries)
        return -ENOMEM;
    int error = 0;
    volume->free_clusters = 0;
    for (uint32_t cluster = FIRST_CLUSTER; cluster < volume->end_cluster && !error;) {
        uint32_t count = volume->end_cluster - cluster;
        if (count > COUNT)
            count = COUNT;
        error = cache_read(volume->cache, entry_position(volume, volume->first_fat, cluster),
                           entries, count * sizeof(*entries));
        for (uint32_t i = 0; i < count && !error; i++)
            volume->free_clusters += (entries[i] & ENTRY_MASK) == ENTRY_FREE;
        cluster += count;
    }
    kfree(entries);
    return error;
}

int fat_write_info(struct volume *volume)
{
    if (!volume->info)
        return 0;
    const uint32_t values[2] = { volume->free_clusters, volume->next_free };
    return cache_write(volume->cache, volume->info + INFO_FREE_CLUSTERS_OFFSET, values,
                       sizeof(values));
}
