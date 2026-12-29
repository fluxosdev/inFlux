#include <influx.h>

static int remove_directory(const char *path)
{
    struct file_status status;
    int error = stat(path, &status);
    if (error)
        return error;
    return status.type == INODE_DIRECTORY ? remove(path) : -ENOTDIR;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fdprintf(STDERR, "usage: rmdir directory...\n");
        return 2;
    }
    int status = 0;
    for (int i = 1; i < argc; i++) {
        int error = remove_directory(argv[i]);
        if (error) {
            complain("rmdir", argv[i], error);
            status = 1;
        }
    }
    return status;
}
