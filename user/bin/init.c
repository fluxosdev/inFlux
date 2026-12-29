#include <influx.h>

/* The first program. The kernel starts it at boot, and it must never exit: it keeps a shell
 * running in the foreground of the console. */

#define SHELL "/bin/sh"

static void print_file(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return;
    char buffer[256];
    for (int64_t count; (count = read(fd, buffer, sizeof(buffer))) > 0;)
        write_all(STDOUT, buffer, (size_t)count);
    close(fd);
}

int main(void)
{
    print_file("/etc/motd");
    for (;;) {
        char *const arguments[] = { SHELL, NULL };
        int pid = spawn_in_group(SHELL, arguments, NULL, GROUP_FOREGROUND);
        if (pid < 0) {
            complain("init", SHELL, pid);
            return 1;
        }
        wait(pid, NULL);
        sleep(100); /* in case it fails right away, do not keep the system busy with that */
    }
}
