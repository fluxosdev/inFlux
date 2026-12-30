#include "sh.h"

/* All variables, each as "name=value" with a terminator, one after another in the order in which
 * they were set. */
static char variables[16 * 1024];
static size_t used;

size_t name_length(const char *text)
{
    size_t length = 0;
    for (;; length++) {
        char c = text[length];
        bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
        if (!letter && (length == 0 || c < '0' || c > '9'))
            return length;
    }
}

/* Returns NULL if it is not set. */
static char *find_variable(const char *name, size_t length)
{
    for (char *variable = variables; variable < variables + used;
         variable += strlen(variable) + 1) {
        if (strncmp(variable, name, length) == 0 && variable[length] == '=')
            return variable;
    }
    return NULL;
}

static void remove_variable(char *variable)
{
    char *next = variable + strlen(variable) + 1;
    memmove(variable, next, (size_t)(variables + used - next));
    used -= (size_t)(next - variable);
}

const char *get_variable(const char *name, size_t length)
{
    const char *variable = find_variable(name, length);
    return variable ? variable + length + 1 : "";
}

bool set_variable(const char *assignment)
{
    size_t length = name_length(assignment), size = strlen(assignment) + 1;
    char *old = find_variable(assignment, length);
    if (size > sizeof(variables) - used + (old ? strlen(old) + 1 : 0)) {
        fdprintf(STDERR, "sh: no room for more variables\n");
        return false;
    }
    if (old)
        remove_variable(old);
    memcpy(variables + used, assignment, size);
    used += size;
    return true;
}

/* --- Builtins -------------------------------------------------------------- */

int run_set(int argc, char *const argv[], const int files[3])
{
    (void)argv;
    if (argc > 1) {
        fdprintf(files[STDERR], "usage: set\nThis lists the variables. name=value sets one.\n");
        return 2;
    }
    for (const char *variable = variables; variable < variables + used;
         variable += strlen(variable) + 1)
        fdprintf(files[STDOUT], "%s\n", variable);
    return 0;
}

int run_unset(int argc, char *const argv[], const int files[3])
{
    if (argc < 2) {
        fdprintf(files[STDERR], "usage: unset name...\n");
        return 2;
    }
    int code = 0;
    for (int i = 1; i < argc; i++) {
        size_t length = name_length(argv[i]);
        if (length == 0 || argv[i][length]) {
            fdprintf(files[STDERR], "unset: %s: not the name of a variable\n", argv[i]);
            code = 1;
            continue;
        }
        char *variable = find_variable(argv[i], length);
        if (variable)
            remove_variable(variable);
    }
    return code;
}
