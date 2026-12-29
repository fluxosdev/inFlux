#include <influx.h>

/* touch file...: create files that do not exist yet. */

static int touch(const char *path)
{
    struct file_status status;
    if (stat(path, &status) == 0)
        return 0;
    int fd = open(path, O_WRONLY | O_CREAT);
    if (fd < 0)
        return fd;
    return close(fd);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fdprintf(STDERR, "usage: touch file...\n");
        return 2;
    }
    int status = 0;
    for (int i = 1; i < argc; i++) {
        int error = touch(argv[i]);
        if (error) {
            complain("touch", argv[i], error);
            status = 1;
        }
    }
    return status;
}
