#include "sh.h"

/* --- Programs -------------------------------------------------------------- */

static bool has_slash(const char *name)
{
    while (*name && *name != '/')
        name++;
    return *name;
}

static int spawn_program(char *const argv[], const int files[3], int group)
{
    if (has_slash(argv[0]))
        return spawn_in_group(argv[0], argv, files, group);
    char path[PATH_MAX];
    if (snprintf(path, sizeof(path), "/bin/%s", argv[0]) >= PATH_MAX)
        return -ENAMETOOLONG;
    return spawn_in_group(path, argv, files, group);
}

/* Start a program as part of a job. Returns 0 or an exit code that tells what went wrong. */
static int start_program(char *const argv[], const int files[3], struct job *job,
                         bool background)
{
    int group = GROUP_INHERIT;
    if (interactive) /* the first one creates the group for all */
        group = job->group ? job->group : background ? GROUP_NEW : GROUP_FOREGROUND;

    int pid = spawn_program(argv, files, group);
    if (pid == -ENOENT) {
        fdprintf(files[STDERR], "sh: command not found: %s\n", argv[0]);
        return EXIT_NOT_FOUND;
    }
    if (pid < 0) {
        fdprintf(files[STDERR], "sh: %s: %s\n", argv[0], error_text(pid));
        return EXIT_CANNOT_RUN;
    }
    if (interactive && !job->group)
        job->group = pid;
    job_add_process(job, pid);
    return 0;
}

/* --- Files ----------------------------------------------------------------- */

/* Close what a command got as its standard files, except for our own. */
static void close_files(const int files[3])
{
    for (int i = 0; i < 3; i++) {
        if (files[i] > STDERR)
            close(files[i]);
    }
}

/* Create a pipe. Returns false after reporting an error. */
static bool create_pipe(int *read_end, int *write_end)
{
    int fds[2];
    int error = pipe(fds);
    if (error) {
        complain("sh", "pipe", error);
        return false;
    }
    *read_end = fds[0];
    *write_end = fds[1];
    return true;
}

/* Open what the standard files are redirected to. */
static bool redirect(const struct command *command, int files[3])
{
    for (int i = 0; i < command->redirection_count; i++) {
        const struct redirection *redirection = &command->redirections[i];
        int fd = open(redirection->path, redirection->flags);
        if (fd < 0) {
            complain("sh", redirection->path, fd);
            return false;
        }
        if (files[redirection->fd] > STDERR)
            close(files[redirection->fd]);
        files[redirection->fd] = fd;
    }
    return true;
}

/* --- Pipelines ------------------------------------------------------------- */

/* Builtins run in the shell itself, while it starts everything else. That limits where they can
 * be used. */
static bool check_builtins(const struct pipeline *pipeline)
{
    for (int i = 0; i < pipeline->count; i++) {
        const struct command *command = &pipeline->commands[i];
        const struct builtin *builtin = command->argc ? find_builtin(command->argv[0]) : NULL;
        const char *problem = NULL;
        if (builtin && pipeline->background)
            problem = "cannot run in the background";
        else if (builtin && pipeline->count > 1 && !builtin->prints)
            problem = "cannot be used in a pipeline";
        else if (builtin && i > 0)
            problem = "can only be the start of a pipeline";
        if (problem) {
            fdprintf(STDERR, "sh: %s %s\n", builtin->name, problem);
            return false;
        }
    }
    return true;
}

/* Start all programs of a pipeline. If the first command is a builtin, it is left out, and
 * `builtin_files` are what its standard files have to be. Returns false if it cannot run. */
static bool start_commands(const struct pipeline *pipeline, bool first_is_builtin,
                           int builtin_files[3], struct job *job)
{
    bool builtin_ready = false;
    int input = STDIN; /* of the next command */
    if (pipeline->background && !interactive) {
        /* It must not compete with the script for the input, so it gets an empty one. */
        int unused;
        if (!create_pipe(&input, &unused)) {
            job->status = 1;
            return false;
        }
        close(unused);
    }

    for (int i = 0; i < pipeline->count; i++) {
        const struct command *command = &pipeline->commands[i];
        int files[3] = { input, STDOUT, STDERR };
        input = STDIN;
        job->last_pid = 0; /* only the last command counts */
        job->status = 1;
        if (i + 1 < pipeline->count && !create_pipe(&input, &files[STDOUT])) {
            close_files(files);
            break;
        }
        if (redirect(command, files)) {
            job->status = 0;
            if (i == 0 && first_is_builtin) {
                memcpy(builtin_files, files, sizeof(files));
                builtin_ready = true;
                continue;
            }
            if (command->argc > 0)
                job->status = start_program(command->argv, files, job, pipeline->background);
        }
        close_files(files);
    }
    return builtin_ready;
}

int run_pipeline(const struct pipeline *pipeline)
{
    if (!check_builtins(pipeline))
        return 1;
    if (pipeline->background && interactive && !jobs_have_room()) {
        fdprintf(STDERR, "sh: too many background jobs\n");
        return 1;
    }

    const struct command *first = &pipeline->commands[0];
    for (int i = 0; i < first->assignment_count; i++) {
        if (!set_variable(first->assignments[i]))
            return 1;
    }

    static struct job job;
    memset(&job, 0, sizeof(job));
    strcpy(job.text, pipeline->source);
    const struct builtin *builtin = first->argc ? find_builtin(first->argv[0]) : NULL;
    int files[3];
    if (start_commands(pipeline, builtin, files, &job)) {
        /* Now somebody reads what it prints, however much that is. */
        jobs_set_current(&job);
        int code = builtin->run(first->argc, first->argv, files);
        jobs_set_current(NULL);
        close_files(files);
        if (pipeline->count == 1)
            job.status = code;
    }

    if (!pipeline->background || job.running == 0)
        return job_finish(&job);
    if (interactive)
        jobs_add(&job);
    return 0;
}
