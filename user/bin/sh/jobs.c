#include "sh.h"

#define MAX_JOBS 16

/* The jobs in the background, the oldest first. Those in scripts are not kept here. */
static struct job jobs[MAX_JOBS];
static int job_count;

/* The pipeline whose builtin is running, or NULL. Its programs can exit in the meantime. */
static struct job *current_job;

/* --- Programs that exit ---------------------------------------------------- */

void job_add_process(struct job *job, int pid)
{
    int slot = 0;
    while (job->pids[slot])
        slot++;
    job->pids[slot] = pid;
    job->running++;
    job->last_pid = pid;
}

/* Take note that a program has exited. Returns false if it is not part of the job. */
static bool note_exit(struct job *job, int pid, int status)
{
    for (int i = 0; i < MAX_COMMANDS; i++) {
        if (job->pids[i] != pid)
            continue;
        job->pids[i] = 0;
        job->running--;
        if (pid == job->last_pid)
            job->status = status;
        job->killed |= status == STATUS_KILLED;
        return true;
    }
    return false;
}

static void note_exit_in_background(int pid, int status)
{
    if (current_job && note_exit(current_job, pid, status))
        return;
    for (int i = 0; i < job_count; i++) {
        if (note_exit(&jobs[i], pid, status))
            break;
    }
}

/* Take note of all that have exited so far. */
static void update_jobs(void)
{
    int pid, status;
    while ((pid = try_wait(-1, &status)) > 0)
        note_exit_in_background(pid, status);
}

int job_finish(struct job *job)
{
    int pid, status;
    while (job->running > 0 && (pid = wait(-1, &status)) > 0) {
        if (!note_exit(job, pid, status))
            note_exit_in_background(pid, status);
    }
    if (job->killed) {
        interrupted = true;
        if (interactive)
            printf("\n"); /* after the "^C" */
        return EXIT_INTERRUPTED;
    }
    return job->status & STATUS_FAULT ? EXIT_CRASHED : job->status; /* the kernel reported it */
}

/* --- The background jobs --------------------------------------------------- */

void jobs_set_current(struct job *job)
{
    current_job = job;
}

bool jobs_have_room(void)
{
    return job_count < MAX_JOBS;
}

void jobs_add(const struct job *job)
{
    /* The last job always has the highest number. */
    int number = job_count > 0 ? jobs[job_count - 1].number + 1 : 1;
    jobs[job_count] = *job;
    jobs[job_count++].number = number;
    printf("[%d] %d\n", number, job->group);
}

static void remove_job(int index)
{
    job_count--;
    memmove(&jobs[index], &jobs[index + 1], (size_t)(job_count - index) * sizeof(jobs[0]));
}

static void print_job(int fd, const struct job *job)
{
    char state[16] = "done";
    if (job->running > 0)
        strcpy(state, "running");
    else if (job->killed)
        strcpy(state, "killed");
    else if (job->status & STATUS_FAULT)
        strcpy(state, "crashed");
    else if (job->status != 0)
        snprintf(state, sizeof(state), "exit %d", job->status);
    fdprintf(fd, "[%d]  %c %-10s %s\n", job->number, job == &jobs[job_count - 1] ? '+' : ' ',
             state, job->text);
}

/* Print the jobs, or just those that have ended, and forget the latter. */
static void print_jobs(int fd, bool all)
{
    update_jobs();
    for (int i = 0; i < job_count; i++) {
        if (all || jobs[i].running == 0)
            print_job(fd, &jobs[i]);
    }
    for (int i = job_count - 1; i >= 0; i--) {
        if (jobs[i].running == 0)
            remove_job(i);
    }
}

void jobs_report(void)
{
    print_jobs(STDOUT, false);
}

int jobs_count(void)
{
    update_jobs();
    int count = 0;
    for (int i = 0; i < job_count; i++)
        count += jobs[i].running > 0;
    return count;
}

void jobs_kill_all(void)
{
    for (int i = 0; i < job_count; i++)
        kill(jobs[i].group);
}

/* --- Commands -------------------------------------------------------------- */

/* Returns -1 if the text is not a number. */
static int parse_number(const char *text)
{
    int number = 0;
    const char *c = text;
    for (; *c >= '0' && *c <= '9' && number < 100000000; c++)
        number = number * 10 + *c - '0';
    return c > text && !*c ? number : -1;
}

/* Find a job by its number. Returns NULL after reporting to `errors` that there is none. */
static struct job *find_job(const char *command, const char *text, int errors)
{
    int number = parse_number(*text == '%' ? text + 1 : text);
    for (int i = 0; i < job_count; i++) {
        if (jobs[i].number == number)
            return &jobs[i];
    }
    fdprintf(errors, "%s: %s: no such job\n", command, text);
    return NULL;
}

int run_jobs(int argc, char *const argv[], const int files[3])
{
    (void)argc;
    (void)argv;
    print_jobs(files[STDOUT], true);
    return 0;
}

/* fg [%job]: wait for a job in the foreground, by default the last one. */
int run_fg(int argc, char *const argv[], const int files[3])
{
    if (argc < 2 && job_count == 0) {
        fdprintf(files[STDERR], "fg: there are no jobs\n");
        return 1;
    }
    struct job *job = argc < 2 ? &jobs[job_count - 1] : find_job("fg", argv[1], files[STDERR]);
    if (!job)
        return 1;
    fdprintf(files[STDOUT], "%s\n", job->text);
    console_foreground(STDIN, job->group, CONSOLE_LINE_MODE);
    int code = job_finish(job);
    remove_job((int)(job - jobs));
    return code;
}

/* kill %job|group...: the number of the group is the one shown when the job starts. */
int run_kill(int argc, char *const argv[], const int files[3])
{
    if (argc < 2) {
        fdprintf(files[STDERR], "usage: kill %%job...\n");
        return 2;
    }
    int code = 0;
    for (int i = 1; i < argc; i++) {
        bool is_job = argv[i][0] == '%';
        const struct job *job = is_job ? find_job("kill", argv[i], files[STDERR]) : NULL;
        int error = -ESRCH;
        if (job || !is_job) {
            error = kill(job ? job->group : parse_number(argv[i]));
            if (error)
                fdprintf(files[STDERR], "kill: %s: %s\n", argv[i], error_text(error));
        }
        if (error)
            code = 1;
    }
    return code;
}
