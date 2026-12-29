#pragma once

#include "fs/vfs.h"

/* A file system that lives in memory. Returns a reference to the root directory of a new,
 * empty one, or NULL if memory is exhausted. */
struct inode *tmpfs_create(void);
