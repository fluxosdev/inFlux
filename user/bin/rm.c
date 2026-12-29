#include <influx.h>

/* rm [-f] [-r] path...: remove files, and with -r also directories with all they contain. With
 * -f, it is not an error if something does not exist. */

/* Get the name of any entry of a directory. Returns 1, or 0 if it is empty. */
static int find_entry(const char *path, struct directory_entry *entry)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return fd;
    int result = read_directory(fd, entry);
    close(fd);
    return result;
}

/* Rather than recursively, go down to something that can be removed, then try again one level
 * up, until everything is gone. */
static int remove_tree(const char *root)
{
    char path[PATH_MAX];
    size_t root_length = strlen(root), length = root_length;
    if (length >= sizeof(path))
        return -ENAMETOOLONG;
    memcpy(path, root, length + 1);

    for (;;) {
        int error = remove(path);
        if (!error) {
            if (length == root_length)
                return 0;
            while (path[--length] != '/')
                ;
            path[length] = '\0';
            continue;
        }
        if (error != -ENOTEMPTY)
            return error;

        struct directory_entry entry;
        error = find_entry(path, &entry);
        if (error < 0)
            return error;
        if (error == 0)
            continue; /* somebody else has emptied it */
        size_t name_length = strlen(entry.name);
        if (length + 1 + name_length >= sizeof(path))
            return -ENAMETOOLONG;
        path[length++] = '/';
        memcpy(path + length, entry.name, name_length + 1);
        length += name_length;
    }
}

static int remove_file(const char *path)
{
    struct file_status status;
    int error = stat(path, &status);
    if (error)
        return error;
    return status.type == INODE_DIRECTORY ? -EISDIR : remove(path);
}

int main(int argc, char **argv)
{
    bool force = false, recursive = false;
    int first = 1;
    for (; first < argc && argv[first][0] == '-' && argv[first][1]; first++) {
        for (const char *option = argv[first] + 1; *option; option++) {
            if (*option == 'f') {
                force = true;
            } else if (*option == 'r') {
                recursive = true;
            } else {
                first = argc; /* show how it is done */
                force = false;
                break;
            }
        }
        if (first == argc)
            break;
    }
    if (first >= argc && !force) {
        fdprintf(STDERR, "usage: rm [-f] [-r] path...\n");
        return 2;
    }

    int status = 0;
    for (int i = first; i < argc; i++) {
        int error = recursive ? remove_tree(argv[i]) : remove_file(argv[i]);
        if (error && !(force && error == -ENOENT)) {
            complain("rm", argv[i], error);
            status = 1;
        }
    }
    return status;
}
