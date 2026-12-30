#include "fs/disktest.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/disk.h"
#include "abi/errno.h"
#include "drivers/block.h"
#include "fs/format.h"
#include "fs/fstest.h"
#include "fs/mount.h"
#include "fs/vfs.h"
#include "kernel/panic.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/memtest.h"
#include "proc/thread.h"

#define CHECK(condition) \
    do { \
        if (!(condition)) \
            panic("disktest: failed at %s:%d: %s", __FILE__, __LINE__, #condition); \
    } while (0)

/* The disk is mounted on /disk, and the directory for the tests in there also on /t. */
#define DIRECTORY "/disk/influx-selftest"

#define MAX_FULL_TEST (64ul << 20) /* filling a larger disk takes too long */

static int open_error(const char *path, int flags)
{
    struct file *file;
    int error = vfs_open(path, flags, &file);
    if (!error)
        vfs_close(file);
    return error;
}

static void store(const char *path, const char *text)
{
    struct file *file;
    CHECK(vfs_open(path, O_WRONLY | O_CREAT | O_TRUNC, &file) == 0);
    CHECK(vfs_write(file, text, strlen(text)) == (int64_t)strlen(text));
    vfs_close(file);
}

static bool contains(const char *path, const char *text)
{
    char buffer[64];
    struct file *file;
    if (vfs_open(path, O_RDONLY, &file) != 0)
        return false;
    int64_t count = vfs_read(file, buffer, sizeof(buffer));
    vfs_close(file);
    return count == (int64_t)strlen(text) && memcmp(buffer, text, (size_t)count) == 0;
}

static unsigned count_entries(const char *path)
{
    struct file *file;
    struct directory_entry entry;
    CHECK(vfs_open(path, O_RDONLY, &file) == 0);
    unsigned count = 0;
    int result;
    while ((result = vfs_read_directory(file, &entry)) == 1)
        count++;
    CHECK(result == 0);
    vfs_close(file);
    return count;
}

/* Whether a directory lists exactly this name, with upper and lower case. */
static bool lists(const char *path, const char *name)
{
    struct file *file;
    struct directory_entry entry;
    CHECK(vfs_open(path, O_RDONLY, &file) == 0);
    bool found = false;
    while (!found && vfs_read_directory(file, &entry) == 1)
        found = strcmp(entry.name, name) == 0;
    vfs_close(file);
    return found;
}

static struct disk_info *get_info(const char *disk)
{
    static struct disk_info info;
    for (unsigned i = 0; mount_get_disk(i, &info) == 1; i++) {
        if (strcmp(info.name, disk) == 0)
            return &info;
    }
    panic("disktest: %s is gone", disk);
}

/* Give the test directory its second place. */
static void mount_test_directory(void)
{
    struct file *file;
    CHECK(vfs_open(DIRECTORY, O_RDONLY, &file) == 0);
    inode_get(file->inode);
    CHECK(mount_directory(file->inode, "/t") == 0);
    vfs_close(file);
}

/* --- FAT32 ----------------------------------------------------------------- */

static void test_names(void)
{
    store("/t/A long name.txt", "1");
    CHECK(contains("/t/a LONG name.TXT", "1")); /* upper and lower case do not matter */
    CHECK(contains("/t/ALONGN~1.TXT", "1"));    /* the short name for old systems */
    CHECK(vfs_mkdir("/t/a long NAME.txt") == -EEXIST);
    store("/t/a long name.TXT", "2"); /* the same file, which keeps its name */
    CHECK(lists("/t", "A long name.txt") && count_entries("/t") == 1);

    /* Others with the same start get other numbers, and these are used again. */
    store("/t/A long name 2.txt", "3");
    store("/t/A long name 3.txt", "4");
    CHECK(contains("/t/alongn~2.txt", "3") && contains("/t/alongn~3.txt", "4"));
    CHECK(vfs_remove("/t/A long name 2.txt") == 0);
    store("/t/A long name 4.txt", "5");
    CHECK(contains("/t/alongn~2.txt", "5"));

    /* Only the case changes. */
    CHECK(vfs_rename("/t/A long name.txt", "/t/a Long Name.txt") == 0);
    CHECK(lists("/t", "a Long Name.txt") && count_entries("/t") == 3);
    /* What is replaced gives its name to the new one, and is gone. */
    CHECK(vfs_rename("/t/A long name 3.txt", "/t/A LONG NAME 4.TXT") == 0);
    CHECK(contains("/t/A long name 4.txt", "4") && count_entries("/t") == 2);
    CHECK(vfs_remove("/t/a long name.txt") == 0 && vfs_remove("/t/a long name 4.txt") == 0);

    /* Other alphabets, and characters that take two units of UTF-16. */
    store("/t/Gr\u00fc\u00dfe \u0416\u03a9.txt", "6");
    CHECK(contains("/t/GR\u00dc\u00dfE \u0436\u03c9.TXT", "6"));
    store("/t/\U0001F600", "7");
    CHECK(lists("/t", "\U0001F600") && contains("/t/\U0001F600", "7"));
    CHECK(vfs_remove("/t/gr\u00fc\u00dfe \u0436\u03c9.txt") == 0);
    CHECK(vfs_remove("/t/\U0001F600") == 0);

    static const char *const invalid[] = {
        "/t/a:b", "/t/a*", "/t/a?", "/t/\"a\"", "/t/<a>", "/t/a|b", "/t/a\\b", "/t/a\n", "/t/a.",
        "/t/a ", "/t/...", "/t/\xFF",
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++)
        CHECK(open_error(invalid[i], O_WRONLY | O_CREAT) == -EINVAL);

    static char longest[3 + NAME_MAX + 1] = "/t/";
    memset(longest + 3, 'n', NAME_MAX);
    store(longest, "8");
    CHECK(contains(longest, "8") && lists("/t", longest + 3));
    CHECK(vfs_remove(longest) == 0 && count_entries("/t") == 0);
    kprintf("disktest: names ok\n");
}

/* Make a directory grow by several clusters. */
static void test_large_directory(void)
{
    enum { FILES = 400 };
    char path[] = "/t/large/A file with quite a long name, number 000";
    char *digits = path + sizeof(path) - 4;
    CHECK(vfs_mkdir("/t/large") == 0);
    for (int round = 0; round < 3; round++) {
        for (int i = 0; i < FILES; i++) {
            digits[0] = (char)('0' + i / 100);
            digits[1] = (char)('0' + i / 10 % 10);
            digits[2] = (char)('0' + i % 10);
            if (round == 0)
                store(path, digits);
            else if (round == 1)
                CHECK(contains(path, digits));
            else
                CHECK(vfs_remove(path) == 0);
        }
        CHECK(count_entries("/t/large") == (round < 2 ? FILES : 0));
    }
    CHECK(vfs_remove("/t/large") == 0);
    kprintf("disktest: large directory ok\n");
}

/* What has been written must be there after the disk has been unmounted. */
static void test_persistence(const char *disk)
{
    CHECK(vfs_mkdir("/t/a") == 0 && vfs_mkdir("/t/b") == 0 && vfs_mkdir("/t/a/inner") == 0);
    store("/t/a/inner/file", "kept");
    CHECK(vfs_rename("/t/a/inner", "/t/b/moved") == 0);
    CHECK(contains("/t/b/moved/../moved/file", "kept"));
    CHECK(vfs_rename("/t/b", "/t/b/moved/b") == -EINVAL);

    CHECK(unmount("/disk") == -EBUSY); /* because of /t */
    CHECK(unmount("/t") == 0 && unmount("/disk") == 0);
    CHECK(count_entries("/disk") == 0 && count_entries("/t") == 0);
    CHECK(mount_disk(disk, "/disk", 0) == 0);
    mount_test_directory();

    CHECK(contains("/t/b/moved/file", "kept") && count_entries("/t/a") == 0);
    CHECK(contains("/t/b/moved/../moved/file", "kept"));
    CHECK(vfs_remove_tree("/t/a") == 0 && vfs_remove_tree("/t/b") == 0);
    kprintf("disktest: persistence ok\n");
}

static void test_full(const char *disk)
{
    uint64_t before = get_info(disk)->free_space;
    if (before > MAX_FULL_TEST) {
        kprintf("disktest: full disk skipped, as there are more than 64 MiB free\n");
        return;
    }
    static uint8_t buffer[0x10000];
    struct file *file;
    CHECK(vfs_open("/t/full", O_WRONLY | O_CREAT, &file) == 0);
    uint64_t total = 0;
    int64_t count;
    while ((count = vfs_write(file, buffer, sizeof(buffer))) > 0)
        total += (uint64_t)count;
    CHECK(count == -ENOSPC && total == before && get_info(disk)->free_space == 0);
    CHECK(vfs_mkdir("/t/directory") == -ENOSPC);

    /* The space only becomes free once the file is closed. */
    CHECK(vfs_remove("/t/full") == 0);
    CHECK(get_info(disk)->free_space == 0);
    vfs_close(file);
    CHECK(get_info(disk)->free_space == before);
    kprintf("disktest: full disk ok\n");
}

static void test_read_only(const char *disk)
{
    store("/t/file", "text");
    CHECK(vfs_mkdir("/t/directory") == 0);
    CHECK(unmount("/t") == 0 && unmount("/disk") == 0);
    CHECK(mount_disk(disk, "/disk", MOUNT_READ_ONLY) == 0);
    mount_test_directory();
    CHECK(get_info(disk)->read_only);

    CHECK(contains("/t/file", "text"));
    CHECK(open_error("/t/file", O_WRONLY) == -EROFS);
    CHECK(open_error("/t/file", O_RDONLY | O_TRUNC) == -EROFS);
    CHECK(open_error("/t/new", O_WRONLY | O_CREAT) == -EROFS);
    CHECK(open_error("/t/file", O_RDONLY | O_CREAT) == 0);
    CHECK(vfs_mkdir("/t/new") == -EROFS);
    CHECK(vfs_remove("/t/file") == -EROFS && vfs_remove_tree("/t/directory") == -EROFS);
    CHECK(vfs_rename("/t/file", "/t/new") == -EROFS);

    CHECK(unmount("/t") == 0 && unmount("/disk") == 0);
    CHECK(mount_disk(disk, "/disk", 0) == 0);
    mount_test_directory();
    CHECK(contains("/t/file", "text"));
    CHECK(vfs_remove("/t/file") == 0 && vfs_remove("/t/directory") == 0);
    kprintf("disktest: read-only ok\n");
}

/* --- Mounting -------------------------------------------------------------- */

static void test_mounting(const char *disk)
{
    CHECK(vfs_mkdir("/other") == 0);
    store("/other/file", "in memory");
    CHECK(mount_disk(disk, "/other", 0) == -EBUSY); /* twice */
    CHECK(mount_disk("hdz", "/other", 0) == -ENODEV);
    CHECK(unmount("/other") == -EINVAL);

    /* What something is mounted on has to stay where it is. */
    CHECK(vfs_remove("/disk") == -EBUSY && vfs_remove_tree("/disk") == -EBUSY);
    CHECK(vfs_rename("/disk", "/other/disk") == -EBUSY);
    CHECK(vfs_rename("/other", "/disk") == -EBUSY);
    CHECK(vfs_mkdir("/disk") == -EEXIST);
    CHECK(vfs_rename("/other/file", "/t/file") == -EXDEV);
    CHECK(contains("/disk/../other/file", "in memory"));
    CHECK(contains(DIRECTORY "/../../other/file", "in memory"));

    struct file *file;
    store("/t/open", "open");
    CHECK(vfs_open("/t/open", O_RDONLY, &file) == 0);
    CHECK(unmount("/t") == -EBUSY);
    vfs_close(file);
    CHECK(vfs_remove("/t/open") == 0);

    CHECK(unmount("/t") == 0 && unmount("/disk") == 0);
    CHECK(mount_disk(disk, "/other/file", 0) == -ENOTDIR);
    CHECK(mount_disk(disk, "/missing", 0) == -ENOENT);
    CHECK(mount_disk(disk, "/", 0) == -EBUSY);
    CHECK(mount_disk(disk, "/other", 2) == -EINVAL);

    /* The same goes for the directories above it. */
    CHECK(vfs_mkdir("/other/inner") == 0);
    CHECK(mount_disk(disk, "/other/inner", 0) == 0);
    CHECK(vfs_remove_tree("/other") == -EBUSY && vfs_rename("/other", "/new") == -EBUSY);
    CHECK(unmount("/other/inner") == 0);
    CHECK(vfs_remove_tree("/other") == 0);

    CHECK(mount_disk(disk, "/disk", 0) == 0);
    mount_test_directory();
    kprintf("disktest: mounting ok\n");
}

/* --- Formatting ------------------------------------------------------------ */

/* A disk in memory. Only pages with something other than zeros are stored, so it can be much
 * larger than the memory. */
struct sparse_disk {
    struct block_device device; /* must come first */
    unsigned count;
    struct {
        uint64_t number;
        uint8_t *data;
    } pages[64];
};

#define SPARSE_PAGE 4096ul

static uint8_t *find_page(struct sparse_disk *disk, uint64_t number, bool create)
{
    for (unsigned i = 0; i < disk->count; i++) {
        if (disk->pages[i].number == number)
            return disk->pages[i].data;
    }
    if (!create)
        return NULL;
    CHECK(disk->count < sizeof(disk->pages) / sizeof(disk->pages[0]));
    uint8_t *data = kmalloc(SPARSE_PAGE);
    CHECK(data != NULL);
    memset(data, 0, SPARSE_PAGE);
    disk->pages[disk->count].number = number;
    disk->pages[disk->count++].data = data;
    return data;
}

static int sparse_transfer(struct block_device *device, uint64_t sector, uint8_t *buffer,
                           size_t count, bool write)
{
    uint64_t offset = sector * device->sector_size;
    size_t size = count * device->sector_size;
    CHECK(sector + count <= device->sectors);
    while (size > 0) {
        size_t start = offset % SPARSE_PAGE;
        size_t piece = size < SPARSE_PAGE - start ? size : SPARSE_PAGE - start;
        bool zeros = true;
        for (size_t i = 0; i < piece && write && zeros; i++)
            zeros = buffer[i] == 0;
        uint8_t *page = find_page((struct sparse_disk *)device, offset / SPARSE_PAGE,
                                  write && !zeros);
        if (write && page)
            memcpy(page + start, buffer, piece);
        else if (!write && page)
            memcpy(buffer, page + start, piece);
        else if (!write)
            memset(buffer, 0, piece);
        offset += piece;
        buffer += piece;
        size -= piece;
    }
    return 0;
}

static int sparse_read(struct block_device *device, uint64_t sector, void *buffer, size_t count)
{
    return sparse_transfer(device, sector, buffer, count, false);
}

static int sparse_write(struct block_device *device, uint64_t sector, const void *buffer,
                        size_t count)
{
    return sparse_transfer(device, sector, (uint8_t *)buffer, count, true);
}

static int sparse_flush(struct block_device *device)
{
    (void)device;
    return 0;
}

/* Add a disk with the name "ram". */
static struct sparse_disk *create_sparse_disk(uint64_t size, uint32_t sector_size)
{
    static const struct block_operations operations = {
        .read = sparse_read,
        .write = sparse_write,
        .flush = sparse_flush,
    };
    struct sparse_disk *disk = kmalloc(sizeof(*disk));
    CHECK(disk != NULL);
    *disk = (struct sparse_disk){
        .device = {
            .name = "ram",
            .type = DISK_HARD,
            .operations = &operations,
            .sector_size = sector_size,
            .sectors = size / sector_size,
        },
    };
    block_register(&disk->device);
    return disk;
}

static void destroy_sparse_disk(struct sparse_disk *disk)
{
    block_remove(&disk->device);
    for (unsigned i = 0; i < disk->count; i++)
        kfree(disk->pages[i].data);
    kfree(disk);
}

/* Use a disk that has just been formatted, and see whether all goes well. */
static void test_formatted(const char *name, uint64_t size, uint64_t cluster_size)
{
    CHECK(mount_disk(name, "/ram", 0) == 0);
    CHECK(format_disk(name, "", FORMAT_ERASE) == -EBUSY);
    const struct disk_info *info = get_info(name);
    uint64_t free_space = info->free_space;
    CHECK(strcmp(info->file_system, "fat32") == 0 && !info->read_only);
    /* Less than 2% is needed for the FATs. The root directory has a cluster of its own. */
    CHECK(free_space < size && free_space > size - size / 50 && count_entries("/ram") == 0);

    CHECK(vfs_mkdir("/ram/A directory") == 0);
    store("/ram/A directory/file", "text");
    CHECK(get_info(name)->free_space == free_space - 2 * cluster_size);
    CHECK(unmount("/ram") == 0 && mount_disk(name, "/ram", 0) == 0);
    CHECK(contains("/ram/a directory/file", "text") && count_entries("/ram") == 1);
    CHECK(get_info(name)->free_space == free_space - 2 * cluster_size);
    CHECK(unmount("/ram") == 0);
}

static void test_format_sizes(void)
{
    static const struct {
        uint64_t size;
        uint32_t sector_size, cluster_size; /* the latter is 0 if the disk is too small */
    } cases[] = {
        { 512, 512, 0 },
        { 32ul << 20, 512, 0 },
        { 33ul << 20, 512, 512 },
        { 300ul << 20, 512, 4096 },
        { 12ul << 30, 512, 8192 },
        { 100ul << 30, 512, 32768 },
        { 200ul << 20, 4096, 0 },
        { 300ul << 20, 4096, 4096 },
        { 12ul << 30, 4096, 8192 },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uint64_t size = cases[i].size;
        struct sparse_disk *disk = create_sparse_disk(size, cases[i].sector_size);
        int error = format_disk("ram", "", 0);
        if (cases[i].cluster_size == 0) {
            CHECK(error == -ENOSPC && disk->count == 0);
        } else {
            CHECK(error == 0);
            test_formatted("ram", size, cases[i].cluster_size);
            CHECK(format_disk("ram", "", 0) == -ENOTEMPTY);
            CHECK(format_disk("ram", "", FORMAT_ERASE) == 0);
            test_formatted("ram", size, cases[i].cluster_size);
        }
        destroy_sparse_disk(disk);
    }
}

/* The names of disks, and what is on the disk already. */
static void test_format_contents(void)
{
    enum { SIZE = 100 << 20, FIRST_SECTOR = 2048, PARTITION_SECTORS = 80 << 11 };
    struct sparse_disk *disk = create_sparse_disk(SIZE, 512);
    uint8_t sector[512];
    CHECK(format_disk("ram", "12 letters..", 0) == -EINVAL);
    CHECK(format_disk("ram", "a.b", 0) == -EINVAL && format_disk("ram", " a", 0) == -EINVAL);
    CHECK(format_disk("ram", "", 2) == -EINVAL && disk->count == 0);
    CHECK(format_disk("ram2", "", 0) == -ENODEV);
    CHECK(format_disk("ram", "my disk-1", 0) == 0);
    CHECK(sparse_read(&disk->device, 0, sector, 1) == 0);
    CHECK(memcmp(sector + 71, "MY DISK-1  FAT32   ", 19) == 0);
    test_formatted("ram", SIZE, 512);

    /* Something in the last sector also counts. */
    destroy_sparse_disk(disk);
    disk = create_sparse_disk(SIZE, 512);
    memset(sector, 1, sizeof(sector));
    CHECK(sparse_write(&disk->device, disk->device.sectors - 1, sector, 1) == 0);
    CHECK(format_disk("ram", "", 0) == -ENOTEMPTY);
    CHECK(format_disk("ram", "", FORMAT_ERASE) == 0);
    CHECK(sparse_read(&disk->device, disk->device.sectors - 1, sector, 1) == 0);
    CHECK(sector[0] == 0);
    destroy_sparse_disk(disk);

    /* Partitions are formatted on their own, and disappear if the whole disk is. */
    disk = create_sparse_disk(SIZE, 512);
    memset(sector, 0, sizeof(sector));
    const uint32_t entry[4] = { 0, 0x0C, FIRST_SECTOR, PARTITION_SECTORS };
    memcpy(sector + 446, entry, sizeof(entry));
    sector[510] = 0x55;
    sector[511] = 0xAA;
    CHECK(sparse_write(&disk->device, 0, sector, 1) == 0);
    block_remove(&disk->device);
    block_register(&disk->device);
    CHECK(format_disk("ram1", "part", 0) == 0);
    test_formatted("ram1", PARTITION_SECTORS * 512ul, 512);
    CHECK(mount_disk("ram1", "/ram", 0) == 0);
    CHECK(format_disk("ram", "", FORMAT_ERASE) == -EBUSY);
    CHECK(unmount("/ram") == 0);
    CHECK(format_disk("ram", "", 0) == -ENOTEMPTY && mount_disk("ram1", "/ram", 0) == 0);
    CHECK(unmount("/ram") == 0);
    CHECK(format_disk("ram", "", FORMAT_ERASE) == 0);
    CHECK(format_disk("ram1", "", 0) == -ENODEV);
    test_formatted("ram", SIZE, 512);
    /* They also stay away when the disk is looked at again. */
    block_remove(&disk->device);
    block_register(&disk->device);
    CHECK(mount_disk("ram1", "/ram", 0) == -ENODEV);
    destroy_sparse_disk(disk);
    CHECK(format_disk("ram", "", 0) == -ENODEV);
}

static void test_format(void)
{
    CHECK(vfs_mkdir("/ram") == 0);
    test_format_sizes();
    test_format_contents();
    CHECK(vfs_remove("/ram") == 0);
    kprintf("disktest: formatting ok\n");
}

/* --- Removal --------------------------------------------------------------- */

/* Unplug a disk with one partition while that is mounted. */
static void test_removal(void)
{
    enum { SIZE = 100 << 20, FIRST_SECTOR = 2048, PARTITION_SECTORS = 80 << 11 };
    struct sparse_disk *disk = create_sparse_disk(SIZE, 512);
    uint8_t sector[512] = { [510] = 0x55, [511] = 0xAA };
    const uint32_t entry[4] = { 0, 0x0C, FIRST_SECTOR, PARTITION_SECTORS };
    memcpy(sector + 446, entry, sizeof(entry));
    CHECK(sparse_write(&disk->device, 0, sector, 1) == 0);
    block_remove(&disk->device);
    block_register(&disk->device);
    CHECK(vfs_mkdir("/ram") == 0);
    CHECK(format_disk("ram1", "", 0) == 0 && mount_disk("ram1", "/ram", 0) == 0);
    store("/ram/file", "text");

    struct file *file;
    char buffer[4];
    CHECK(vfs_open("/ram/file", O_RDWR, &file) == 0);
    unsigned writes = disk->count;
    block_remove(&disk->device);
    CHECK(vfs_write(file, "more", 4) == -EIO && disk->count == writes);
    CHECK(vfs_mkdir("/ram/directory") == -EROFS); /* it does not even try any more */
    CHECK(vfs_read(file, buffer, sizeof(buffer)) >= -EIO); /* it can still be in the cache */
    CHECK(get_info("ram1")->size == 0 && strcmp(get_info("ram1")->path, "/ram") == 0);
    CHECK(mount_disk("ram", "/ram", 0) == -ENODEV && mount_disk("ram1", "/ram", 0) == -EBUSY);
    CHECK(unmount("/ram") == -EBUSY);
    vfs_close(file);
    CHECK(unmount("/ram") == 0);
    CHECK(mount_disk("ram1", "/ram", 0) == -ENODEV);

    /* The same disk can come back. */
    block_register(&disk->device);
    CHECK(mount_disk("ram1", "/ram", 0) == 0 && contains("/ram/file", "text"));
    CHECK(unmount("/ram") == 0);
    destroy_sparse_disk(disk);
    CHECK(vfs_remove("/ram") == 0);
    kprintf("disktest: removal ok\n");
}

/* --- ISO 9660 -------------------------------------------------------------- */

/* The CD should be the one that this system was started from. */
static void test_cd(const char *disk)
{
    CHECK(vfs_mkdir("/cd") == 0);
    CHECK(format_disk(disk, "", FORMAT_ERASE) == -EROFS);
    CHECK(mount_disk(disk, "/cd", 0) == 0);
    struct file *file;
    if (vfs_open("/cd/boot/influx.elf", O_RDONLY, &file) != 0) {
        kprintf("disktest: the CD is a different one, so its files are not checked\n");
    } else {
        struct file_status status;
        CHECK(vfs_stat("/cd/boot/../boot/influx.elf", &status) == 0);
        static uint8_t buffer[5000]; /* does not match the size of blocks */
        CHECK(vfs_read(file, buffer, 4) == 4 && memcmp(buffer, "\177ELF", 4) == 0);
        uint64_t total = 4;
        int64_t count;
        while ((count = vfs_read(file, buffer, sizeof(buffer))) > 0)
            total += (uint64_t)count;
        CHECK(count == 0 && total == status.size);
        CHECK(vfs_write(file, buffer, 1) == -EBADF);
        CHECK(unmount("/cd") == -EBUSY);
        vfs_close(file);

        CHECK(lists("/cd/boot", "influx.elf") && lists("/cd/boot/limine", "limine.conf"));
        CHECK(open_error("/cd/boot/influx.elf", O_WRONLY) == -EROFS);
        CHECK(open_error("/cd/boot/influx.elf/", O_RDONLY) == -ENOTDIR);
        CHECK(open_error("/cd/new", O_WRONLY | O_CREAT) == -EROFS);
        CHECK(open_error("/cd/new", O_RDONLY) == -ENOENT);
        CHECK(vfs_mkdir("/cd/new") == -EROFS && vfs_mkdir("/cd/boot") == -EEXIST);
        CHECK(vfs_remove("/cd/boot/influx.elf") == -EROFS);
        CHECK(vfs_rename("/cd/boot", "/cd/new") == -EROFS);
    }
    CHECK(unmount("/cd") == 0);
    CHECK(vfs_remove("/cd") == 0);
    kprintf("disktest: CD ok\n");
}

/* --------------------------------------------------------------------------- */

static void test_disk(const char *disk)
{
    kprintf("disktest: using the FAT32 file system on %s\n", disk);
    CHECK(vfs_mkdir("/t") == 0);
    int error = vfs_remove_tree(DIRECTORY); /* left behind by a test that failed */
    CHECK(error == 0 || error == -ENOENT);
    uint64_t free_space = get_info(disk)->free_space;
    CHECK(vfs_mkdir(DIRECTORY) == 0);
    mount_test_directory();

    fstest_run_general();
    test_names();
    test_large_directory();
    test_persistence(disk);
    test_read_only(disk);
    test_mounting(disk);
    test_full(disk);

    CHECK(unmount("/t") == 0);
    CHECK(vfs_remove(DIRECTORY) == 0);
    CHECK(get_info(disk)->free_space == free_space);
    CHECK(vfs_remove("/t") == 0);
}

void disktest_run(const char *cmdline)
{
    if (strcmp(cmdline, "test=disk") != 0)
        return;

    unsigned threads = thread_count();
    size_t frames = 0, bytes = 0;
    bool disk_found = false, cd_found = false;
    /* The first round can leave something behind for the other one to use; after that, nothing
     * may be lost. */
    for (int round = 0; round < 2; round++) {
        disk_found = cd_found = false;
        struct block_device *device;
        test_format();
        test_removal();
        CHECK(vfs_mkdir("/disk") == 0);
        for (unsigned i = 0; (device = block_get(i)) != NULL; i++) {
            if (device->type == DISK_OPTICAL && !cd_found &&
                mount_disk(device->name, "/disk", 0) == 0) {
                cd_found = true;
                CHECK(unmount("/disk") == 0);
                test_cd(device->name);
            } else if (device->type != DISK_OPTICAL && !disk_found &&
                       mount_disk(device->name, "/disk", 0) == 0) {
                if (strcmp(get_info(device->name)->file_system, "fat32") == 0) {
                    disk_found = true;
                    test_disk(device->name);
                }
                CHECK(unmount("/disk") == 0);
            }
            block_put(device);
        }
        CHECK(vfs_remove("/disk") == 0);
        while (thread_count() > threads)
            thread_sleep(1);
        if (round == 0) {
            frames = memtest_count_frames();
            bytes = heap_check();
        }
    }
    CHECK(heap_check() == bytes);
    CHECK(memtest_count_frames() == frames);
    if (disk_found && cd_found)
        kprintf("disktest: all passed\n");
    else
        kprintf("disktest: incomplete, as there is no %s\n",
                disk_found ? "CD" : "disk with FAT32");
}
