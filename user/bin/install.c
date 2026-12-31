#include <copy.h>

#include <limine-bios-hdd.h>

/*
 * install [-f] disk: put this system on a disk, so that the computer can be started from it. If there
 * is something on it, this needs -f, and erases everything.
 *
 * The disk gets two partitions. The small one is for the first part of the boot loader, which only a
 * BIOS needs. The other one has a copy of the root directory, with the kernel in /boot. It is also
 * where UEFI finds the boot loader. The kernel uses the partition that it has been loaded from as
 * its root directory, so there is nothing to be configured.
 *
 * With --progress, for the window that uses this, each line of the output consists of how much has
 * been done, in percent, and what is being done now.
 */

#define MIB (1ul << 20)

#define BOOT_START   MIB /* and the size of this partition */
#define SYSTEM_START (2 * MIB)
#define END_SPACE    (MIB / 2) /* at least; the partition table has a copy there */
#define SMALLEST     (36 * MIB) /* with less, there cannot be FAT32 on it */

/* It is mounted there meanwhile. */
#define DIRECTORY "/tmp/install"

/* In the boot code, the place on the disk where the rest of it is, in bytes. */
#define CODE_PLACE 0x1A4

/* As many directories stay open while looking at what there is to copy, as a process can only have
 * a certain number of files. */
#define OPEN_LEVELS 8

/* How much of the work is done before and after the files are copied, in percent. */
#define PERCENT_BEFORE 5
#define PERCENT_AFTER  97

static const char *const needed_files[] = {
    "/boot/influx.elf",
    "/boot/limine/limine.conf",
    "/boot/limine/limine-bios.sys",
    "/boot/limine/BOOTX64.EFI",
};

static bool for_window;  /* --progress */
static bool on_console;  /* so a line can be written again */
static uint64_t total_size, copied_size;

/* These functions return false after reporting an error. */

static bool fail(const char *subject, int error)
{
    complain("install", subject, error);
    return false;
}

/* --- Progress -------------------------------------------------------------- */

/* Writing this must not end the program, even if nobody reads it any more. */
static void begin_step(unsigned percent, const char *step)
{
    if (for_window)
        fdprintf(STDOUT, "%u %s\n", percent, step);
    else
        fdprintf(STDOUT, "%s...\n", step);
}

static void show_copied(size_t count)
{
    static uint64_t last;
    copied_size += count;
    uint64_t percent = total_size ? copied_size * 100 / total_size : 100;
    if (percent > 100) /* a file has become larger meanwhile */
        percent = 100;
    if (percent == last)
        return;
    last = percent;
    if (for_window)
        fdprintf(STDOUT, "%lu Copying files\n",
                 PERCENT_BEFORE + percent * (PERCENT_AFTER - PERCENT_BEFORE) / 100);
    else if (on_console)
        fdprintf(STDOUT, "\r%lu%%%s", percent, percent == 100 ? "\n" : "");
}

/* --- What to copy ---------------------------------------------------------- */

/* Whether something in the root directory does not belong to the system: temporary files, and what
 * is on other disks. These become empty directories. */
static bool is_left_out(const char *name)
{
    static struct disk_info disk;
    if (strcmp(name, "tmp") == 0 || strcmp(name, "mnt") == 0)
        return true;
    for (unsigned i = 0; disk_info(i, &disk) == 1; i++) {
        if (disk.path[0] == '/' && strcmp(disk.path + 1, name) == 0)
            return true;
    }
    return false;
}

/* What is mounted further below would be copied as well. Make sure that there is no such disk. */
static bool check_mounts(void)
{
    static struct disk_info disk;
    for (unsigned i = 0; disk_info(i, &disk) == 1; i++) {
        size_t length = 1;
        while (disk.path[0] && disk.path[length] && disk.path[length] != '/')
            length++;
        if (!disk.path[0] || !disk.path[length])
            continue;
        disk.path[length] = '\0';
        bool left_out = is_left_out(disk.path + 1);
        disk.path[length] = '/';
        if (!left_out) {
            fdprintf(STDERR, "install: %s is mounted on %s; unmount it first\n", disk.name,
                     disk.path);
            return false;
        }
    }
    return true;
}

/* The directories that measure() has entered, one inside the other. */
static struct level {
    int fd;            /* -1 if it had to be closed */
    unsigned position; /* how many entries have been read */
    size_t length;     /* of the path */
} levels[COPY_MAX_LEVELS];

