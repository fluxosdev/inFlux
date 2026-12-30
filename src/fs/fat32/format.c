#include "abi/disk.h"
#include "abi/errno.h"
#include "drivers/block.h"
#include "fs/fat32/fat32.h"
#include "fs/fat32/volume.h"
#include "lib/string.h"
#include "mm/heap.h"

/* boot_code.asm: tells whoever starts a computer from this disk that it does not work. */
extern const uint8_t fat_boot_code[], fat_boot_code_end[];

#define RESERVED_SECTORS 32 /* at least; they are in front of the first FAT */
#define INFO_SECTOR      1
#define BACKUP_SECTOR    6 /* a copy of the first ones */
#define FAT_COUNT        2

/* With fewer clusters than this, other systems would take it for FAT16. */
#define MIN_CLUSTER_COUNT 65525u

#define MEDIA_HARD_DISK 0xF8
#define DRIVE_HARD_DISK 0x80

#define CHUNK_SIZE 0x10000 /* how much is written at a time */

/* Where everything goes. The numbers are in sectors, unless noted otherwise. */
struct layout {
    uint32_t sector_size; /* in bytes */
    uint32_t sectors;
    uint32_t sectors_per_cluster;
    uint32_t reserved;
    uint32_t fat_sectors; /* of each copy */
    uint32_t clusters;
};

/* The usual cluster sizes. Large ones waste space at the end of files, but make the FAT smaller,
 * which is read as a whole when the disk is mounted. */
static uint32_t choose_cluster_size(uint64_t disk_size)
{
    static const struct {
        uint64_t disk_size;
        uint32_t cluster_size;
    } sizes[] = {
        { 260ul << 20, 512 }, { 8ul << 30, 4096 }, { 16ul << 30, 8192 }, { 32ul << 30, 16384 },
    };
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        if (disk_size <= sizes[i].disk_size)
            return sizes[i].cluster_size;
    }
    return 32768;
}

static int plan_layout(const struct block_device *device, struct layout *layout)
{
    /* What does not fit into the numbers of the file system stays unused. */
    uint32_t sector_size = device->sector_size;
    uint64_t sectors = device->sectors < UINT32_MAX ? device->sectors : UINT32_MAX;
    uint32_t cluster_size = choose_cluster_size(sectors * sector_size);
    if (cluster_size < sector_size)
        cluster_size = sector_size;
    while (sectors * sector_size / cluster_size > MAX_CLUSTER_COUNT &&
           cluster_size < MAX_CLUSTER_SIZE)
        cluster_size *= 2;
    uint32_t per_cluster = cluster_size / sector_size;

    /* One sector of the FAT is enough for this many clusters. There also have to be entries for
     * the two that do not exist. */
    uint64_t per_fat_sector = sector_size / sizeof(uint32_t);
    if (sectors <= RESERVED_SECTORS + per_cluster)
        return -ENOSPC;
    uint64_t available = sectors - RESERVED_SECTORS;
    uint64_t divisor = per_fat_sector * per_cluster + FAT_COUNT;
    uint64_t fat_sectors = (available + FIRST_CLUSTER * per_cluster + divisor - 1) / divisor;

    /* The clusters start at a multiple of their size, as other file systems do, because the disk
     * may be slow at writing parts of its own larger units. */
    uint64_t data = RESERVED_SECTORS + FAT_COUNT * fat_sectors;
    data = (data + per_cluster - 1) / per_cluster * per_cluster;
    if (data >= sectors || (sectors - data) / per_cluster < MIN_CLUSTER_COUNT)
        return -ENOSPC;
    uint64_t clusters = (sectors - data) / per_cluster;
    if (clusters > MAX_CLUSTER_COUNT)
        clusters = MAX_CLUSTER_COUNT;
    *layout = (struct layout){
        .sector_size = sector_size,
        .sectors = (uint32_t)(data + clusters * per_cluster),
        .sectors_per_cluster = per_cluster,
        .reserved = (uint32_t)(data - FAT_COUNT * fat_sectors),
        .fat_sectors = (uint32_t)fat_sectors,
        .clusters = (uint32_t)clusters,
    };
    return 0;
}

/* Convert the name of a disk to the form that is stored. Returns 0 or -EINVAL. */
static int make_label(const char *text, uint8_t label[SHORT_NAME_LENGTH])
{
    _Static_assert(DISK_LABEL_MAX == SHORT_NAME_LENGTH, "size of a FAT32 label");
    memset(label, ' ', SHORT_NAME_LENGTH);
    size_t length = strlen(text);
    if (length > SHORT_NAME_LENGTH || text[0] == ' ')
        return -EINVAL;
    for (size_t i = 0; i < length; i++) {
        char c = text[i];
        if (c >= 'a' && c <= 'z')
            c = (char)(c - 'a' + 'A');
        bool allowed = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        for (const char *other = " !#$%&'()-@^_`{}~"; *other; other++)
            allowed |= c == *other;
        if (!allowed)
            return -EINVAL;
        label[i] = (uint8_t)c;
    }
    return 0;
}

int fat32_check_format(const struct block_device *device, const char *label)
{
    struct layout layout;
    uint8_t stored_label[SHORT_NAME_LENGTH];
    int error = make_label(label, stored_label);
    return error ? error : plan_layout(device, &layout);
}

