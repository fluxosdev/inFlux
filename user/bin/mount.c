#include <influx.h>

/* mount [-r] disk directory: make the files on a disk appear in a directory, and with -r do not
 * allow to change them. mount: list what is mounted. */

static int list(void)
{
    static struct disk_info disk;
    int result;
    for (unsigned i = 0; (result = disk_info(i, &disk)) == 1; i++) {
        if (disk.path[0])
            printf("%s on %s (%s%s)\n", disk.name, disk.path, disk.file_system,
                   disk.read_only ? ", read-only" : "");
    }
    if (result < 0)
        complain("mount", "disks", result);
    return result < 0 ? 1 : 0;
}

int main(int argc, char **argv)
{
    if (argc == 1)
        return list();
    int first = 1, flags = 0;
    if (strcmp(argv[1], "-r") == 0) {
        flags = MOUNT_READ_ONLY;
        first++;
    }
    if (argc - first != 2 || argv[first][0] == '-') {
        fdprintf(STDERR, "usage: mount [-r] disk directory\n"
                         "       mount\n"
                         "lsblk lists the disks.\n");
        return 2;
    }
    const char *disk = argv[first], *directory = argv[first + 1];
    int error = mount(disk, directory, flags);
    if (error)
        fdprintf(STDERR, "mount: %s on %s: %s\n", disk, directory, error_text(error));
    return error ? 1 : 0;
}
