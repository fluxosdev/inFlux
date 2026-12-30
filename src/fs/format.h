#pragma once

/* Write an empty FAT32 file system to the disk or partition with this name, and call it
 * `label`, which can be an empty string. `flags` is 0 or FORMAT_ERASE. Returns 0 or an error:
 * -ENOTEMPTY if there is something on the disk and it must not be erased, -EINVAL if the label
 * is not allowed, and -ENOSPC if the disk is too small. */
int format_disk(const char *name, const char *label, int flags);
