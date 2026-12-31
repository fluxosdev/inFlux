#include <gui.h>

/*
 * What has been copied or cut is in files, so it is still there when the program has ended. Whoever
 * changes one tells the others through the desktop.
 */

#define DIRECTORY "/tmp"

static const char *const paths[CLIPBOARD_KINDS] = {
    [CLIPBOARD_TEXT] = DIRECTORY "/clipboard-text",
    [CLIPBOARD_FILE] = DIRECTORY "/clipboard-file",
};

/* What is known of them. */
static struct {
    bool is_known;
    char *data; /* or NULL */
    size_t length;
} contents[CLIPBOARD_KINDS];

int clipboard_set(enum clipboard kind, const char *data, size_t length)
{
    char new_path[PATH_MAX];
    snprintf(new_path, sizeof(new_path), DIRECTORY "/clipboard-%d", getpid());
    mkdir(DIRECTORY); /* most likely it exists */
    int fd = open(new_path, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0)
        return fd;
    int error = write_all(fd, data, length);
    close(fd);
    if (!error)
        error = rename(new_path, paths[kind]);
    if (error) {
        remove(new_path);
        return error;
    }
    clipboard_changed();
    clipboard_announce();
    return 0;
}

static void load(enum clipboard kind)
{
    struct file_status status;
    contents[kind].is_known = true;
    if (stat(paths[kind], &status) != 0 || status.type != INODE_FILE || status.size == 0)
        return;
    int fd = open(paths[kind], O_RDONLY);
    char *data = fd < 0 ? NULL : malloc(status.size + 1);
    size_t length = 0;
    for (int64_t count; data && length < status.size &&
                        (count = read(fd, data + length, status.size - length)) > 0;)
        length += (size_t)count;
    if (fd >= 0)
        close(fd);
    if (length == 0) {
        free(data);
        return;
    }
    data[length] = '\0';
    contents[kind].data = data;
    contents[kind].length = length;
}

const char *clipboard_get(enum clipboard kind, size_t *length)
{
    if (!contents[kind].is_known)
        load(kind);
    *length = contents[kind].length;
    return contents[kind].data;
}

void clipboard_changed(void)
{
    for (enum clipboard kind = 0; kind < CLIPBOARD_KINDS; kind++) {
        free(contents[kind].data);
        contents[kind].data = NULL;
        contents[kind].length = 0;
        contents[kind].is_known = false;
    }
}
