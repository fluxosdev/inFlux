#include "fs/format.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/disk.h"
#include "abi/errno.h"
#include "drivers/block.h"
#include "drivers/partitions.h"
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
    device->table = TABLE_NONE;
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

/* --- Partitions ------------------------------------------------------------ */

/* Give a disk a new partition table, if a partition in this place will fit. */
static int prepare_table(struct block_device *disk, uint64_t first, uint64_t count, int flags)
{
    int error = partitions_check_new(disk, first, count);
    bool empty = true;
    if (!error && !(flags & FORMAT_ERASE))
        error = visit_marks(disk, &empty);
    if (error)
        return error;
    if (!empty)
        return -ENOTEMPTY;
    error = visit_marks(disk, NULL);
    if (!error)
        error = block_flush(disk);
    return error ? error : partitions_create_table(disk);
}

int create_partition(const char *name, uint64_t start, uint64_t size, int flags)
{
    enum partition_kind kind = flags & PARTITION_BOOT_CODE ? KIND_BOOT_CODE
                             : flags & PARTITION_SYSTEM ? KIND_SYSTEM : KIND_FILES;
    if (flags & ~(FORMAT_ERASE | PARTITION_NEW_TABLE | PARTITION_BOOT_CODE | PARTITION_SYSTEM) ||
        (flags & PARTITION_BOOT_CODE && flags & PARTITION_SYSTEM))
        return -EINVAL;
    struct block_device *disk;
    int error = block_open(name, &disk);
    if (error)
        return error;
    uint64_t first = start / disk->sector_size, count = size / disk->sector_size;
    if (disk->disk || start % disk->sector_size || size % disk->sector_size)
        error = -EINVAL;
    else if (disk->read_only)
        error = -EROFS;
    else if (disk->table == TABLE_NONE || flags & PARTITION_NEW_TABLE)
        error = prepare_table(disk, first, count, flags);
    if (!error)
        error = partitions_add(disk, first, count, kind);
    if (!disk->disk && !disk->read_only)
        block_find_partitions(disk);
    block_close(disk);
    return error;
}

int delete_partition(const char *name)
{
    /* The name is that of the disk, and a number. */
    char disk_name[DISK_NAME_SIZE];
    size_t length = 0;
    unsigned number = 0;
    while (name[length] && !(name[length] >= '0' && name[length] <= '9'))
        length++;
    if (length == 0 || length >= sizeof(disk_name))
        return -ENODEV;
    memcpy(disk_name, name, length);
    disk_name[length] = '\0';
    if (!name[length])
        return -EINVAL;
    if (name[length] == '0')
        return -ENODEV;
    for (const char *digit = name + length; *digit; digit++) {
        if (*digit < '0' || *digit > '9' || number > 999)
            return -ENODEV;
        number = number * 10 + (unsigned)(*digit - '0');
    }

    struct block_device *disk;
    int error = block_open(disk_name, &disk);
    if (error)
        return error;
    error = disk->read_only ? -EROFS : partitions_remove(disk, number);
    if (!disk->read_only)
        block_find_partitions(disk);
    block_close(disk);
    return error;
}

/* --- Boot code ------------------------------------------------------------- */

/* Write to the start of a part of the disk, and keep what is behind it. */
static int write_start(struct block_device *disk, uint64_t offset, const void *data, size_t size)
{
    size_t whole = (size + disk->sector_size - 1) / disk->sector_size * disk->sector_size;
    uint8_t *buffer = kmalloc(whole);
    if (!buffer)
        return -ENOMEM;
    int error = block_read(disk, offset, buffer, whole);
    if (!error) {
        memcpy(buffer, data, size);
        error = block_write(disk, offset, buffer, whole);
    }
    kfree(buffer);
    return error ? error : block_flush(disk);
}

int write_boot_code(const char *name, const void *code, size_t size)
{
    if (size <= BOOT_SECTOR_SIZE || size > MAX_BOOT_CODE_SIZE)
        return -EINVAL;
    size_t rest = size - BOOT_SECTOR_SIZE;
    struct block_device *disk;
    int error = block_open(name, &disk);
    if (error)
        return error;
    uint64_t first = 0, count = 0;
    if (disk->disk)
        error = -EINVAL;
    else if (disk->read_only)
        error = -EROFS;
    else
        error = partitions_find_boot_code(disk, &first, &count);
    if (!error && count < (rest + disk->sector_size - 1) / disk->sector_size)
        error = -ENOSPC;
    /* The first sector comes last, as it needs the others. */
    if (!error)
        error = write_start(disk, first * disk->sector_size,
                            (const uint8_t *)code + BOOT_SECTOR_SIZE, rest);
    if (!error)
        error = write_start(disk, 0, code, BOOT_SECTOR_CODE);
    block_close(disk);
    return error;
}
