#include "sh.h"

static int run_cd(int argc, char *const argv[], const int files[3])
{
    if (argc > 2) {
        fdprintf(files[STDERR], "cd: too many arguments\n");
        return 1;
    }
    const char *path = argc > 1 ? argv[1] : home_directory();
    int error = chdir(path);
    if (error)
        fdprintf(files[STDERR], "cd: %s: %s\n", path, error_text(error));
    return error ? 1 : 0;
}

static int run_exit(int argc, char *const argv[], const int files[3])
{
    int code = argc > 1 ? 0 : last_status;
    const char *c = argc > 1 ? argv[1] : "";
    for (; *c >= '0' && *c <= '9' && code <= 255; c++)
        code = code * 10 + *c - '0';
    if (*c || code > 255) {
        fdprintf(files[STDERR], "exit: %s: expected a number from 0 to 255\n", argv[1]);
        return 2;
    }
    leave_shell(code, files[STDERR]);
    return 1;
}

static int run_history(int argc, char *const argv[], const int files[3])
{
    (void)argc;
    (void)argv;
    history_print(files[STDOUT]);
    return 0;
}

static int run_help(int argc, char *const argv[], const int files[3])
{
    (void)argc;
    (void)argv;
    fdprintf(files[STDOUT],
             "Files      ls [-a] [-l], cat, cp [-r], mv, rm [-f] [-r], touch, mkdir, rmdir, pwd\n"
             "Disks      lsblk, mount [-r] disk directory, umount directory, mkfs [-f] [-n name] disk\n"
             "Text       grep [-v] text, head [-n lines], wc, echo [-n]\n"
             "Network    ifconfig, ping [-c count] host, wget [-O file] url, nc [-l] [-u] [host] port,\n"
             "           netstat\n"
             "Other      play file.wav, sleep, clear, hello, sh [script]\n"
             "Desktop    paint [picture], audioplayer [file.wav]\n"
             "Shell      cd, history, set, unset, exit, help\n"
             "Jobs       jobs, fg [%%job], kill %%job\n"
             "Syntax     a; b   'quotes' \"quotes\" \\   # comment\n"
             "           a | b (b reads what a prints)   a & (run in the background)\n"
             "           a && b (b only if a succeeds)   a || b (b only if a fails)\n"
             "Variables  name=value   $name ${name}   $? (last exit code)\n"
             "Home       ~ and ~/name mean " HOME " and " HOME "/name, and so does cd alone\n"
             "Wildcards  *  any text   ?  any character   [a-z] [!a-z]  one of these, or not\n"
             "Redirect   < input   > output   >> append   2> errors\n"
             "Editing    arrow keys, Home, End, Delete; Up and Down for earlier commands\n"
             "           Ctrl-A/E start/end   Ctrl-W/U/K cut word/before/after   Ctrl-Y paste\n"
             "           Ctrl-L clear   Ctrl-C cancel, or stop a program   Ctrl-D end of input\n");
    return 0;
}

static const struct builtin builtins[] = {
    { "cd", run_cd, false },
    { "exit", run_exit, false },
    { "fg", run_fg, false },
    { "help", run_help, true },
    { "history", run_history, true },
    { "jobs", run_jobs, true },
    { "kill", run_kill, false },
    { "set", run_set, true },
    { "unset", run_unset, false },
};

const struct builtin *find_builtin(const char *name)
{
    for (size_t i = 0; i < sizeof(builtins) / sizeof(builtins[0]); i++) {
        if (strcmp(builtins[i].name, name) == 0)
            return &builtins[i];
    }
    return NULL;
}
