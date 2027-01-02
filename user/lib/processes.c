#include <processes.h>

#define MIN_INTERVAL 500 /* milliseconds */

/* --- Looking at them ------------------------------------------------------- */

/* Get all processes. Returns how many, or an error. */
static int read_processes(struct process_row **result)
{
    struct process_row *rows = NULL, row = { 0 };
    int count = 0, room = 0, status;
    while ((status = process_info(row.info.id, &row.info)) == 1) {
        if (count == room) {
            room = room ? 2 * room : 32;
            struct process_row *larger = malloc((size_t)room * sizeof(*rows));
            if (!larger) {
                status = -ENOMEM;
                break;
            }
            if (count > 0)
                memcpy(larger, rows, (size_t)count * sizeof(*rows));
            free(rows);
            rows = larger;
        }
        rows[count++] = row;
    }
    if (status < 0) {
        free(rows);
        return status;
    }
    *result = rows;
    return count;
}

/* The times are in whole milliseconds, so the part can seem to be larger than the whole. */
int share(uint64_t part, uint64_t whole)
{
    return whole == 0 ? 0 : part >= whole ? 1000 : (int)(part * 1000 / whole);
}

int processes_find(const struct process_list *list, int id)
{
    for (int i = 0; i < list->count; i++) {
        if (list->rows[i].info.id == id)
            return i;
    }
    return -1;
}

int processes_refresh(struct process_list *list)
{
    struct system_info system;
    struct process_row *rows = NULL;
    int error = system_info(&system);
    if (error)
        return error;
    uint64_t elapsed = list->rows ? system.uptime - list->system.uptime : 0;
    if (list->rows && elapsed < MIN_INTERVAL)
        return 0;
    int count = read_processes(&rows);
    if (count < 0)
        return count;

    for (int i = 0; i < count; i++) {
        int old = processes_find(list, rows[i].info.id);
        uint64_t before = old >= 0 ? list->rows[old].info.cpu_time : 0;
        rows[i].cpu = share(rows[i].info.cpu_time - before, elapsed * system.processors);
    }
    if (elapsed > 0) {
        list->cpu = 1000 - share(system.idle_time - list->system.idle_time, elapsed);
        for (unsigned i = 0; i < system.processors; i++)
            list->processor_cpu[i] = 1000 - share(system.processor_idle_time[i] -
                                                      list->system.processor_idle_time[i],
                                                  elapsed);
        list->gpu = share(system.gpu_busy_time - list->system.gpu_busy_time, elapsed);
    }
    free(list->rows);
    list->rows = rows;
    list->count = count;
    list->system = system;
    return elapsed > 0;
}

/* --- Order ----------------------------------------------------------------- */

static int compare_numbers(uint64_t a, uint64_t b)
{
    return a < b ? -1 : a > b;
}

/* Returns a negative number if the first one comes before the second one, and otherwise a positive
 * one, as no two processes have the same id. */
static int compare(const struct process_row *a, const struct process_row *b,
                   enum process_column column, bool descending)
{
    int result = 0;
    switch (column) {
    case COLUMN_NAME:   result = strcmp(a->info.name, b->info.name); break;
    case COLUMN_STATE:  result = (int)a->info.state - (int)b->info.state; break;
    case COLUMN_CPU:    result = a->cpu - b->cpu; break;
    case COLUMN_MEMORY: result = compare_numbers(a->info.memory, b->info.memory); break;
    case COLUMN_TIME:   result = compare_numbers(a->info.cpu_time, b->info.cpu_time); break;
    case COLUMN_ID:
    case COLUMN_COUNT:  break;
    }
    if (result == 0) /* so that equal ones do not change places */
        result = a->info.id - b->info.id;
    return descending ? -result : result;
}

void processes_sort(struct process_list *list, enum process_column column, bool descending)
{
    struct process_row *rows = list->rows;
    for (int i = 1; i < list->count; i++) {
        struct process_row row = rows[i];
        int place = i;
        for (; place > 0 && compare(&row, &rows[place - 1], column, descending) < 0; place--)
            rows[place] = rows[place - 1];
        rows[place] = row;
    }
}

/* --- Text ------------------------------------------------------------------ */

void format_cpu_time(char *text, size_t size, uint64_t time)
{
    unsigned tenths = (unsigned)(time / 100);
    snprintf(text, size, "%u:%02u.%u", tenths / 600, tenths / 10 % 60, tenths % 10);
}
