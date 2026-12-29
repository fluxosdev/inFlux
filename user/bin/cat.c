#include <influx.h>

/* cat [file...]: print files one after another, or the input if there are none. */

static bool copy(int fd, const char *name)
{
    static char buffer[16 * 1024];
    int64_t count;
    while ((count = read(fd, buffer, sizeof(buffer))) > 0) {
        int error = write_output(buffer, (size_t)count);
        if (error) {
            complain("cat", "output", error);
            exit(1);
        }
    }
    if (count < 0)
        complain("cat", name, (int)count);
    return count == 0;
}

int main(int argc, char **argv)
{
    (void)argc;
    return process_files("cat", argv + 1, copy) ? 0 : 1;
}
