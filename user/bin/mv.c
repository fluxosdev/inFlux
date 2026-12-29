#include <influx.h>

/* mv source... target: rename or move, into the target if that is a directory. */

static bool move(const char *source, const char *target)
{
    char buffer[PATH_MAX];
    target = path_in_directory(source, target, buffer);
    int error = target ? rename(source, target) : -ENAMETOOLONG;
    if (error)
        fdprintf(STDERR, "mv: %s to %s: %s\n", source, target ? target : "target",
                 error_text(error));
    return !error;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fdprintf(STDERR, "usage: mv source... target\n");
        return 2;
    }
    const char *target = argv[argc - 1];
    struct file_status status;
    if (argc > 3 && (stat(target, &status) != 0 || status.type != INODE_DIRECTORY)) {
        complain("mv", target, ENOTDIR);
        return 1;
    }
    int result = 0;
    for (int i = 1; i < argc - 1; i++) {
        if (!move(argv[i], target))
            result = 1;
    }
    return result;
}