/* Fill in the boot sector and the FSInfo sector, which follows it. */
static void make_first_sectors(const struct block_device *device, const struct layout *layout,
                               const char *label, uint8_t *sectors)
{
    /* Most systems tell disks apart by the time when they were formatted. */
    struct short_slot now = fat_new_slot(0);
    uint32_t volume_id = (uint32_t)now.modified_date << 16 | now.modified_time;
    struct boot_sector *boot = (struct boot_sector *)sectors;
    *boot = (struct boot_sector){
        .jump = { 0xEB, offsetof(struct boot_sector, code) - 2, 0x90 },
        .formatted_by = { 'I', 'N', 'F', 'L', 'U', 'X', ' ', ' ' },
        .sector_size = (uint16_t)layout->sector_size,
        .sectors_per_cluster = (uint8_t)layout->sectors_per_cluster,
        .reserved_sectors = (uint16_t)layout->reserved,
        .fat_count = FAT_COUNT,
        .media = MEDIA_HARD_DISK,
        .sectors_per_track = 63, /* the usual pretence */
        .heads = 255,
        .hidden_sectors = device->first_sector <= UINT32_MAX ? (uint32_t)device->first_sector
                                                             : 0,
        .sectors = layout->sectors,
        .fat_sectors = layout->fat_sectors,
        .root_cluster = FIRST_CLUSTER,
        .info_sector = INFO_SECTOR,
        .backup_sector = BACKUP_SECTOR,
        .drive = DRIVE_HARD_DISK,
        .has_label = BOOT_HAS_LABEL,
        .volume_id = volume_id + now.created_hundredths,
        .type = { 'F', 'A', 'T', '3', '2', ' ', ' ', ' ' },
        .signature = BOOT_SIGNATURE,
    };
    if (label[0])
        make_label(label, boot->label);
    else
        memcpy(boot->label, "NO NAME    ", sizeof(boot->label));
    memcpy(boot->code, fat_boot_code, (size_t)(fat_boot_code_end - fat_boot_code));

    uint8_t *info = sectors + INFO_SECTOR * layout->sector_size;
    const struct {
        size_t offset;
        uint32_t value;
    } values[] = {
        { 0, INFO_SIGNATURE },
        { INFO_SIGNATURE_2_OFFSET, INFO_SIGNATURE_2 },
        { INFO_FREE_CLUSTERS_OFFSET, layout->clusters - 1 }, /* the root directory has one */
        { INFO_NEXT_FREE_OFFSET, FIRST_CLUSTER + 1 },
        { 508, (uint32_t)BOOT_SIGNATURE << 16 },
    };
    for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); i++)
        memcpy(info + values[i].offset, &values[i].value, sizeof(values[i].value));
}

/* Write zeros, with something else at the start. The buffer has CHUNK_SIZE bytes. */
static int write_area(struct block_device *device, uint64_t offset, uint64_t size,
                      const void *start, size_t start_size, uint8_t *buffer)
{
    memset(buffer, 0, CHUNK_SIZE);
    memcpy(buffer, start, start_size);
    while (size > 0) {
        size_t chunk = size < CHUNK_SIZE ? size : CHUNK_SIZE;
        int error = block_write(device, offset, buffer, chunk);
        if (error)
            return error;
        memset(buffer, 0, start_size);
        offset += chunk;
        size -= chunk;
    }
    return 0;
}

static int write_all(struct block_device *device, const struct layout *layout, const char *label,
                     uint8_t *buffer)
{
    uint64_t sector_size = layout->sector_size;
    uint64_t fat_size = layout->fat_sectors * sector_size;
    uint64_t offset = layout->reserved * sector_size;
    /* The first two entries have special values, and the root directory has one cluster. */
    const uint32_t fat_start[] = { 0x0FFFFF00 | MEDIA_HARD_DISK, ENTRY_LAST, ENTRY_LAST };
    int error = 0;
    for (int i = 0; i < FAT_COUNT && !error; i++, offset += fat_size)
        error = write_area(device, offset, fat_size, fat_start, sizeof(fat_start), buffer);

    struct short_slot root = { 0 }; /* the end of the directory */
    if (label[0]) {
        root = fat_new_slot(ATTRIBUTE_LABEL);
        make_label(label, root.name);
    }
    if (!error)
        error = write_area(device, offset, layout->sectors_per_cluster * sector_size, &root,
                           sizeof(root), buffer);
    if (!error)
        error = block_flush(device);
    if (error)
        return error;

    /* Only now it becomes a file system. */
    memset(buffer, 0, CHUNK_SIZE);
    make_first_sectors(device, layout, label, buffer);
    size_t size = (INFO_SECTOR + 1) * sector_size;
    error = block_write(device, BACKUP_SECTOR * sector_size, buffer, size);
    if (!error)
        error = block_write(device, 0, buffer, size);
    return error ? error : block_flush(device);
}

int fat32_format(struct block_device *device, const char *label)
{
    struct layout layout;
    int error = plan_layout(device, &layout);
    if (error)
        return error;
    uint8_t *buffer = kmalloc(CHUNK_SIZE);
    if (!buffer)
        return -ENOMEM;
    error = write_all(device, &layout, label, buffer);
    kfree(buffer);
    return error;
}
