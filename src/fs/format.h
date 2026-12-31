#pragma once

#include <stddef.h>
#include <stdint.h>

/* Write an empty FAT32 file system to the disk or partition with this name, and call it
 * `label`, which can be an empty string. `flags` is 0 or FORMAT_ERASE. Returns 0 or an error:
 * -ENOTEMPTY if there is something on the disk and it must not be erased, -EINVAL if the label
 * is not allowed, and -ENOSPC if the disk is too small. */
int format_disk(const char *name, const char *label, int flags);

/* Create a partition on the disk with this name. The place is in bytes, and both numbers have to be
 * multiples of the size of a sector. A disk without a partition table gets one, a GPT, and loses
 * what was on it, for which FORMAT_ERASE is needed as above. See abi/disk.h for the other flags.
 * Returns 0 or an error: -EEXIST if
 * another partition is in the way, and -ENOSPC if there can be none in this place or no further one
 * at all. Fails with -EBUSY while anything on the disk is mounted, and so does the next one. */
int create_partition(const char *disk, uint64_t start, uint64_t size, int flags);

/* Delete a partition. The numbers of logical partitions after it change. */
int delete_partition(const char *name);

/* Make a disk start with this code, as abi/disk.h describes. It needs a partition for that, or this
 * fails with -ENODEV, or with -ENOSPC if that is too small. */
int write_boot_code(const char *disk, const void *code, size_t size);
