#include <influx.h>

#include "lib/format.h"

/* start.asm */
int64_t system_call(uint64_t number, uint64_t a, uint64_t b, uint64_t c, uint64_t d);
int64_t system_call_5(uint64_t number, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e);

_Noreturn void exit(int code)
{
    system_call(SYS_EXIT, (uint64_t)code, 0, 0, 0);
    __builtin_unreachable();
}

void yield(void)
{
    system_call(SYS_YIELD, 0, 0, 0, 0);
}

void sleep(uint64_t milliseconds)
{
    system_call(SYS_SLEEP, milliseconds, 0, 0, 0);
}

uint64_t uptime(void)
{
    return (uint64_t)system_call(SYS_UPTIME, 0, 0, 0, 0);
}

int current_time(struct date_time *now)
{
    return (int)system_call(SYS_TIME, (uint64_t)now, 0, 0, 0);
}

int getpid(void)
{
    return (int)system_call(SYS_GETPID, 0, 0, 0, 0);
}

int random_bytes(void *buffer, size_t size)
{
    return (int)system_call(SYS_RANDOM, (uint64_t)buffer, size, 0, 0);
}

int kernel_messages(uint64_t *position, char *buffer, size_t size)
{
    return (int)system_call(SYS_MESSAGES, (uint64_t)position, (uint64_t)buffer, size, 0);
}

int spawn(const char *path, char *const argv[], const int fds[3])
{
    return spawn_in_group(path, argv, fds, GROUP_INHERIT);
}

int spawn_in_group(const char *path, char *const argv[], const int fds[3], int group)
{
    return (int)system_call(SYS_SPAWN, (uint64_t)path, (uint64_t)argv, (uint64_t)fds,
                            (uint64_t)group);
}

int kill(int group)
{
    return (int)system_call(SYS_KILL, (uint64_t)group, 0, 0, 0);
}

int kill_process(int pid)
{
    return (int)system_call(SYS_PROCESS_KILL, (uint64_t)pid, 0, 0, 0);
}

int process_info(int after, struct process_info *info)
{
    return (int)system_call(SYS_PROCESS_INFO, (uint64_t)after, (uint64_t)info, 0, 0);
}

int system_info(struct system_info *info)
{
    return (int)system_call(SYS_SYSTEM_INFO, (uint64_t)info, 0, 0, 0);
}

int wait(int pid, int *status)
{
    return (int)system_call(SYS_WAIT, (uint64_t)pid, (uint64_t)status, 0, 0);
}

int try_wait(int pid, int *status)
{
    return (int)system_call(SYS_WAIT, (uint64_t)pid, (uint64_t)status, WAIT_NO_BLOCK, 0);
}

int pipe(int fds[2])
{
    return (int)system_call(SYS_PIPE, (uint64_t)fds, 0, 0, 0);
}

int open(const char *path, int flags)
{
    return (int)system_call(SYS_OPEN, (uint64_t)path, (uint64_t)flags, 0, 0);
}

int close(int fd)
{
    return (int)system_call(SYS_CLOSE, (uint64_t)fd, 0, 0, 0);
}

int64_t read(int fd, void *buffer, size_t count)
{
    return system_call(SYS_READ, (uint64_t)fd, (uint64_t)buffer, count, 0);
}

int64_t write(int fd, const void *buffer, size_t count)
{
    return system_call(SYS_WRITE, (uint64_t)fd, (uint64_t)buffer, count, 0);
}

int read_directory(int fd, struct directory_entry *entry)
{
    return (int)system_call(SYS_READ_DIRECTORY, (uint64_t)fd, (uint64_t)entry, 0, 0);
}

int mkdir(const char *path)
{
    return (int)system_call(SYS_MKDIR, (uint64_t)path, 0, 0, 0);
}

int remove(const char *path)
{
    return (int)system_call(SYS_REMOVE, (uint64_t)path, 0, 0, 0);
}

