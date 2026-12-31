#pragma once

#include <stdint.h>

struct block_device;

/* Look for partitions on a disk and add them with block_add_partition(). Both the tables of the
 * original PC, along with logical partitions, and GPT are understood. Sets disk->table. */
void partitions_find(struct block_device *disk);

/*
 * The rest changes the table of a disk that the caller has opened. It does not change what
 * partitions are known; see block_find_partitions(). Places are in sectors of the disk.
 * Functions return 0 or a negated error number.
 */

/* Whether a partition would fit on the disk if it got a new table: -ENOSPC if not. */
int partitions_check_new(struct block_device *disk, uint64_t first, uint64_t count);

/* Write a GPT without partitions, whatever was there before. */
int partitions_create_table(struct block_device *disk);

/* What a partition is for. */
enum partition_kind {
    KIND_FILES,
    KIND_BOOT_CODE, /* these two can only be in a GPT */
    KIND_SYSTEM,
};

/* Add a partition to the table that is there. Fails with -EEXIST if another one is in the way, with
 * -ENOSPC if the table is full or cannot have a partition in this place, and with -EINVAL if it
 * cannot have one of this kind. */
int partitions_add(struct block_device *disk, uint64_t first, uint64_t count,
                   enum partition_kind kind);

/* Find the first partition for boot code. Fails with -ENODEV if there is none. */
int partitions_find_boot_code(struct block_device *disk, uint64_t *first, uint64_t *count);

/* Remove the partition with this number, or fail with -ENODEV. */
int partitions_remove(struct block_device *disk, unsigned number);
