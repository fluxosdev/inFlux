#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "fs/vfs.h"

struct block_device;
struct disk_info;

/*
 * Makes the file systems on disks accessible, by mounting them: the root directory of one takes
 * the place of an existing directory, whose own contents are hidden meanwhile. Functions return
 * 0 or a negated error number.
 */

/* A kind of file system on a disk. */
struct file_system {
    const char *name;
    /* Start to use what is on an open disk, and return a reference to its root directory. When
     * nobody refers to that any more, the disk is not needed any more either. File ids have to
     * be `id` plus something below FILE_IDS. Fails with -EMEDIUMTYPE if the disk contains
     * something else. */
    int (*mount)(struct block_device *device, uint64_t id, bool read_only, struct inode **root);
    /* Get the free space in bytes, and whether nothing can be changed. */
    void (*get_state)(struct inode *root, uint64_t *free_space, bool *read_only);
};

#define FILE_IDS (1ul << 44)

/* Mount the disk with the given name on a directory. `path` is stored, so it has to be
 * absolute and normalised. `flags` is 0 or MOUNT_READ_ONLY. */
int mount_disk(const char *device, const char *path, int flags);

/* Undo that. Fails with -EBUSY while something there is still in use, which can also be a
 * directory that a process works in. */
int unmount(const char *path);

/* Mount a disk as the root directory of everything, before there is another one. It stays there, so
 * unmounting it fails with -EBUSY. */
int mount_root_disk(const char *device);

/* Mount a directory that already is part of a file system in a second place, taking over the
 * caller's reference. */
int mount_directory(struct inode *directory, const char *path);

/* Describe a disk, counted from 0. Returns 1, or 0 if there are no more. */
int mount_get_disk(unsigned index, struct disk_info *info);

/* For the VFS. */

/* If a file system is mounted on this directory, exchange the reference for one to its root. */
struct inode *mount_enter(struct inode *inode);

/* If this is the root of a mounted file system, return a new reference to the directory that it
 * is mounted on, and otherwise NULL. */
struct inode *mount_leave(struct inode *inode);

/* Nothing is mounted or unmounted while this is held. It also has to be held to move or remove
 * directories, because that must not happen to one that something is mounted in. */
void mount_lock(void);
void mount_unlock(void);

/* Whether something is mounted on or below this directory, or it is the root of what is.
 * Needs the lock. */
bool mount_is_in_use(struct inode *inode);