int remove_tree(const char *path)
{
    return (int)system_call(SYS_REMOVE, (uint64_t)path, REMOVE_TREE, 0, 0);
}

int chdir(const char *path)
{
    return (int)system_call(SYS_CHDIR, (uint64_t)path, 0, 0, 0);
}

int getcwd(char *buffer, size_t size)
{
    return (int)system_call(SYS_GETCWD, (uint64_t)buffer, size, 0, 0);
}

int rename(const char *old_path, const char *new_path)
{
    return (int)system_call(SYS_RENAME, (uint64_t)old_path, (uint64_t)new_path, 0, 0);
}

int stat(const char *path, struct file_status *status)
{
    return (int)system_call(SYS_STAT, (uint64_t)path, (uint64_t)status, 0, 0);
}

const char *home_directory(void)
{
    struct file_status status;
    return stat(HOME, &status) == 0 && status.type == INODE_DIRECTORY ? HOME : "/";
}

int disk_info(unsigned index, struct disk_info *info)
{
    return (int)system_call(SYS_DISK_INFO, index, (uint64_t)info, 0, 0);
}

int wait_files(const int fds[], int count, uint64_t *ready, int64_t timeout)
{
    return (int)system_call(SYS_WAIT_FILES, (uint64_t)fds, (uint64_t)count, (uint64_t)ready,
                            (uint64_t)timeout);
}

int mount(const char *disk, const char *directory, int flags)
{
    return (int)system_call(SYS_MOUNT, (uint64_t)disk, (uint64_t)directory, (uint64_t)flags, 0);
}

int unmount(const char *directory)
{
    return (int)system_call(SYS_UNMOUNT, (uint64_t)directory, 0, 0, 0);
}

int format_disk(const char *disk, const char *label, int flags)
{
    return (int)system_call(SYS_FORMAT, (uint64_t)disk, (uint64_t)label, (uint64_t)flags, 0);
}

int create_partition(const char *disk, uint64_t start, uint64_t size, int flags)
{
    return (int)system_call(SYS_PARTITION_CREATE, (uint64_t)disk, start, size, (uint64_t)flags);
}

int delete_partition(const char *partition)
{
    return (int)system_call(SYS_PARTITION_DELETE, (uint64_t)partition, 0, 0, 0);
}

int write_boot_code(const char *disk, const void *code, size_t size)
{
    return (int)system_call(SYS_BOOT_CODE, (uint64_t)disk, (uint64_t)code, size, 0);
}

int console_info(int fd, struct console_info *info)
{
    return (int)system_call(SYS_CONSOLE_INFO, (uint64_t)fd, (uint64_t)info, 0, 0);
}

int console_mode(int fd, enum console_mode mode)
{
    return (int)system_call(SYS_CONSOLE_MODE, (uint64_t)fd, (uint64_t)mode, 0, 0);
}

int console_foreground(int fd, int group, enum console_mode mode)
{
    return (int)system_call(SYS_CONSOLE_FOREGROUND, (uint64_t)fd, (uint64_t)group,
                            (uint64_t)mode, 0);
}

int power(enum power_action action)
{
    return (int)system_call(SYS_POWER, (uint64_t)action, 0, 0, 0);
}

int display_open(struct display_info *info)
{
    return (int)system_call(SYS_DISPLAY_OPEN, (uint64_t)info, 0, 0, 0);
}

int display_draw(int fd, const uint32_t *colours, const struct display_area *area)
{
    return (int)system_call(SYS_DISPLAY_DRAW, (uint64_t)fd, (uint64_t)colours, (uint64_t)area, 0);
}

int display_status(struct display_status *status)
{
    return (int)system_call(SYS_DISPLAY_STATUS, (uint64_t)status, 0, 0, 0);
}

int display_mode(unsigned index, struct display_mode *mode)
{
    return (int)system_call(SYS_DISPLAY_MODE, index, (uint64_t)mode, 0, 0);
}

