#pragma once

#include <stdint.h>

#include "abi/files.h"

/*
 * Disks. They are named after where they are connected: hda and hdb are the first and second
 * drive on the first IDE channel, hdc and hdd those on the second one, and so on. SATA has just
 * one drive per port, and these are sda, sdb and so on. NVMe disks are nvmea, nvmeb and so on, in
 * the order in which they are found. Drives on USB get the next free name among usba, usbb and so
 * on when they are plugged in. A number at the end, as in hda1, means a partition.
 */

#define DISK_NAME_SIZE        16
#define DISK_MODEL_SIZE       41
#define FILE_SYSTEM_NAME_SIZE 16

enum disk_type {
    DISK_HARD,
    DISK_OPTICAL,
    DISK_PARTITION,
};

/* How a disk is divided into partitions. */
enum partition_table {
    TABLE_NONE, /* it is not, or this is not known */
    TABLE_MBR,  /* the one of the original PC */
    TABLE_GPT,
};

struct disk_info {
    char name[DISK_NAME_SIZE];
    char model[DISK_MODEL_SIZE]; /* empty for a partition */
    enum disk_type type;
    uint64_t size; /* in bytes; 0 if there is no disc in the drive, or it has been unplugged */
    uint64_t start; /* where a partition starts on its disk, in bytes */
    enum partition_table table; /* only for a whole disk */

    /* Where it is mounted. If it is not, the path is empty and the rest has no meaning. */
    char path[PATH_MAX];
    char file_system[FILE_SYSTEM_NAME_SIZE];
    int read_only;
    uint64_t free_space; /* in bytes */
};

/* For SYS_MOUNT: refuse all changes, even if the disk could be written. */
#define MOUNT_READ_ONLY 1

/* For SYS_FORMAT: a disk can get a name with at most this many characters. */
#define DISK_LABEL_MAX 11

/* For SYS_FORMAT and SYS_PARTITION_CREATE: erase the disk even if there is something on it. */
#define FORMAT_ERASE 1
