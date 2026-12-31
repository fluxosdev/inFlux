#include "drivers/block.h"

#include "abi/errno.h"
#include "drivers/partitions.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "proc/mutex.h"

static struct mutex lock; /* protects the list, who has opened what, and the references */
static struct block_device *first_device, *last_device;

/*
 * There is one reference for being on the list, and one for everybody who uses the device.
 * Besides, a partition has one to its disk for as long as it exists.
 */

static struct block_device *whole_disk(struct block_device *device)
{
    return device->disk ? device->disk : device;
}

/* --- The list -------------------------------------------------------------- */

static void add_to_list(struct block_device *device)
{
    mutex_lock(&lock);
    device->next = NULL;
    device->references = 1;
    if (device->disk)
        device->disk->references++;
    if (last_device)
        last_device->next = device;
    else
        first_device = device;
    last_device = device;
    mutex_unlock(&lock);
}

/* The caller has to put the reference that the list had. Needs the lock. */
static void take_off_list(struct block_device *device)
{
    struct block_device *before = NULL;
    for (struct block_device *other = first_device; other != device; other = other->next)
        before = other;
    if (before)
        before->next = device->next;
    else
        first_device = device->next;
    if (last_device == device)
        last_device = before;
}

void block_put(struct block_device *device)
{
    while (device) {
        mutex_lock(&lock);
        bool unused = --device->references == 0;
        mutex_unlock(&lock);
        if (!unused)
            return;
        struct block_device *disk = device->disk;
        if (disk)
            kfree(device);
        else if (device->operations->release)
            device->operations->release(device);
        device = disk;
    }
}

void block_register(struct block_device *disk)
{
    disk->removed = false;
    disk->open = disk->type == DISK_HARD; /* until it is known what is on it */
    add_to_list(disk);
    if (disk->type != DISK_HARD)
        return;
    partitions_find(disk);
    mutex_lock(&lock);
    disk->open = false;
    mutex_unlock(&lock);
}

void block_remove_partitions(struct block_device *disk)
{
    struct block_device *partition;
    do {
        mutex_lock(&lock);
        partition = first_device;
        while (partition && (partition->disk != disk || partition->open))
            partition = partition->next;
        if (partition)
            take_off_list(partition);
        mutex_unlock(&lock);
        block_put(partition);
    } while (partition);
}

void block_find_partitions(struct block_device *disk)
{
    block_remove_partitions(disk);
    partitions_find(disk);
    /* If it has been unplugged meanwhile, block_remove() may have come too early for these. */
    if (block_is_removed(disk))
        block_remove_partitions(disk);
}

void block_remove(struct block_device *disk)
{
    mutex_lock(&lock);
    disk->removed = true;
    /* If it is open, block_close() takes it off the list, which can be at any time from here on.
     * Either way we have a reference, so that it still exists while we need it. */
    if (disk->open)
        disk->references++;
    else
        take_off_list(disk);
    mutex_unlock(&lock);
    block_remove_partitions(disk);
    block_put(disk);
}

void block_add_partition(struct block_device *disk, unsigned number, uint64_t first_sector,
                         uint64_t sectors, const uint8_t id[PARTITION_ID_SIZE])
{
    size_t length = strlen(disk->name);
    if (number == 0 || number > 999 || length + 4 > DISK_NAME_SIZE)
        return;
    struct block_device *partition = kmalloc(sizeof(*partition));
    if (!partition) {
        kprintf("block: out of memory for partition %u of %s\n", number, disk->name);
        return;
    }
    *partition = (struct block_device){
        .type = DISK_PARTITION,
        .sector_size = disk->sector_size,
        .sectors = sectors,
        .read_only = disk->read_only,
        .disk = disk,
        .first_sector = first_sector,
    };
    if (id)
        memcpy(partition->id, id, PARTITION_ID_SIZE);
    memcpy(partition->name, disk->name, length);
    for (unsigned digit = 100; digit > 0; digit /= 10) {
        if (number >= digit)
            partition->name[length++] = (char)('0' + number / digit % 10);
    }
    add_to_list(partition);
    kprintf("block: %s at sector %lu, %lu sectors\n", partition->name, first_sector, sectors);
}

