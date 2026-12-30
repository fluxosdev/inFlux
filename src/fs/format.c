#include "fs/format.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/disk.h"
#include "abi/errno.h"
#include "drivers/block.h"
#include "fs/fat32/fat32.h"
#include "lib/string.h"
#include "mm/heap.h"

/* Every file system and partition table has something at the start of the disk, but some leave
 * the first part of it alone. One kind of partition table has a copy in the last sector. */
#define START_SIZE 0x20000ul

/* Read or erase the parts of the disk that show what is on it. If `empty` is not NULL, this
 * only determines whether there is nothing. */
static int visit_marks(struct block_device *device, bool *empty)
{
    uint64_t size = block_size(device);
    uint64_t start_size = size < START_SIZE ? size : START_SIZE;
    const struct {
        uint64_t offset, size;
    } parts[] = { { 0, start_size }, { size - device->sector_size, device->sector_size } };

    uint8_t *buffer = kmalloc(START_SIZE);
    if (!buffer)
        return -ENOMEM;
    memset(buffer, 0, START_SIZE);
    int error = 0;
    if (empty)
        *empty = true;
    for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]) && !error; i++) {
        if (!empty) {
            error = block_write(device, parts[i].offset, buffer, parts[i].size);
            continue;
        }
        error = block_read(device, parts[i].offset, buffer, parts[i].size);
        for (size_t j = 0; j < parts[i].size && !error; j++)
            *empty &= buffer[j] == 0;
    }
    kfree(buffer);
    return error;
}

static int format(struct block_device *device, const char *label, int flags)
{
    if (device->read_only)
        return -EROFS;
    int error = fat32_check_format(device, label);
    if (error)
        return error;
    if (!(flags & FORMAT_ERASE)) {
        bool empty;
        error = visit_marks(device, &empty);
        if (error)
            return error;
        if (!empty)
            return -ENOTEMPTY;
    }

    /* From here on, the old contents are lost. If this is interrupted, the disk seems empty. */
    block_remove_partitions(device);
    error = visit_marks(device, NULL);
    if (!error)
        error = block_flush(device);
    if (!error)
        error = fat32_format(device, label);
    return error;
}

int format_disk(const char *name, const char *label, int flags)
{
    if (flags & ~FORMAT_ERASE)
        return -EINVAL;
    struct block_device *device;
    int error = block_open(name, &device);
    if (error)
        return error;
    error = format(device, label, flags);
    block_close(device);
    return error;
}
