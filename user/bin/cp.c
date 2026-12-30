#include <copy.h>

/* cp [-r] source... target: copy files, and with -r also directories with all they contain, into
 * the target if that is a directory. */

int main(int argc, char **argv)
{
    static struct copier copier = { .program = "cp" };
    int first = 1;
    for (; first < argc && strcmp(argv[first], "-r") == 0; first++)
        copier.with_directories = true;
    if (argc - first < 2 || argv[first][0] == '-') {
        fdprintf(STDERR, "usage: cp [-r] source... target\n");
        return 2;
    }

    const char *target = argv[argc - 1];
    struct file_status status;
    if (argc - first > 2 && (stat(target, &status) != 0 || status.type != INODE_DIRECTORY)) {
        complain("cp", target, ENOTDIR);
        return 1;
    }
    int result = 0;
    for (int i = first; i < argc - 1; i++) {
        char buffer[PATH_MAX];
        const char *path = path_in_directory(argv[i], target, buffer);
        if (!path)
            complain("cp", argv[i], ENAMETOOLONG);
        if (!path || !copy(&copier, argv[i], path))
            result = 1;
    }
    return result;
}
