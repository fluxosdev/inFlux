#include "drivers/block.h"

#include "abi/errno.h"
#include "drivers/partitions.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "proc/mutex.h"

static struct mutex lock; /* protects the list, and who has opened what */
static struct block_device *first_device, *last_device;
static struct block_device *unused; /* former partitions, to be used again */

/* --- The list -------------------------------------------------------------- */

static void add_to_list(struct block_device *device)
{
    mutex_lock(&lock);
    if (last_device)
        last_device->next = device;
    else
        first_device = device;
    last_device = device;
    mutex_unlock(&lock);
}

void block_register(struct block_device *disk)
{
    disk->next = NULL;
    add_to_list(disk);
    if (disk->type == DISK_HARD)
        partitions_find(disk);
}

void block_remove_partitions(struct block_device *disk)
{
    mutex_lock(&lock);
    struct block_device *last = NULL;
    for (struct block_device **link = &first_device; *link;) {
        struct block_device *device = *link;
        if (device->disk != disk) {
            last = device;
            link = &device->next;
            continue;
        }
        *link = device->next;
        device->next = unused;
        unused = device;
    }
    last_device = last;
    mutex_unlock(&lock);
}

void block_remove(struct block_device *disk)
{
    block_remove_partitions(disk);
    mutex_lock(&lock);
    struct block_device *before = NULL;
    for (struct block_device *device = first_device; device != disk; device = device->next)
        before = device;
    if (before)
        before->next = disk->next;
    else
        first_device = disk->next;
    if (last_device == disk)
        last_device = before;
    mutex_unlock(&lock);
}

/* Get the memory for a partition. */
static struct block_device *allocate_partition(void)
{
    mutex_lock(&lock);
    struct block_device *partition = unused;
    if (partition)
        unused = partition->next;
    mutex_unlock(&lock);
    return partition ? partition : kmalloc(sizeof(*partition));
}

void block_add_partition(struct block_device *disk, unsigned number, uint64_t first_sector,
                         uint64_t sectors)
{
    size_t length = strlen(disk->name);
    if (number == 0 || number > 999 || length + 4 > DISK_NAME_SIZE)
        return;
    struct block_device *partition = allocate_partition();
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
    memcpy(partition->name, disk->name, length);
    for (unsigned digit = 100; digit > 0; digit /= 10) {
        if (number >= digit)
            partition->name[length++] = (char)('0' + number / digit % 10);
    }
    add_to_list(partition);
    kprintf("block: %s at sector %lu, %lu sectors\n", partition->name, first_sector, sectors);
}

struct block_device *block_get(unsigned index)
{
    mutex_lock(&lock);
    struct block_device *device = first_device;
    while (device && index-- > 0)
        device = device->next;
    mutex_unlock(&lock);
    return device;
}

/* --- Opening --------------------------------------------------------------- */

static struct block_device *whole_disk(struct block_device *device)
{
    return device->disk ? device->disk : device;
}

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
    if (!error)
        found->open = true;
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
    mutex_unlock(&lock);
}

uint64_t block_size(struct block_device *device)
{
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
    struct block_device *disk = whole_disk(device);
    return disk->operations->write(disk, sector, buffer, count);
}

int block_flush(struct block_device *device)
{
    if (device->read_only)
        return 0;
    struct block_device *disk = whole_disk(device);
    return disk->operations->flush(disk);
}
