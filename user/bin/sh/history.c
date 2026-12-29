#include "sh.h"

#define HISTORY_SIZE 100

/* A ring: line number n is in slot n % HISTORY_SIZE. */
static char lines[HISTORY_SIZE][LINE_SIZE];
static int line_count; /* including those that have been overwritten */

static bool is_blank(const char *line)
{
    while (*line == ' ' || *line == '\t')
        line++;
    return !*line;
}

void history_add(const char *line)
{
    const char *last = history_get(1);
    if (is_blank(line) || (last && strcmp(last, line) == 0))
        return;
    strcpy(lines[line_count++ % HISTORY_SIZE], line);
}

const char *history_get(int age)
{
    if (age < 1 || age > line_count || age > HISTORY_SIZE)
        return NULL;
    return lines[(line_count - age) % HISTORY_SIZE];
}

void history_print(int fd)
{
    int age = line_count < HISTORY_SIZE ? line_count : HISTORY_SIZE;
    for (; age > 0; age--)
        fdprintf(fd, "%5d  %s\n", line_count - age + 1, history_get(age));
}