/* Read the next entry of a directory. Returns 1, 0 at the end, or an error. */
static int read_entry(struct level *level, const char *path, struct directory_entry *entry)
{
    if (level->fd < 0) { /* continue where we were */
        level->fd = open(path, O_RDONLY);
        for (unsigned i = 0; level->fd >= 0 && i < level->position; i++) {
            int result = read_directory(level->fd, entry);
            if (result != 1)
                return result;
        }
        if (level->fd < 0)
            return level->fd;
    }
    level->position++;
    return read_directory(level->fd, entry);
}

/* Add up how much space the contents of the root directory need. */
static bool measure(uint64_t *files, uint64_t *space)
{
    static char path[PATH_MAX] = "/";
    static struct directory_entry entry;
    const uint64_t unit = 4096; /* disks for which it is larger have enough space anyway */
    size_t count = 1;
    int result = 0;
    levels[0] = (struct level){ .fd = -1, .length = 1 };
    while (count > 0) {
        struct level *level = &levels[count - 1];
        path[level->length] = '\0';
        result = read_entry(level, path, &entry);
        if (result < 0)
            break;
        if (result == 0) {
            close(level->fd);
            count--;
            continue;
        }
        if (count == 1 && is_left_out(entry.name))
            continue;
        *space += (entry.size + unit - 1) / unit * unit;
        *files += entry.size;
        if (entry.type != INODE_DIRECTORY)
            continue;
        *space += unit;
        int length = snprintf(path + level->length, PATH_MAX - level->length, "%s%s",
                              count == 1 ? "" : "/", entry.name);
        if ((size_t)length >= PATH_MAX - level->length || count == COPY_MAX_LEVELS) {
            path[level->length] = '\0';
            result = -ENAMETOOLONG;
            break;
        }
        if (count >= OPEN_LEVELS) {
            struct level *outer = &levels[count - OPEN_LEVELS];
            if (outer->fd >= 0)
                close(outer->fd);
            outer->fd = -1;
        }
        levels[count++] = (struct level){ .fd = -1, .length = level->length + (size_t)length };
    }
    for (size_t i = 0; i < count; i++) {
        if (levels[i].fd >= 0)
            close(levels[i].fd);
    }
    return result == 0 || fail(path, result);
}

/* --- Steps ----------------------------------------------------------------- */

static bool find_disk(const char *name, struct disk_info *disk)
{
    int result;
    for (unsigned i = 0; (result = disk_info(i, disk)) == 1; i++) {
        if (strcmp(disk->name, name) == 0)
            return true;
    }
    return fail(name, result < 0 ? result : ENODEV);
}

/* Find all reasons not to begin, as the disk is erased then. */
static bool check(const char *name, struct disk_info *disk)
{
    uint64_t space = 0;
    if (!find_disk(name, disk))
        return false;
    if (disk->type != DISK_HARD) {
        fdprintf(STDERR, "install: %s: this has to be a whole hard disk, or a USB stick\n", name);
        return false;
    }
    for (size_t i = 0; i < sizeof(needed_files) / sizeof(needed_files[0]); i++) {
        struct file_status status;
        int error = stat(needed_files[i], &status);
        if (error)
            return fail(needed_files[i], error);
    }
    if (!check_mounts() || !measure(&total_size, &space))
        return false;

    /* The file system itself needs some space, too. */
    uint64_t needed = SYSTEM_START + space + space / 50 + 2 * MIB;
    if (needed < SMALLEST)
        needed = SMALLEST;
    if (disk->size < needed) {
        char text[24];
        format_size(text, sizeof(text), needed);
        fdprintf(STDERR, "install: %s: too small, as %s are needed\n", name, text);
        return false;
    }
    return true;
}

/* Create the partitions. Nothing is changed if the disk is in use, or not empty without `flags`. */
static bool divide(const char *name, const struct disk_info *disk, int flags)
{
    int error = create_partition(name, BOOT_START, SYSTEM_START - BOOT_START,
                                 flags | PARTITION_NEW_TABLE | PARTITION_BOOT_CODE);
    if (error == -ENOTEMPTY)
        fdprintf(STDERR, "install: %s: not empty; to erase everything on it, use -f\n", name);
    else if (error == -EBUSY)
        fdprintf(STDERR, "install: %s: in use, as something on it is mounted\n", name);
    else if (error)
        fail(name, error);
    if (error)
        return false;
    uint64_t end = (disk->size - END_SPACE) / MIB * MIB;
    error = create_partition(name, SYSTEM_START, end - SYSTEM_START, PARTITION_SYSTEM);
    return !error || fail(name, error);
}

