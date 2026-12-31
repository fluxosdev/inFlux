#pragma once

#include <influx.h>

#define LINE_SIZE        1024 /* longest command line, with the terminator */
#define MAX_REDIRECTIONS 8
#define MAX_COMMANDS     16 /* in a pipeline */

/* What the variables and "~" in a pipeline can add to its text, and how long that can get. */
#define MAX_VALUES (8 * 1024)
#define TEXT_SIZE  (2 * LINE_SIZE + MAX_VALUES)

/* Exit codes with a special meaning, the same as in other shells. */
#define EXIT_CANNOT_RUN  126
#define EXIT_NOT_FOUND   127
#define EXIT_INTERRUPTED 130
#define EXIT_CRASHED     139

/* --- main.c ---------------------------------------------------------------- */

/* Whether commands are typed by a user, or come from a script. Only then there is job control:
 * every pipeline is a process group of its own, and one of them, or the shell, is in the
 * foreground. In scripts all belongs to the group of the shell. */
extern bool interactive;

/* The exit code of the last pipeline. */
extern int last_status;

/* Set when a program in the foreground has been killed, most likely with Ctrl-C. The rest of the
 * command line or script is not run then. */
extern bool interrupted;

/* Leave the shell, unless there are background jobs and the user has not been told. That is then
 * written to `errors`. */
void leave_shell(int status, int errors);

/* --- parser.c -------------------------------------------------------------- */

struct redirection {
    int fd;
    const char *path;
    int flags; /* for open() */
};

struct command {
    int argc;    /* can be 0, for example if there are just redirections */
    char **argv; /* ends with NULL */
    int assignment_count; /* 0 if there are arguments, or other commands in the pipeline */
    char **assignments;   /* each is "name=value" */
    int redirection_count;
    struct redirection redirections[MAX_REDIRECTIONS];
};

/* When to run what follows a pipeline. */
enum condition {
    ALWAYS,
    IF_SUCCEEDED, /* after "&&" */
    IF_FAILED,    /* after "||" */
};

/* Commands of which each reads what the one before it prints. */
struct pipeline {
    int count; /* 0 if there was nothing between two separators */
    struct command commands[MAX_COMMANDS];
    bool background;
    enum condition next;
    char source[LINE_SIZE]; /* as it was typed */

    /* What the commands consist of. There is enough room for any line, as words are at least a
     * character apart, and so are commands. */
    char text[TEXT_SIZE];
    bool unquoted[TEXT_SIZE]; /* whether a character of the text can be a wildcard */
    char *words[LINE_SIZE];
};

enum parse_result {
    PARSED_PIPELINE,
    PARSED_ALL,  /* there was nothing left */
    PARSE_ERROR, /* and it has been reported */
};

/*
 * Take the next pipeline from *line and advance it. Pipelines end with ";", "&&" or "||", or with
 * "&" to run in the background, and their commands are separated by "|". Words are separated by
 * blanks, quotes and backslashes work as usual, "#" starts a comment, "<", ">", ">>", "2>" and
 * "2>>" redirect, and "name=value" sets a variable. Wildcards are not replaced yet.
 *
 * "$name", "${name}" and "$?", which is `last_status`, are replaced by their values if `expand` is
 * set. A value is never split into words, and nothing in it has a special meaning. The same is true
 * for "~" at the start of a word or value, alone or before a slash, which means HOME. Without
 * `expand`, this is just good for finding mistakes and the end of the pipeline.
 */
enum parse_result parse_pipeline(const char **line, struct pipeline *pipeline, bool expand);

/* --- wildcards.c ----------------------------------------------------------- */

/*
 * Replace words with wildcards by the files that they match now, sorted by name: "*" is any text,
 * "?" one character, "[a-z_]" one of these and "[!a-z_]" any other. None of them matches a slash,
 * or a dot at the start of a name. Returns false after reporting an error, which it also is if
 * there are no such files, or more than one for a redirection.
 *
 * The commands then refer to memory that the next call uses again.
 */
bool expand_wildcards(struct pipeline *pipeline);

/* --- variables.c ----------------------------------------------------------- */

/* The length of the name that a text starts with, or 0 if there is none. */
size_t name_length(const char *text);

/* The value of a variable, which is empty if it has not been set. */
const char *get_variable(const char *name, size_t length);

/* Set a variable to what comes after the "=". Returns false after reporting an error. */
bool set_variable(const char *assignment);

int run_set(int argc, char *const argv[], const int files[3]);
int run_unset(int argc, char *const argv[], const int files[3]);

/* --- run.c ----------------------------------------------------------------- */

/* Run a pipeline. Returns its exit code, or 0 for one that now runs in the background. */
int run_pipeline(const struct pipeline *pipeline);

/* --- builtins.c ------------------------------------------------------------ */

/* A command that is part of the shell. It can be redirected like a program, so it has to use
 * `files` and not the standard files of the shell. */
struct builtin {
    const char *name;
    int (*run)(int argc, char *const argv[], const int files[3]);
    bool prints; /* that is all it does, so it can be the start of a pipeline */
};

/* Returns NULL if there is none with this name. */
const struct builtin *find_builtin(const char *name);

/* --- jobs.c ---------------------------------------------------------------- */

/* A pipeline that has been started. */
struct job {
    int number;             /* what the user calls it, if it is in the background */
    int group;              /* 0 in scripts */
    int pids[MAX_COMMANDS]; /* of the programs that have not exited */
    int running;            /* how many those are */
    int last_pid;           /* the program that decides about the status */
    int status;             /* see STATUS_FAULT */
    bool killed;            /* at least one of the programs */
    char text[LINE_SIZE];
};

/* Add a program that has just been started. */
void job_add_process(struct job *job, int pid);

/* Wait until all programs of a job in the foreground have exited. Returns its exit code. */
int job_finish(struct job *job);

/* Say which job a builtin is about to run for, or NULL after that. When the builtin looks for
 * programs that have exited, it can come across those of its own pipeline. */
void jobs_set_current(struct job *job);

/* Remember a job that runs in the background, and tell the user its number. There must be room,
 * which can be checked before starting it. */
bool jobs_have_room(void);
void jobs_add(const struct job *job);

/* Print those that have ended since the last time, and forget them. In scripts just the latter. */
void jobs_report(void);

/* How many still run. */
int jobs_count(void);
void jobs_kill_all(void);

int run_jobs(int argc, char *const argv[], const int files[3]);
int run_fg(int argc, char *const argv[], const int files[3]);
int run_kill(int argc, char *const argv[], const int files[3]);

/* --- editor.c -------------------------------------------------------------- */

struct prompt {
    char text[PATH_MAX + 64];
    int width; /* in columns; the text also contains escape sequences */
};

enum edit_result {
    EDITED_LINE,
    EDIT_CANCELLED, /* with Ctrl-C */
    EDIT_END,       /* Ctrl-D in an empty line, or an error */
};

/* Let the user type a command line on the console, which must be in raw mode. */
enum edit_result edit_line(const struct prompt *prompt, char line[LINE_SIZE]);

/* --- history.c ------------------------------------------------------------- */

/* Remember a line, unless it is blank or the same as the last one. */
void history_add(const char *line);

/* Get a line by its age: 1 is the last one. Returns NULL if there is none. */
const char *history_get(int age);

/* Print all lines, the oldest first. */
void history_print(int fd);
