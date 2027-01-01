#include "browser.h"

/* The files in which the browser keeps something for the next time. */

char *file_read(const char *path, size_t most, size_t *length)
{
    struct file_status status;
    *length = 0;
    if (stat(path, &status) != 0 || status.type != INODE_FILE || status.size > most)
        return NULL;
    int fd = open(path, O_RDONLY);
    char *data = fd < 0 ? NULL : malloc(status.size + 1);
    for (int64_t count; data && *length < status.size &&
                        (count = read(fd, data + *length, status.size - *length)) > 0;)
        *length += (size_t)count;
    if (fd >= 0)
        close(fd);
    if (data)
        data[*length] = '\0';
    return data;
}

int file_write(const char *path, const char *data, size_t length)
{
    char new_path[PATH_MAX];
    if (snprintf(new_path, sizeof(new_path), "%s-%d", path, getpid()) >= (int)sizeof(new_path))
        return -ENAMETOOLONG;
    int fd = open(new_path, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0)
        return fd;
    int error = write_all(fd, data, length), close_error = close(fd);
    error = error ? error : close_error;
    if (!error)
        error = rename(new_path, path); /* so there always is a complete one */
    if (error)
        remove(new_path);
    return error;
}