/* The working directory is the new root directory. */
static bool copy_files(void)
{
    static struct copier copier = {
        .program = "install",
        .with_directories = true,
        .stop_at_error = true,
        .progress = show_copied,
    };
    struct directory_entry entry;
    int fd = open("/", O_RDONLY), result = fd;
    bool copied = true;
    while (fd >= 0 && copied && (result = read_directory(fd, &entry)) == 1) {
        char path[1 + sizeof(entry.name)];
        snprintf(path, sizeof(path), "/%s", entry.name);
        if (is_left_out(entry.name)) {
            result = mkdir(entry.name);
            copied = !result || fail(entry.name, result);
        } else {
            copied = copy(&copier, path, entry.name);
        }
    }
    if (fd >= 0)
        close(fd);
    if (!copied || result < 0)
        return copied ? fail("/", result) : false;

    /* This is where UEFI looks, on a disk that it does not know. */
    static const char *const directories[] = { "mnt", "tmp", "EFI", "EFI/BOOT" };
    for (size_t i = 0; i < sizeof(directories) / sizeof(directories[0]); i++) {
        int error = mkdir(directories[i]);
        if (error && error != -EEXIST)
            return fail(directories[i], error);
    }
    copier.progress = NULL;
    return copy(&copier, "/boot/limine/BOOTX64.EFI", "EFI/BOOT/BOOTX64.EFI");
}

/* Format the partition for the system, and fill it. */
static bool fill(const char *partition)
{
    int error = format_disk(partition, "INFLUX", FORMAT_ERASE);
    if (error == -ENOSPC) {
        fdprintf(STDERR, "install: %s: too small for FAT32\n", partition);
        return false;
    }
    if (error)
        return fail(partition, error);
    error = mount(partition, DIRECTORY, 0);
    if (error)
        return fail(DIRECTORY, error);

    /* While somebody works in there, nobody else can unmount it. */
    error = chdir(DIRECTORY);
    bool filled = false;
    if (error) {
        fail(DIRECTORY, error);
    } else {
        begin_step(PERCENT_BEFORE, "Copying files");
        filled = copy_files();
        if (!filled && on_console)
            fdprintf(STDOUT, "\n");
        chdir("/");
    }
    error = unmount(DIRECTORY);
    return error ? fail(partition, error) : filled;
}

/* The start of the partition is needed to find the second part of the code. */
static bool add_boot_code(const char *name, uint64_t place)
{
    static uint8_t code[sizeof(binary_limine_hdd_bin_data)];
    memcpy(code, binary_limine_hdd_bin_data, sizeof(code));
    memcpy(code + CODE_PLACE, &place, sizeof(place));
    int error = write_boot_code(name, code, sizeof(code));
    return !error || fail(name, error);
}

static bool install(const char *name, int flags)
{
    static struct disk_info disk;
    char partition[DISK_NAME_SIZE + 1];
    if (!check(name, &disk))
        return false;

    /* An installation that has been killed can have left this behind. */
    int error = unmount(DIRECTORY);
    if (error == -EBUSY) {
        fdprintf(STDERR, "install: another installation is running\n");
        return false;
    }
    mkdir("/tmp");
    error = mkdir(DIRECTORY);
    if (error && error != -EEXIST)
        return fail(DIRECTORY, error);

    begin_step(0, "Preparing the disk");
    snprintf(partition, sizeof(partition), "%s2", name);
    bool divided = divide(name, &disk, flags);
    bool installed = divided && fill(partition);
    if (installed) {
        begin_step(PERCENT_AFTER, "Installing the boot loader");
        installed = add_boot_code(name, BOOT_START);
    }
    remove(DIRECTORY);
    if (divided && !installed)
        fdprintf(STDERR, "install: %s has been erased, but inFlux is not installed on it\n", name);
    return installed;
}

int main(int argc, char **argv)
{
    const char *disk = NULL;
    int flags = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-f") == 0) {
            flags = FORMAT_ERASE;
        } else if (strcmp(argv[i], "--progress") == 0) {
            for_window = true;
        } else if (argv[i][0] == '-' || disk) {
            disk = NULL;
            break;
        } else {
            disk = argv[i];
        }
    }
    if (!disk) {
        fdprintf(STDERR, "usage: install [-f] disk\n"
                         "This erases the disk, and installs inFlux on it. lsblk lists the "
                         "disks.\n");
        return 2;
    }
    struct console_info console;
    on_console = !for_window && console_info(STDOUT, &console) == 0;
    if (!install(disk, flags))
        return 1;
    if (for_window)
        begin_step(100, "Done");
    else
        fdprintf(STDOUT, "inFlux is installed on %s. To use it, restart the computer without the "
                         "CD.\n", disk);
    return 0;
}
