#include <influx.h>

/* cp source... target: copy files, into the target if that is a directory. */

static bool copy_contents(int from, int to, const char *source, const char *target)
{
    static char buffer[16 * 1024];
    int64_t count;
    while ((count = read(from, buffer, sizeof(buffer))) > 0) {
        int error = write_all(to, buffer, (size_t)count);
        if (error) {
            complain("cp", target, error);
            return false;
        }
    }
    if (count < 0)
        complain("cp", source, (int)count);
    return count == 0;
}

static bool copy(const char *source, const char *target)
{
    char buffer[PATH_MAX];
    target = path_in_directory(source, target, buffer);
    if (!target) {
        complain("cp", source, ENAMETOOLONG);
        return false;
    }

    /* Opening the target discards its contents, so make sure first that all is well. */
    struct file_status from_status, to_status;
    int error = stat(source, &from_status);
    if (!error && from_status.type == INODE_DIRECTORY)
        error = -EISDIR;
    if (error) {
        complain("cp", source, error);
        return false;
    }
    if (stat(target, &to_status) == 0 && to_status.id == from_status.id) {
        fdprintf(STDERR, "cp: %s and %s are the same file\n", source, target);
        return false;
    }

    int from = open(source, O_RDONLY);
    if (from < 0) {
        complain("cp", source, from);
        return false;
    }
    int to = open(target, O_WRONLY | O_CREAT | O_TRUNC);
    if (to < 0) {
        complain("cp", target, to);
        close(from);
        return false;
    }
    bool copied = copy_contents(from, to, source, target);
    close(from);
    close(to);
    return copied;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fdprintf(STDERR, "usage: cp source... target\n");
        return 2;
    }
    const char *target = argv[argc - 1];
    struct file_status status;
    if (argc > 3 && (stat(target, &status) != 0 || status.type != INODE_DIRECTORY)) {
        complain("cp", target, ENOTDIR);
        return 1;
    }
    int result = 0;
    for (int i = 1; i < argc - 1; i++) {
        if (!copy(argv[i], target))
            result = 1;
    }
    return result;
}