int display_resize(int fd, int width, int height)
{
    return (int)system_call(SYS_DISPLAY_RESIZE, (uint64_t)fd, (uint64_t)width, (uint64_t)height,
                            0);
}

int display_event(int fd, struct event *event, int64_t timeout)
{
    return (int)system_call(SYS_DISPLAY_EVENT, (uint64_t)fd, (uint64_t)event, (uint64_t)timeout,
                            0);
}

int desktop_connect(void)
{
    return (int)system_call(SYS_DESKTOP_CONNECT, 0, 0, 0, 0);
}

int desktop_accept(int display)
{
    return (int)system_call(SYS_DESKTOP_ACCEPT, (uint64_t)display, 0, 0, 0);
}

int terminal_open(int columns, int rows, int fds[2])
{
    return (int)system_call(SYS_TERMINAL_OPEN, (uint64_t)columns, (uint64_t)rows, (uint64_t)fds,
                            0);
}

int terminal_resize(int fd, int columns, int rows)
{
    return (int)system_call(SYS_TERMINAL_RESIZE, (uint64_t)fd, (uint64_t)columns, (uint64_t)rows,
                            0);
}

int terminal_read(int fd, int first_row, int row_count, struct terminal_cell *cells,
                  struct terminal_state *state)
{
    return (int)system_call_5(SYS_TERMINAL_READ, (uint64_t)fd, (uint64_t)first_row,
                              (uint64_t)row_count, (uint64_t)cells, (uint64_t)state);
}

int write_all(int fd, const void *buffer, size_t count)
{
    const char *bytes = buffer;
    while (count > 0) {
        int64_t written = write(fd, bytes, count);
        if (written < 0)
            return (int)written;
        bytes += written;
        count -= (size_t)written;
    }
    return 0;
}

int write_output(const void *buffer, size_t count)
{
    int error = write_all(STDOUT, buffer, count);
    if (error == -EPIPE)
        exit(EXIT_BROKEN_PIPE);
    return error;
}

bool process_files(const char *program, char *const names[],
                   bool (*process)(int fd, const char *name))
{
    if (!names[0])
        return process(STDIN, "input");
    bool ok = true;
    for (; *names; names++) {
        int fd = open(*names, O_RDONLY);
        if (fd < 0) {
            complain(program, *names, fd);
            ok = false;
            continue;
        }
        ok &= process(fd, *names);
        close(fd);
    }
    return ok;
}

/* Collects formatted text, to write it with few system calls. */
struct text_buffer {
    int fd;
    int error; /* the first one */
    size_t length;
    char text[256];
};

static void flush(struct text_buffer *buffer)
{
    if (!buffer->error)
        buffer->error = write_all(buffer->fd, buffer->text, buffer->length);
    buffer->length = 0;
}

static void put(char c, void *context)
{
    struct text_buffer *buffer = context;
    if (buffer->length == sizeof(buffer->text))
        flush(buffer);
    buffer->text[buffer->length++] = c;
}

/* Returns 0 or an error. */
static int print(int fd, const char *format, va_list args)
{
    struct text_buffer buffer;
    buffer.fd = fd;
    buffer.error = 0;
    buffer.length = 0;
    format_text(put, &buffer, format, args);
    flush(&buffer);
    return buffer.error;
}

void printf(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    int error = print(STDOUT, format, args);
    va_end(args);
    if (error == -EPIPE)
        exit(EXIT_BROKEN_PIPE);
}

void fdprintf(int fd, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    print(fd, format, args);
    va_end(args);
}

/* Text for a buffer of limited size. */
struct string_buffer {
    char *text;
    size_t size, length;
};

static void put_in_string(char c, void *context)
{
    struct string_buffer *buffer = context;
    if (buffer->length + 1 < buffer->size)
        buffer->text[buffer->length] = c;
    buffer->length++;
}

int snprintf(char *text, size_t size, const char *format, ...)
{
    struct string_buffer buffer = { text, size, 0 };
    va_list args;
    va_start(args, format);
    format_text(put_in_string, &buffer, format, args);
    va_end(args);
    if (size > 0)
        text[buffer.length < size ? buffer.length : size - 1] = '\0';
    return (int)buffer.length;
}

