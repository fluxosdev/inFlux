#include <influx.h>

/* lsblk: list disks and partitions, and where they are mounted. */

static const char *const types[] = {
    [DISK_HARD] = "disk",
    [DISK_OPTICAL] = "cdrom",
    [DISK_PARTITION] = "part",
};

int main(void)
{
    static struct disk_info disk;
    printf("%-7s %-6s %10s %10s  %s\n", "NAME", "TYPE", "SIZE", "FREE", "MOUNTED ON");
    int result;
    for (unsigned i = 0; (result = disk_info(i, &disk)) == 1; i++) {
        char size[24] = "", free_space[24] = "";
        if (disk.size > 0)
            format_size(size, sizeof(size), disk.size);
        else
            strcpy(size, disk.type == DISK_OPTICAL ? "no disc" : "unplugged");
        if (disk.path[0] && !disk.read_only)
            format_size(free_space, sizeof(free_space), disk.free_space);
        printf("%-7s %-6s %10s %10s  ", disk.name, types[disk.type], size, free_space);
        if (disk.path[0])
            printf("%s (%s%s)\n", disk.path, disk.file_system,
                   disk.read_only ? ", read-only" : "");
        else
            printf("%s\n", disk.model[0] ? disk.model : "-");
    }
    if (result < 0)
        complain("lsblk", "disks", result);
    return result < 0 ? 1 : 0;
}
