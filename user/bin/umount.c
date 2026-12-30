#include <influx.h>

/* umount disk|directory...: undo what mount did. */

/* Where a disk is mounted, or NULL if there is no such disk or it is not mounted. */
static const char *find_directory(const char *name)
{
    static struct disk_info disk;
    for (unsigned i = 0; disk_info(i, &disk) == 1; i++) {
        if (strcmp(disk.name, name) == 0)
            return disk.path[0] ? disk.path : NULL;
    }
    return NULL;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fdprintf(STDERR, "usage: umount disk|directory...\n");
        return 2;
    }
    int status = 0;
    for (int i = 1; i < argc; i++) {
        const char *directory = find_directory(argv[i]);
        int error = unmount(directory ? directory : argv[i]);
        if (error) {
            fdprintf(STDERR, "umount: %s: %s\n", argv[i],
                     error == -EINVAL ? "not mounted" : error_text(error));
            status = 1;
        }
    }
    return status;
}
