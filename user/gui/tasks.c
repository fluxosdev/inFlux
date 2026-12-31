#include <gui.h>

/*
 * Starting other programs. Tasks work in the background, such as cp for the file manager. This way
 * its window does not stand still while files are copied. Their errors go to a file, because a pipe
 * would have to be read all the time.
 */

#define DIRECTORY "/tmp"

struct task {
    int pid;
    char file[32];
    struct window *window;
    void (*finished)(struct window *window, const char *errors);
    struct task *next;
};

static struct task *tasks;

int task_start(char *const arguments[], struct window *window,
               void (*finished)(struct window *window, const char *errors))
{
    static unsigned number;
    struct task *task = malloc(sizeof(*task));
    if (!task)
        return -ENOMEM;
    *task = (struct task){ .window = window, .finished = finished };
    mkdir(DIRECTORY); /* most likely it exists */
    snprintf(task->file, sizeof(task->file), DIRECTORY "/task-%d-%u", getpid(), ++number);
    int fd = open(task->file, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND);
    if (fd < 0) {
        free(task);
        return fd;
    }

    char path[PATH_MAX];
    snprintf(path, sizeof(path), "/bin/%s", arguments[0]);
    task->pid = spawn_in_group(path, arguments, (const int[]){ STDIN, fd, fd }, GROUP_NEW);
    close(fd);
    if (task->pid < 0) {
        int error = task->pid;
        remove(task->file);
        free(task);
        return error;
    }
    task->next = tasks;
    tasks = task;
    return 0;
}

/* Take note of how a task has ended. */
static void finish(struct task *task, int status)
{
    static char errors[256];
    int64_t length = 0;
    int fd = open(task->file, O_RDONLY);
    if (fd >= 0) {
        length = read(fd, errors, sizeof(errors) - 1);
        close(fd);
    }
    errors[length > 0 ? length : 0] = '\0';
    if (length > 0 && errors[length - 1] == '\n')
        errors[length - 1] = '\0';
    remove(task->file);
    if (status == 0)
        errors[0] = '\0';
    else if (!errors[0])
        strcpy(errors, "This did not work.");
    task->finished(task->window, errors);
    free(task);
}

bool tasks_update(void)
{
    int pid, status;
    while ((pid = try_wait(-1, &status)) > 0) { /* it can also be from launch() */
        struct task **link = &tasks;
        while (*link && (*link)->pid != pid)
            link = &(*link)->next;
        struct task *task = *link;
        if (!task)
            continue;
        *link = task->next;
        finish(task, status);
    }
    return tasks;
}

void tasks_forget(const struct window *window)
{
    for (struct task *task = tasks; task; task = task->next) {
        if (task->window == window)
            task->window = NULL;
    }
}

void launch(struct window *owner, char *const arguments[])
{
    char path[PATH_MAX], message[PATH_MAX + 64];
    snprintf(path, sizeof(path), "/bin/%s", arguments[0]);
    int pid = spawn_in_group(path, arguments, NULL, GROUP_NEW);
    if (pid >= 0)
        return;
    snprintf(message, sizeof(message), "%s cannot be started: %s.", path, error_text(pid));
    dialog_error(owner, message);
}
