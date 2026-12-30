#pragma once

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/console.h"
#include "abi/disk.h"
#include "abi/errno.h"
#include "abi/files.h"
#include "abi/syscall.h"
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
int getpid(void);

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

/* Kill all processes of a group. */
int kill(int group);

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

/* Create a pipe, with fds[0] for reading and fds[1] for writing. Reading gives 0 once all
 * copies of the other end are closed, and writing fails with -EPIPE. */
int pipe(int fds[2]);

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

/* Formatted output; see lib/format.h for what is supported. The first one ends the program like
 * write_output() does; other errors are ignored. */
void printf(const char *format, ...) __attribute__((format(printf, 1, 2)));
void fdprintf(int fd, const char *format, ...) __attribute__((format(printf, 2, 3)));

/* The same into a buffer, cutting off what does not fit. Returns the full length. */
int snprintf(char *text, size_t size, const char *format, ...)
    __attribute__((format(printf, 3, 4)));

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
