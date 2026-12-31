#pragma once

#include <stdint.h>

#define NAME_MAX 255  /* longest file name, without the terminator */
#define PATH_MAX 1024 /* longest path accepted by a system call, with the terminator */

/* Open flags, with the same values as on Linux. */
#define O_RDONLY  0x000
#define O_WRONLY  0x001
#define O_RDWR    0x002
#define O_ACCMODE 0x003
#define O_CREAT   0x040 /* create the file if it does not exist */
#define O_TRUNC   0x200 /* discard the existing contents */
#define O_APPEND  0x400 /* always write at the end */

#define PIPE_ATOMIC 4096 /* writes to a pipe up to this size are not split up */

enum inode_type {
    INODE_FILE,
    INODE_DIRECTORY,
    INODE_DEVICE,
    INODE_PIPE, /* these have no name, so they are not found in directories */
};

struct file_status {
    enum inode_type type;
    uint64_t size;
    uint64_t id; /* the same only if it is the same file */
    /* For files. If this is the same as before, so are the contents. If it is not, they may have
     * changed, but do not have to. */
    uint64_t version;
};

struct directory_entry {
    char name[NAME_MAX + 1];
    enum inode_type type;
    uint64_t size;
};
