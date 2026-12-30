#include <influx.h>

/* rm [-f] [-r] path...: remove files, and with -r also directories with all they contain. With
 * -f, it is not an error if something does not exist. */

static int remove_file(const char *path)
{
    struct file_status status;
    int error = stat(path, &status);
    if (error)
        return error;
    return status.type == INODE_DIRECTORY ? -EISDIR : remove(path);
}

/* Whether the error means that there is nothing at a path. That is also so if part of the path is
 * not a directory. */
static bool is_missing(int error)
{
    return error == -ENOENT || error == -ENOTDIR;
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
        if (error && !(force && is_missing(error))) {
            complain("rm", argv[i], error);
            status = 1;
        }
    }
    return status;
}