void format_size(char *text, size_t size, uint64_t bytes)
{
    static const char *const units[] = { "B", "KiB", "MiB", "GiB", "TiB", "PiB" };
    size_t unit = 0;
    uint64_t tenths = bytes * 10;
    if (bytes < 1024) {
        snprintf(text, size, "%lu B", bytes);
        return;
    }
    if (bytes > UINT64_MAX / 10) { /* too large for that */
        tenths = bytes / 1024 * 10;
        unit++;
    }
    for (; tenths >= 10240 && unit + 1 < sizeof(units) / sizeof(units[0]); unit++)
        tenths /= 1024;
    snprintf(text, size, "%lu.%lu %s", tenths / 10, tenths % 10, units[unit]);
}

const char *error_text(int error)
{
    switch (error < 0 ? -error : error) {
    case EPERM:        return "not permitted";
    case ENOENT:       return "no such file or directory";
    case ESRCH:        return "no such process";
    case EINTR:        return "interrupted";
    case EIO:          return "device error";
    case E2BIG:        return "argument list too long";
    case ENOEXEC:      return "not a program that can be run";
    case EBADF:        return "bad file descriptor";
    case ECHILD:       return "no such child process";
    case EAGAIN:       return "nothing there yet";
    case ENOMEM:       return "out of memory";
    case EFAULT:       return "bad address";
    case EBUSY:        return "in use";
    case EEXIST:       return "already exists";
    case EXDEV:        return "on another file system";
    case ENODEV:       return "no such device";
    case ENOTDIR:      return "not a directory";
    case EISDIR:       return "is a directory";
    case EINVAL:       return "invalid argument";
    case EMFILE:       return "too many open files";
    case ENOTTY:       return "not the console";
    case EFBIG:        return "file too large";
    case ENOSPC:       return "no space left";
    case EROFS:        return "read-only file system";
    case EPIPE:        return "nobody reads the output";
    case ENAMETOOLONG: return "name too long";
    case ENOSYS:       return "no such system call";
    case ENOTEMPTY:    return "directory not empty";
    case ELOOP:        return "too many symbolic links";
    case ENOTSOCK:     return "not a socket";
    case EDESTADDRREQ: return "it is not known where to send this to";
    case EMSGSIZE:     return "message too long";
    case EOPNOTSUPP:   return "not possible with this type of socket";
    case EADDRINUSE:   return "port already in use";
    case EADDRNOTAVAIL: return "address not available";
    case ENETUNREACH:  return "network not reachable";
    case ECONNRESET:   return "connection aborted by the other side";
    case EISCONN:      return "already connected";
    case ENOTCONN:     return "not connected";
    case ETIMEDOUT:    return "no answer";
    case ECONNREFUSED: return "connection refused";
    case EHOSTUNREACH: return "host not reachable";
    case ENOMEDIUM:    return "no disc in the drive";
    case EMEDIUMTYPE:  return "no supported file system";
    default:           return "unknown error";
    }
}

void complain(const char *program, const char *subject, int error)
{
    fdprintf(STDERR, "%s: %s: %s\n", program, subject, error_text(error));
}

const char *base_name(const char *path)
{
    const char *name = path;
    for (const char *c = path; *c; c++) {
        if (*c == '/' && c[1] && c[1] != '/')
            name = c + 1;
    }
    return name;
}

const char *path_in_directory(const char *path, const char *target, char *buffer)
{
    struct file_status status;
    if (stat(target, &status) != 0 || status.type != INODE_DIRECTORY)
        return target;
    const char *name = base_name(path);
    if (strncmp(name, "..", 2) == 0 && (name[2] == '\0' || name[2] == '/'))
        return target;
    if (snprintf(buffer, PATH_MAX, "%s/%s", target, name) >= PATH_MAX)
        return NULL;
    return buffer;
}
