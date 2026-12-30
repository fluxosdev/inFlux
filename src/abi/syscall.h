#pragma once

/*
 * The system call interface. The number goes in RAX and up to six arguments in RDI, RSI,
 * RDX, R10, R8 and R9. The result is returned in RAX, errors as negated error numbers.
 * SYSCALL itself overwrites RCX and R11; all other registers are preserved.
 */
enum syscall_number {
    SYS_EXIT,     /* (int code) */
    SYS_YIELD,    /* () */
    SYS_SLEEP,    /* (uint64_t milliseconds) */
    SYS_UPTIME,   /* () -> milliseconds since boot */
    SYS_GETPID,   /* () -> pid */
    SYS_SPAWN,    /* (const char *path, char *const argv[], const int fds[3], int group) -> pid */
    SYS_WAIT,     /* (int pid, int *status, int flags) -> pid */
    SYS_OPEN,     /* (const char *path, int flags) -> fd */
    SYS_CLOSE,    /* (int fd) */
    SYS_READ,     /* (int fd, void *buffer, size_t count) -> count */
    SYS_WRITE,    /* (int fd, const void *buffer, size_t count) -> count */
    SYS_READ_DIRECTORY, /* (int fd, struct directory_entry *entry) -> 1, or 0 at the end */
    SYS_MKDIR,    /* (const char *path) */
    SYS_REMOVE,   /* (const char *path, int flags) */
    SYS_CHDIR,    /* (const char *path) */
    SYS_GETCWD,   /* (char *buffer, size_t size) -> length */
    SYS_RENAME,   /* (const char *old_path, const char *new_path) */
    SYS_STAT,     /* (const char *path, struct file_status *status) */
    SYS_KILL,     /* (int group) */

    /* For a file that is the console; see console.h. In the last one, group 0 is that of the
     * calling process. */
    SYS_CONSOLE_INFO,       /* (int fd, struct console_info *info) */
    SYS_CONSOLE_MODE,       /* (int fd, enum console_mode mode) */
    SYS_CONSOLE_FOREGROUND, /* (int fd, int group, enum console_mode mode) */

    SYS_PIPE,     /* (int fds[2]), for reading and for writing */

    /* See disk.h. */
    SYS_DISK_INFO, /* (unsigned index, struct disk_info *info) -> 1, or 0 if there is none */
    SYS_MOUNT,     /* (const char *disk, const char *directory, int flags) */
    SYS_UNMOUNT,   /* (const char *directory) */
    SYS_FORMAT,    /* (const char *disk, const char *label, int flags) */
};

/* One read or write transfers at most this much; the rest takes another call. */
#define MAX_TRANSFER 0x10000

/* For SYS_REMOVE: a directory does not have to be empty. It goes away with all it contains as one
 * atomic step, so there is never just a part of it left. */
#define REMOVE_TREE 1

/* Limits on the arguments of a new process. */
#define MAX_ARGUMENTS      4096
#define MAX_ARGUMENT_BYTES 0x10000 /* all of them together, with terminators */

/* The group of a new process, for SYS_SPAWN: that of its parent, or one of its own that has
 * the same id as the process. The latter can also be put in the foreground of the console, as
 * with SYS_CONSOLE_FOREGROUND, before the process starts to run. The id of a group that another
 * child of the parent is in means that one; if that child is being killed, so is the new one. */
#define GROUP_INHERIT    0
#define GROUP_NEW        (-1)
#define GROUP_FOREGROUND (-2)

/* For SYS_WAIT: give 0 instead of waiting if there are such children, but none has exited. */
#define WAIT_NO_BLOCK 1

/* What SYS_WAIT stores: the exit code (0-255) of a process that exited by itself,
 * STATUS_FAULT plus the exception vector of one that did something forbidden, or
 * STATUS_KILLED for one that was killed by SYS_KILL or Ctrl-C. */
#define STATUS_FAULT  0x100
#define STATUS_KILLED 0x200
