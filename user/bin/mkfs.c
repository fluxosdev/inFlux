#include <influx.h>

/* mkfs [-f] [-n name] disk: format a disk or partition with FAT32. If there is something on it,
 * this needs -f, and erases everything. */

static int show_usage(void)
{
    fdprintf(STDERR, "usage: mkfs [-f] [-n name] disk\n"
                     "This erases the disk. lsblk lists the disks.\n");
    return 2;
}

int main(int argc, char **argv)
{
    const char *disk = NULL, *label = "";
    int flags = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-f") == 0)
            flags = FORMAT_ERASE;
        else if (strcmp(argv[i], "-n") == 0 && i + 1 < argc)
            label = argv[++i];
        else if (argv[i][0] == '-' || disk)
            return show_usage();
        else
            disk = argv[i];
    }
    if (!disk)
        return show_usage();

    int error = format_disk(disk, label, flags);
    if (error == -ENOTEMPTY)
        fdprintf(STDERR, "mkfs: %s: not empty; to erase everything on it, use -f\n", disk);
    else if (error == -ENOSPC)
        fdprintf(STDERR, "mkfs: %s: too small for FAT32\n", disk);
    else if (error == -EINVAL)
        fdprintf(STDERR, "mkfs: %s: a name can only have %d letters, digits, blanks and some "
                         "other characters\n", label, DISK_LABEL_MAX);
    else if (error)
        complain("mkfs", disk, error);
    return error ? 1 : 0;
}
