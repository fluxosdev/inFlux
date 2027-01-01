#pragma once

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/console.h"
#include "abi/disk.h"
#include "abi/display.h"
#include "abi/errno.h"
#include "abi/files.h"
#include "abi/process.h"
#include "abi/syscall.h"
#include "abi/terminal.h"
#include "abi/time.h"
#include "lib/string.h"

/*
 * The library for user programs. Unless noted otherwise, functions return a negated error
 * number (errno.h) on failure.
 */

#define STDIN  0
#define STDOUT 1
#define STDERR 2

/* The exit code of a program whose output nobody wants any more. */
#define EXIT_BROKEN_PIPE 141

/* Processes */
_Noreturn void exit(int code);
void yield(void);
void sleep(uint64_t milliseconds);
uint64_t uptime(void); /* milliseconds since boot */

/* The date and time of day. */
int current_time(struct date_time *now);
int getpid(void);

/* Get up to MAX_RANDOM bytes that nobody can guess, also for secret keys. */
int random_bytes(void *buffer, size_t size);

/* Get what the kernel has printed since the start, from a position on, which is 0 at first and
 * moves on. Returns how many characters it is, 0 at the end, or an error. */
int kernel_messages(uint64_t *position, char *buffer, size_t size);

/* Start a program. `argv` ends with NULL. The new process gets the files `fds` of this one
 * as its input, output and error output, or the same ones as this process if it is NULL.
 * Returns the id of the process. */
int spawn(const char *path, char *const argv[], const int fds[3]);

/* The same, also choosing the process group: GROUP_INHERIT, as above, GROUP_NEW,
 * GROUP_FOREGROUND, or that of another child. See abi/syscall.h. */
int spawn_in_group(const char *path, char *const argv[], const int fds[3], int group);

/* Wait until a child exits, any one if `pid` is -1, and return its id. See STATUS_FAULT for
 * the status, which may be NULL. */
int wait(int pid, int *status);

/* The same without waiting: returns 0 if no such child has exited yet. */
int try_wait(int pid, int *status);

/* Kill all processes of a group, or just one process. */
int kill(int group);
int kill_process(int pid);

/* Describe the running process with the lowest id after the given one, so starting with 0 this
 * gives all of them. Returns 1, or 0 if there are no more. See abi/process.h. */
int process_info(int after, struct process_info *info);

/* How busy the computer is, and how much memory it has. */
int system_info(struct system_info *info);

/* Switch the computer off or restart it. Returns only if that is not possible. */
int power(enum power_action action);

/* Memory of any size, aligned to 16, with undefined contents. Returns NULL if there is not enough.
 * What has been freed is used again. Blocks of 256 KiB or more go back to the kernel. */
void *malloc(size_t size);
void free(void *pointer);

/* Files. Reading and writing can transfer less than asked for. */
int open(const char *path, int flags);
int close(int fd);
int64_t read(int fd, void *buffer, size_t count);
int64_t write(int fd, const void *buffer, size_t count);
int read_directory(int fd, struct directory_entry *entry); /* 1, or 0 at the end */
int mkdir(const char *path);
int remove(const char *path); /* a file or an empty directory */
int remove_tree(const char *path); /* also a directory with all it contains, in one step */
int rename(const char *old_path, const char *new_path); /* replaces what is there */
int stat(const char *path, struct file_status *status);
int chdir(const char *path);
int getcwd(char *buffer, size_t size); /* returns the length */

/* The directory for the files of the user, and the same if it exists, or otherwise "/". */
#define HOME "/home"
const char *home_directory(void);

/* Create a pipe, with fds[0] for reading and fds[1] for writing. Reading gives 0 once all
 * copies of the other end are closed, and writing fails with -EPIPE. */
int pipe(int fds[2]);

/* Wait until reading from at least one of up to MAX_WAIT_FILES files would not have to wait, or for
 * a timeout in milliseconds, which is for ever if it is negative. For the file number i of the list
 * the bit 1 << i of `ready` tells whether it is one of them. Returns how many there are. */
int wait_files(const int fds[], int count, uint64_t *ready, int64_t timeout);

/* Disks; see abi/disk.h. The first one describes a disk or partition, counted from 0, and returns
 * 1, or 0 if there are no more. The others make the files on one appear in a directory, with
 * 0 or MOUNT_READ_ONLY as flags, and undo that. The latter fails with -EBUSY while a file there is
 * open or the working directory of a process is there. */
int disk_info(unsigned index, struct disk_info *info);
int mount(const char *disk, const char *directory, int flags);
int unmount(const char *directory);

