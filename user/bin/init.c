#include <sound.h>

/* The first program. The kernel starts it at boot, and it must never exit: it keeps the desktop
 * running, or a shell on the console if there is no screen for that. When the desktop ends, which
 * should not happen, there is a shell before it is started again. With the argument "text" there is
 * just the shell. */

#define DESKTOP "/bin/desktop"
#define SHELL   "/bin/sh"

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

/* Set the volume to what it was before the restart. Without a sound card this has no effect. */
static void restore_volume(void)
{
    struct sound_preferences preferences;
    load_sound_preferences(&preferences);
    configure_sound(&preferences.settings);
}

/* Run a program in a directory until it ends. Returns false if that is not possible. */
static bool run(const char *path, const char *directory)
{
    chdir(directory);
    char *const arguments[] = { (char *)path, NULL };
    int pid = spawn_in_group(path, arguments, NULL, GROUP_FOREGROUND);
    chdir("/"); /* so that nothing is in use because of us */
    if (pid < 0) {
        complain("init", path, pid);
        return false;
    }
    wait(pid, NULL);
    return true;
}

int main(int argc, char **argv)
{
    bool text_only = argc > 1 && strcmp(argv[1], "text") == 0;
    print_file("/etc/motd");
    restore_volume();
    for (;;) {
        if (!text_only)
            run(DESKTOP, "/");
        if (!run(SHELL, home_directory()))
            return 1;
        sleep(100); /* in case they fail right away, do not keep the system busy with that */
    }
}
