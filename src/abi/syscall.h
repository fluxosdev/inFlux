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

    SYS_GROW,      /* (size_t size) -> address of that much more memory, after what was there */
    SYS_POWER,     /* (enum power_action action) */

    /* See display.h. The colours are 0xRRGGBB, for the whole screen row by row, of which only the
     * area is drawn. The timeout is in milliseconds, and there is none if it is negative. */
    SYS_DISPLAY_OPEN,  /* (struct display_info *info) -> fd */
    SYS_DISPLAY_DRAW,  /* (int fd, const uint32_t *colours, const struct display_area *area) */
    SYS_DISPLAY_EVENT, /* (int fd, struct event *event, int64_t timeout) -> 1, or 0 if none */

    /* See terminal.h. Row 0 is the first one on the screen, and those before are negative. */
    SYS_TERMINAL_OPEN,   /* (int columns, int rows, int fds[2]), for the window and the console */
    SYS_TERMINAL_RESIZE, /* (int fd, int columns, int rows) */
    SYS_TERMINAL_READ,   /* (int fd, int first_row, int row_count, struct terminal_cell *cells,
                            struct terminal_state *state) */

    SYS_TIME, /* (struct date_time *now), as the clock of the computer has it. See time.h. */

    /* See disk.h. The place is in bytes. */
    SYS_PARTITION_CREATE, /* (const char *disk, uint64_t start, uint64_t size, int flags) */
    SYS_PARTITION_DELETE, /* (const char *partition) */

    /* See process.h. The first one gives the process with the lowest id after the given one. Unlike
     * SYS_KILL, the second one kills just one process. */
    SYS_PROCESS_INFO, /* (int after, struct process_info *info) -> 1, or 0 if there is none */
    SYS_PROCESS_KILL, /* (int pid) */
    SYS_SYSTEM_INFO,  /* (struct system_info *info) */

    /* Wait until reading from one of some files would not have to wait, or the timeout is over,
     * which is as above. The number i in the list has the bit 1 << i. */
    SYS_WAIT_FILES, /* (const int fds[], int count, uint64_t *ready, int64_t timeout) -> how many */

    /* See display.h. */
    SYS_DESKTOP_CONNECT, /* () -> fd */
    SYS_DESKTOP_ACCEPT,  /* (int display) -> fd, or -EAGAIN if nobody else wants to connect */

    /* See network.h. Sockets are files, so they can also be read, written, waited for and closed.
     * For SYS_ACCEPT, SYS_SEND and SYS_RECEIVE, the address may be NULL. */
    SYS_SOCKET,  /* (enum socket_type type) -> fd */
    SYS_BIND,    /* (int fd, const struct network_address *local) */
    SYS_CONNECT, /* (int fd, const struct network_address *remote) */
    SYS_LISTEN,  /* (int fd, int backlog) */
    SYS_ACCEPT,  /* (int fd, struct network_address *remote) -> fd */
    SYS_SEND,    /* (int fd, const void *buffer, size_t count, const struct network_address *to)
                    -> count */
    SYS_RECEIVE, /* (int fd, void *buffer, size_t count, struct network_address *from) -> count */
    SYS_SHUTDOWN,          /* (int fd), which ends sending, but not receiving */
    SYS_SOCKET_INFO,       /* (unsigned index, struct socket_info *info) -> 1, or 0 if none */
    SYS_NETWORK_INFO,      /* (unsigned index, struct network_info *info) -> 1, or 0 if none */
    SYS_NETWORK_CONFIGURE, /* (const char *name, const struct network_settings *settings) */

    SYS_RANDOM, /* (void *buffer, size_t size), for random bytes, at most MAX_RANDOM */

    SYS_SHRINK, /* (void *start, size_t size), which gives back whole pages from SYS_GROW. Their
                 * addresses are not used again. */

    SYS_BOOT_CODE, /* (const char *disk, const void *code, size_t size); see disk.h */

    SYS_MESSAGES, /* (uint64_t *position, char *buffer, size_t size) -> count, for what the kernel
                   * has printed. The position is 0 for the oldest, and moves on. */

    /* See sound.h. */
    SYS_SOUND_OPEN,      /* (unsigned rate) -> fd */
    SYS_SOUND_INFO,      /* (struct sound_info *info) */
    SYS_SOUND_CONFIGURE, /* (const struct sound_settings *settings) */

    /* See gpu.h. All but the first one need the file that it returns. */
    SYS_GPU_OPEN,    /* (struct gpu_info *info) -> fd */
    SYS_GPU_RESIZE,  /* (int fd, unsigned width, unsigned height) */
    SYS_GPU_TEXTURE, /* (int fd, unsigned number, const struct gpu_texture *texture), where NULL
                      * deletes it */
    SYS_GPU_DRAW,    /* (int fd, const struct gpu_draw *draws, unsigned draw_count,
                      *  const struct gpu_vertex *vertices, unsigned vertex_count) */
    SYS_GPU_READ,    /* (int fd, uint32_t *colours), 0xAARRGGBB row by row from the top */

    /* See display.h. The last one only takes what the second one gives, and nothing is left of the
     * picture then. It fails with -ENOSYS if the resolution cannot be changed. */
    SYS_DISPLAY_STATUS, /* (struct display_status *status) */
    SYS_DISPLAY_MODE,   /* (unsigned index, struct display_mode *mode) -> 1, or 0 if none */
    SYS_DISPLAY_RESIZE, /* (int fd, int width, int height) */

    /* See gpu.h. The second one needs the display as well, and fails with -ENODEV if the screen is not
     * connected to the card. Neither waits until the card has done it. */
    SYS_GPU_UPDATE, /* (int fd, unsigned number, const struct gpu_update *update) */
    SYS_GPU_SHOW,   /* (int fd, int display, const struct display_area *areas, unsigned count,
                     *  unsigned flags) */
};

/* Enough for some keys. */
#define MAX_RANDOM 256

/* For SYS_MESSAGES. If there is more, it takes another call. */
#define MAX_MESSAGE_TEXT 1024

/* For SYS_POWER. All that has been written to disks is there before it happens. Switching off
 * fails with -ENOSYS if the computer cannot do that by itself. */
enum power_action {
    POWER_OFF,
    POWER_RESTART,
};

/* One read or write transfers at most this much; the rest takes another call. */
#define MAX_TRANSFER 0x10000

/* How many files SYS_WAIT_FILES can wait for. */
#define MAX_WAIT_FILES 64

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
 * STATUS_KILLED for one that was killed by SYS_KILL, SYS_PROCESS_KILL or Ctrl-C. */
#define STATUS_FAULT  0x100
#define STATUS_KILLED 0x200