/* Write an empty FAT32 file system to a disk or partition, whose name can be an empty string.
 * Fails with -ENOTEMPTY if there is something on it, unless the flags are FORMAT_ERASE, with
 * -EINVAL if the name is not allowed, and with -ENOSPC if the disk is too small. */
int format_disk(const char *disk, const char *label, int flags);

/* Create a partition, whose place is given in bytes, or delete one. Both fail with -EBUSY while
 * anything on the disk is mounted. The first one fails with -EEXIST if another partition is in the
 * way, and with -ENOSPC if there can be none in this place, or no further one. If the disk has no
 * partition table, it is erased to get one, for which the flags work as above. There are others in
 * abi/disk.h. */
int create_partition(const char *disk, uint64_t start, uint64_t size, int flags);
int delete_partition(const char *partition);

/* Make a computer with a BIOS start this code from a disk; see abi/disk.h. Fails with -ENODEV if the
 * disk has no partition for it, and with -EBUSY while anything on the disk is mounted. */
int write_boot_code(const char *disk, const void *code, size_t size);

/* Write everything. Returns 0 on success. */
int write_all(int fd, const void *buffer, size_t count);

/* The same to the standard output. But if that is a pipe that nobody reads from any more, there
 * is no point in going on, so the program ends without a message. */
int write_output(const void *buffer, size_t count);

/* Call `process` for every file in a list that ends with NULL, or for the input if it is empty.
 * Files that cannot be opened are reported in the name of `program`. Returns whether that and
 * all calls went well. */
bool process_files(const char *program, char *const names[],
                   bool (*process)(int fd, const char *name));

/* The console, which `fd` must refer to; see abi/console.h. The last one puts a process group
 * in the foreground, or that of the calling process if it is 0. */
int console_info(int fd, struct console_info *info);
int console_mode(int fd, enum console_mode mode);
int console_foreground(int fd, int group, enum console_mode mode);

/* The screen, for a program that uses all of it; see abi/display.h. The first one returns a file
 * for the others. The colours are 0xRRGGBB, for the whole screen row by row, of which the second
 * one shows an area. The last one waits for an event until the timeout, in milliseconds, or for
 * ever if it is negative. It returns 1, or 0 if there was none. */
int display_open(struct display_info *info);
int display_draw(int fd, const uint32_t *colours, const struct display_area *area);
int display_event(int fd, struct event *event, int64_t timeout);

/* Describe the screen, and the resolutions that it can have, from the smallest to the largest and
 * counted from 0. The second one returns 1, or 0 if there are no more. With the last one, whoever
 * has the display open can change to one of these, which fails with -ENOSYS if the graphics card
 * only has the resolution from the start of the computer. */
int display_status(struct display_status *status);
int display_mode(unsigned index, struct display_mode *mode);
int display_resize(int fd, int width, int height);

/* Get a file to talk to the program that has the screen, or to one that has done this, if there is
 * one. See abi/display.h. For windows, gui.h does all of that. */
int desktop_connect(void);
int desktop_accept(int display);

/* A terminal for a window; see abi/terminal.h. It gives fds[0] for the window and fds[1] for the
 * programs in it. The last one gets some rows of the screen, counted from 0, or from the history,
 * where they are negative. */
int terminal_open(int columns, int rows, int fds[2]);
int terminal_resize(int fd, int columns, int rows);
int terminal_read(int fd, int first_row, int row_count, struct terminal_cell *cells,
                  struct terminal_state *state);

/* Formatted output; see lib/format.h for what is supported. The first one ends the program like
 * write_output() does; other errors are ignored. */
void printf(const char *format, ...) __attribute__((format(printf, 1, 2)));
void fdprintf(int fd, const char *format, ...) __attribute__((format(printf, 2, 3)));

/* The same into a buffer, cutting off what does not fit. Returns the full length. */
int snprintf(char *text, size_t size, const char *format, ...)
    __attribute__((format(printf, 3, 4)));

/* Write a number of bytes with one decimal and a unit, such as 1.5 GiB. */
void format_size(char *text, size_t size, uint64_t bytes);

/* Describe an error number, negated or not. */
const char *error_text(int error);

/* Print "program: subject: description of the error" to the error output. */
void complain(const char *program, const char *subject, int error);

/* The last component of a path, along with any slashes after it. */
const char *base_name(const char *path);

/* Where copying or moving `path` to `target` should put it: in there if it is a directory. If
 * the path ends with "..", which is no name to use there, it is the target itself.
 * The result can be in `buffer`, which has room for PATH_MAX characters. Returns NULL if the
 * path gets too long. */
const char *path_in_directory(const char *path, const char *target, char *buffer);
