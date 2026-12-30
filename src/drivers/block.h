#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/disk.h"

/*
 * Disks and their partitions, independent of the hardware. Functions return 0 on success and a
 * negated error number on failure, unless noted otherwise.
 */

struct block_device;

/* What the driver of a disk implements. */
struct block_operations {
    /* Transfer whole sectors. They exist, and writing is only asked for if it is possible. */
    int (*read)(struct block_device *disk, uint64_t sector, void *buffer, size_t count);
    int (*write)(struct block_device *disk, uint64_t sector, const void *buffer, size_t count);
    /* Make sure that what has been written survives if the power fails. */
    int (*flush)(struct block_device *disk);

    /* Only for drives whose disc can be changed. The first one determines the size of what is in
     * the drive now, and fails with -ENOMEDIUM if there is nothing. The other one keeps the
     * drive from opening, or allows it again. */
    int (*check_medium)(struct block_device *disk);
    void (*lock_medium)(struct block_device *disk, bool locked);
};

struct block_device {
    char name[DISK_NAME_SIZE];
    char model[DISK_MODEL_SIZE];
    enum disk_type type;
    const struct block_operations *operations; /* NULL for a partition */
    uint32_t sector_size; /* in bytes, a power of two */
    uint64_t sectors;
    bool read_only;

    /* Only for a partition. */
    struct block_device *disk; /* the one it is on */
    uint64_t first_sector;

    bool open; /* protected by the lock in block.c */
    struct block_device *next;
};

/* Add a disk, along with the partitions that are found on it. It must stay until it is
 * removed. */
void block_register(struct block_device *disk);

/* Undo that. The disk must not be in use. */
void block_remove(struct block_device *disk);

/* Forget the partitions of a disk that the caller has opened, before it gets a different
 * content. */
void block_remove_partitions(struct block_device *disk);

/* For the code that looks for partitions: add one to the disk. */
void block_add_partition(struct block_device *disk, unsigned number, uint64_t first_sector,
                         uint64_t sectors);

/* The disks and partitions in the order in which they were added, or NULL at the end. If it is
 * a partition that gets removed, its memory remains valid, but can stand for another one
 * later. */
struct block_device *block_get(unsigned index);

/* Reserve a disk for the caller. That fails with -EBUSY if somebody has it, one of its
 * partitions, or, for a partition, the whole disk. */
int block_open(const char *name, struct block_device **device);
void block_close(struct block_device *device);

/* The size in bytes, or 0 if there is no disc in the drive. */
uint64_t block_size(struct block_device *device);

/* Transfer bytes. The offset and size must be multiples of the sector size. */
int block_read(struct block_device *device, uint64_t offset, void *buffer, size_t size);
int block_write(struct block_device *device, uint64_t offset, const void *buffer, size_t size);
int block_flush(struct block_device *device);
