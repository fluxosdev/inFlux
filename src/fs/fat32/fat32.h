#pragma once

#include "fs/mount.h"

/* FAT32, as used on memory cards and USB sticks, with long names. */
extern const struct file_system fat32_file_system;

/* Write an empty file system to an open disk, whose name can be an empty string. Before that,
 * check whether it is possible: this fails with -EINVAL if the name is not allowed, and with
 * -ENOSPC if the disk is too small. */
int fat32_check_format(const struct block_device *device, const char *label);
int fat32_format(struct block_device *device, const char *label);
