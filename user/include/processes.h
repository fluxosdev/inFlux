#pragma once

#include <influx.h>

/* A list of all processes that also tells how busy each of them is, for top and the task
 * manager. */

enum process_column {
    COLUMN_NAME,
    COLUMN_ID,
    COLUMN_STATE,
    COLUMN_CPU,
    COLUMN_MEMORY,
    COLUMN_TIME,
    COLUMN_COUNT,
};

struct process_row {
    struct process_info info;
    int cpu; /* what it has used of all processors together lately, in tenths of a percent */
};

/* Starts with zeros. */
struct process_list {
    struct process_row *rows;
    int count;
    struct system_info system;
    int cpu; /* of all processes, as above */
    int processor_cpu[PROCESSORS_MAX]; /* how busy each processor has been, in the same unit */
    int gpu; /* and the graphics card */
};

/* Look at everything. What has been used is that since the last time, so it is 0 at first. If less
 * than half a second has passed since then, nothing happens, as the times are not that precise.
 * Returns 1, 0 if there was nothing to compare with or nothing happened, or an error, and then
 * nothing has changed either. */
int processes_refresh(struct process_list *list);

/* The row of a process, or -1. */
int processes_find(const struct process_list *list, int id);

/* Those that are equal are sorted by their id. */
void processes_sort(struct process_list *list, enum process_column column, bool descending);

/* A part of something in tenths of a percent. */
int share(uint64_t part, uint64_t whole);

/* Write a time in milliseconds as minutes and seconds, such as 1:23.4. */
void format_cpu_time(char *text, size_t size, uint64_t time);
