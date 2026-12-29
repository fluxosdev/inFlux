#pragma once

#include <stddef.h>

/* Unpack a tar archive (ustar format) into the root directory. Panics if it is damaged
 * or does not fit into memory. */
void initramfs_unpack(const void *archive, size_t size);
