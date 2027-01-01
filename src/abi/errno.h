#pragma once

/* Error numbers, with the same values as on Linux. Functions and system calls that can
 * fail return them negated. */
#define EPERM         1 /* not permitted */
#define ENOENT        2 /* no such file or directory */
#define ESRCH         3 /* no such process */
#define EINTR         4 /* interrupted, because the process is being killed */
#define EIO           5 /* the disk failed, or what is on it is damaged */
#define E2BIG         7 /* argument list too long */
#define ENOEXEC       8 /* not a program that can be run */
#define EBADF         9 /* not an open file, or not open for this operation */
#define ECHILD       10 /* no such child process */
#define EAGAIN       11 /* this would have to wait */
#define ENOMEM       12 /* out of memory */
#define EFAULT       14 /* invalid memory address */
#define EBUSY        16 /* in use */
#define EEXIST       17 /* already exists */
#define EXDEV        18 /* on another file system */
#define ENODEV       19 /* no such disk, no desktop, no sound card, or no graphics card that can draw */
#define ENOTDIR      20 /* not a directory */
#define EISDIR       21 /* is a directory */
#define EINVAL       22 /* invalid argument */
#define EMFILE       24 /* too many open files */
#define ENOTTY       25 /* not the console */
#define EFBIG        27 /* file too large */
#define ENOSPC       28 /* no space left */
#define EROFS        30 /* on a file system that can only be read */
#define EPIPE        32 /* nobody can read what is written to a pipe */
#define ENAMETOOLONG 36 /* name too long */
#define ENOSYS       38 /* no such system call */
#define ENOTEMPTY    39 /* directory, or disk, not empty */
#define ELOOP        40 /* too many symbolic links */
#define ENOTSOCK     88 /* not a socket */
#define EDESTADDRREQ 89 /* it is not known where to send this to */
#define EMSGSIZE     90 /* message too long */
#define EOPNOTSUPP   95 /* not possible with this type of socket */
#define EADDRINUSE   98 /* another socket has this port */
#define EADDRNOTAVAIL 99 /* the computer does not have this address, or no free port */
#define ENETUNREACH 101 /* there is no way to this network */
#define ECONNRESET  104 /* the other side has aborted the connection */
#define EISCONN     106 /* already connected */
#define ENOTCONN    107 /* not connected */
#define ETIMEDOUT   110 /* no answer */
#define ECONNREFUSED 111 /* nobody listens there */
#define EHOSTUNREACH 113 /* the other computer cannot be reached */
#define ENOMEDIUM   123 /* no disc in the drive */
#define EMEDIUMTYPE 124 /* no file system that is supported */