bool block_find_id(const uint8_t id[PARTITION_ID_SIZE], char name[DISK_NAME_SIZE])
{
    bool found = false;
    mutex_lock(&lock);
    for (struct block_device *device = first_device; device && !found; device = device->next) {
        found = device->disk && memcmp(device->id, id, PARTITION_ID_SIZE) == 0;
        if (found)
            strcpy(name, device->name);
    }
    mutex_unlock(&lock);
    return found;
}

struct block_device *block_get(unsigned index)
{
    mutex_lock(&lock);
    struct block_device *device = first_device;
    while (device && index-- > 0)
        device = device->next;
    if (device)
        device->references++;
    mutex_unlock(&lock);
    return device;
}

/* --- Opening --------------------------------------------------------------- */

/* Whether they have sectors in common. Needs that they are not two partitions of the same disk
 * that overlap, which partitions_find() makes sure of. */
static bool overlap(const struct block_device *a, const struct block_device *b)
{
    return a == b || a->disk == b || b->disk == a;
}

int block_open(const char *name, struct block_device **result)
{
    struct block_device *found = NULL;
    int error = -ENODEV;
    mutex_lock(&lock);
    for (struct block_device *device = first_device; device; device = device->next) {
        if (strcmp(device->name, name) == 0) {
            found = device;
            error = 0;
        }
    }
    for (struct block_device *device = first_device; device && found; device = device->next) {
        if (device->open && overlap(device, found))
            error = -EBUSY;
    }
    if (!error) {
        found->open = true;
        found->references++;
    }
    mutex_unlock(&lock);
    if (error)
        return error;

    const struct block_operations *operations = found->operations;
    if (operations && operations->check_medium) {
        operations->lock_medium(found, true);
        error = operations->check_medium(found);
        if (error) {
            block_close(found);
            return error;
        }
    }
    *result = found;
    return 0;
}

void block_close(struct block_device *device)
{
    if (device->operations && device->operations->lock_medium)
        device->operations->lock_medium(device, false);
    mutex_lock(&lock);
    device->open = false;
    bool removed = whole_disk(device)->removed;
    if (removed)
        take_off_list(device);
    mutex_unlock(&lock);
    if (removed)
        block_put(device);
    block_put(device);
}

bool block_is_removed(struct block_device *device)
{
    return __atomic_load_n(&whole_disk(device)->removed, __ATOMIC_RELAXED);
}

uint64_t block_size(struct block_device *device)
{
    if (block_is_removed(device))
        return 0;
    /* While it is open, the drive is locked and the size known. */
    if (device->operations && device->operations->check_medium && !device->open &&
        device->operations->check_medium(device) != 0)
        return 0;
    return device->sectors * device->sector_size;
}

/* --- Transfer -------------------------------------------------------------- */

/* Turn bytes into sectors of the whole disk. */
static int find_sectors(const struct block_device *device, uint64_t offset, size_t size,
                        uint64_t *sector, size_t *count)
{
    *sector = offset / device->sector_size;
    *count = size / device->sector_size;
    if (offset % device->sector_size || size % device->sector_size)
        return -EINVAL;
    if (*sector > device->sectors || *count > device->sectors - *sector)
        return -EIO;
    *sector += device->first_sector;
    return 0;
}

int block_read(struct block_device *device, uint64_t offset, void *buffer, size_t size)
{
    uint64_t sector;
    size_t count;
    int error = find_sectors(device, offset, size, &sector, &count);
    if (error || count == 0)
        return error;
    if (block_is_removed(device))
        return -EIO;
    struct block_device *disk = whole_disk(device);
    return disk->operations->read(disk, sector, buffer, count);
}

int block_write(struct block_device *device, uint64_t offset, const void *buffer, size_t size)
{
    uint64_t sector;
    size_t count;
    if (device->read_only)
        return -EROFS;
    int error = find_sectors(device, offset, size, &sector, &count);
    if (error || count == 0)
        return error;
    if (block_is_removed(device))
        return -EIO;
    struct block_device *disk = whole_disk(device);
    return disk->operations->write(disk, sector, buffer, count);
}

int block_flush(struct block_device *device)
{
    if (device->read_only)
        return 0;
    if (block_is_removed(device))
        return -EIO;
    struct block_device *disk = whole_disk(device);
    return disk->operations->flush(disk);
}
