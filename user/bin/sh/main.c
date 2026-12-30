#include "sh.h"

/*
 * The shell: sh [script]. If neither the input nor the output has been redirected and there is
 * no script, it is interactive.
 */

bool interactive;
int last_status;
bool interrupted;

static bool warned; /* that there are background jobs, by the last command line */

void leave_shell(int status, int errors)
{
    if (interactive) {
        if (jobs_count() > 0 && !warned) {
            fdprintf(errors, "sh: there are background jobs; exit again to kill them\n");
            warned = true;
            return;
        }
        jobs_kill_all();
        console_mode(STDIN, CONSOLE_LINE_MODE); /* a script that started us may go on */
    }
    exit(status);
}

static struct pipeline pipeline;

/* Look for mistakes, and report the first one. */
static bool is_correct(const char *line)
{
    enum parse_result result;
    enum condition condition = ALWAYS;
    while ((result = parse_pipeline(&line, &pipeline, false)) == PARSED_PIPELINE) {
        if (pipeline.background && condition != ALWAYS) {
            fdprintf(STDERR, "sh: && and || cannot be used in the background\n");
            return false;
        }
        condition = pipeline.next;
    }
    return result == PARSED_ALL;
}

static void run_line(const char *line)
{
    /* If there is a mistake anywhere, do not run a part of it. */
    if (!is_correct(line)) {
        last_status = 2;
        return;
    }

    /* What is left out does not change the status, so "a && b || c" runs c if a or b fails. */
    interrupted = false;
    bool run = true;
    while (!interrupted) {
        enum parse_result result = parse_pipeline(&line, &pipeline, run);
        if (result == PARSE_ERROR) /* the values of variables are too long */
            last_status = 1;
        if (result != PARSED_PIPELINE)
            return;
        if (run && pipeline.count > 0)
            last_status = expand_wildcards(&pipeline) ? run_pipeline(&pipeline) : 1;
        run = pipeline.next == ALWAYS || (last_status == 0) == (pipeline.next == IF_SUCCEEDED);
    }
}

/* --- Interactive use ------------------------------------------------------- */

static void make_prompt(struct prompt *prompt)
{
    char directory[PATH_MAX];
    if (getcwd(directory, sizeof(directory)) < 0)
        strcpy(directory, "?");
    char failure[16] = "";
    if (last_status != 0)
        snprintf(failure, sizeof(failure), "[%d] ", last_status);

    snprintf(prompt->text, sizeof(prompt->text),
             "\e[1;32minflux\e[0m \e[1;34m%s\e[0m \e[31m%s\e[0m%% ", directory, failure);
    prompt->width = (int)(strlen("influx ") + strlen(directory) + strlen(" ") +
                          strlen(failure) + strlen("% "));
}

static void run_interactively(void)
{
    static struct prompt prompt;
    static char line[LINE_SIZE];
    for (;;) {
        console_foreground(STDIN, 0, CONSOLE_RAW_MODE); /* the last job had it */

        /* If the last program did not end its last line, mark that instead of hiding it. */
        struct console_info console;
        if (console_info(STDOUT, &console) == 0 && console.cursor_column > 0)
            printf("\e[7m%%\e[0m\n");
        jobs_report();

        make_prompt(&prompt);
        bool was_warned = warned;
        switch (edit_line(&prompt, line)) {
        case EDITED_LINE:
            history_add(line);
            run_line(line);
            break;
        case EDIT_CANCELLED:
            last_status = EXIT_INTERRUPTED;
            break;
        case EDIT_END:
            leave_shell(last_status, STDERR);
            break;
        }
        if (was_warned)
            warned = false;
    }
}

/* --- Scripts --------------------------------------------------------------- */

/* Read a line without the newline. The programs share our input, so take no more than that.
 * Returns false at the end. If the script cannot be read, report that and leave. */
static bool read_line(int fd, const char *name, char line[LINE_SIZE])
{
    size_t length = 0;
    char c;
    int64_t count;
    while ((count = read(fd, &c, 1)) == 1 && c != '\n') {
        if (length == LINE_SIZE - 1) {
            fdprintf(STDERR, "sh: line too long\n");
            exit(2);
        }
        line[length++] = c;
    }
    if (count < 0) {
        complain("sh", name, (int)count);
        exit(EXIT_CANNOT_RUN);
    }
    line[length] = '\0';
    return count == 1 || length > 0;
}

static void run_script(int fd, const char *name)
{
    static char line[LINE_SIZE];
    while (!interrupted && read_line(fd, name, line)) {
        jobs_report();
        run_line(line);
    }
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        int fd = open(argv[1], O_RDONLY);
        if (fd < 0) {
            complain("sh", argv[1], fd);
            return EXIT_NOT_FOUND;
        }
        run_script(fd, argv[1]);
        return last_status;
    }

    struct console_info console;
    interactive = console_info(STDOUT, &console) == 0 && console_info(STDIN, &console) == 0;
    if (!interactive) {
        run_script(STDIN, "input");
        return last_status;
    }
    if (!console.foreground) {
        fdprintf(STDERR, "sh: cannot be used in the background without a script\n");
        return 1;
    }
    run_interactively();
}
