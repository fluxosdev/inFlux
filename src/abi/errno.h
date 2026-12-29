#pragma once

/* Error numbers, with the same values as on Linux. Functions and system calls that can
 * fail return them negated. */
#define EPERM         1 /* not permitted */
#define ENOENT        2 /* no such file or directory */
#define ESRCH         3 /* no such process */
#define EINTR         4 /* interrupted, because the process is being killed */
#define E2BIG         7 /* argument list too long */
#define ENOEXEC       8 /* not a program that can be run */
#define EBADF         9 /* not an open file, or not open for this operation */
#define ECHILD       10 /* no such child process */
#define ENOMEM       12 /* out of memory */
#define EFAULT       14 /* invalid memory address */
#define EBUSY        16 /* in use by the system */
#define EEXIST       17 /* already exists */
#define ENOTDIR      20 /* not a directory */
#define EISDIR       21 /* is a directory */
#define EINVAL       22 /* invalid argument */
#define EMFILE       24 /* too many open files */
#define ENOTTY       25 /* not the console */
#define EFBIG        27 /* file too large */
#define ENOSPC       28 /* no space left */
#define EPIPE        32 /* nobody can read what is written to a pipe */
#define ENAMETOOLONG 36 /* name too long */
#define ENOSYS       38 /* no such system call */
#define ENOTEMPTY    39 /* directory not empty */
