#include <processes.h>

/*
 * top
 *
 * Show the processes and how busy each of them is, once a second, until the user presses "q" or
 * Ctrl-C. Other keys choose what they are sorted by. If this is not on a console with a user, it is
 * just printed once.
 */

#define INTERVAL     1000 /* milliseconds */
#define HEADER_ROWS  4
#define NAME_WIDTH   20
#define TOTAL_WIDTH  65 /* of all columns */
#define CTRL(letter) ((letter) & 0x1F)

/* What is shown is collected here at first, so that it does not flicker. */
static char text[32 * 1024];
static size_t length;
static bool is_live;

static struct process_list list;
static enum process_column sorted_by = COLUMN_CPU;

static const struct {
    char key;
    enum process_column column;
    const char *name;
} orders[] = {
    { 'c', COLUMN_CPU, "CPU" },       { 'm', COLUMN_MEMORY, "memory" },
    { 't', COLUMN_TIME, "CPU time" }, { 'n', COLUMN_NAME, "name" },
    { 'i', COLUMN_ID, "ID" },
};

#define ORDER_COUNT (sizeof(orders) / sizeof(orders[0]))

/* Add a line, of which only so much is shown as fits into one of the screen. */
static void add_line(const char *line, int columns, const char *style)
{
    if (is_live)
        length += (size_t)snprintf(text + length, sizeof(text) - length, "%s%.*s\e[0m\e[K", style,
                                   columns, line);
    else
        length += (size_t)snprintf(text + length, sizeof(text) - length, "%s", line);
}

static void end_line(void)
{
    text[length++] = '\n';
}

static void add_header(int columns)
{
    char line[256], used[24], total[24];
    const struct system_info *system = &list.system;
    unsigned seconds = (unsigned)(system->uptime / 1000);
    format_size(used, sizeof(used), system->total_memory - system->free_memory);
    format_size(total, sizeof(total), system->total_memory);
    snprintf(line, sizeof(line), "%d processes, running for %u:%02u:%02u", list.count,
             seconds / 3600, seconds / 60 % 60, seconds % 60);
    add_line(line, columns, "");
    end_line();
    snprintf(line, sizeof(line), "CPU: %d.%d%%   Memory: %s of %s", list.cpu / 10, list.cpu % 10,
             used, total);
    add_line(line, columns, "");
    end_line();
    if (is_live) {
        size_t end = (size_t)snprintf(line, sizeof(line), "Sort by");
        for (size_t i = 0; i < ORDER_COUNT; i++)
            end += (size_t)snprintf(line + end, sizeof(line) - end, "%s %c: %s%s",
                                    i > 0 ? "," : "", orders[i].key, orders[i].name,
                                    orders[i].column == sorted_by ? "*" : "");
        snprintf(line + end, sizeof(line) - end, ". Quit: q");
        add_line(line, columns, "");
    }
    end_line();
    snprintf(line, sizeof(line), "%6s  %-*s %-8s %6s %10s %9s", "ID", NAME_WIDTH, "NAME", "STATE",
             "CPU", "MEMORY", "TIME");
    if (is_live) { /* the bar goes on to the edge */
        for (int i = TOTAL_WIDTH; i < columns && i + 1 < (int)sizeof(line); i++) {
            line[i] = ' ';
            line[i + 1] = '\0';
        }
    }
    add_line(line, columns, "\e[7m");
}

static void add_process(const struct process_row *row, int columns)
{
    char line[256], cpu[16], memory[24], time[24];
    const struct process_info *info = &row->info;
    snprintf(cpu, sizeof(cpu), "%d.%d%%", row->cpu / 10, row->cpu % 10);
    format_size(memory, sizeof(memory), info->memory);
    format_cpu_time(time, sizeof(time), info->cpu_time);
    snprintf(line, sizeof(line), "%6d  %-*.*s %-8s %6s %10s %9s", info->id, NAME_WIDTH, NAME_WIDTH,
             info->name, info->state == PROCESS_RUNNING ? "running" : "waiting", cpu, memory, time);
    end_line();
    add_line(line, columns, "");
}

/* Show as many processes as fit. Without a console, those are all. */
static void show(void)
{
    struct console_info console = { .columns = 80, .rows = 25 };
    if (is_live)
        console_info(STDOUT, &console);
    int rows = is_live ? console.rows - HEADER_ROWS : list.count;
    processes_sort(&list, sorted_by, sorted_by != COLUMN_NAME && sorted_by != COLUMN_ID);
    length = 0;
    if (is_live)
        length = (size_t)snprintf(text, sizeof(text), "\e[H");
    add_header(console.columns);
    for (int i = 0; i < list.count && i < rows; i++) {
        if (sizeof(text) - length < 512) {
            write_output(text, length);
            length = 0;
        }
        add_process(&list.rows[i], console.columns);
    }
    length += (size_t)snprintf(text + length, sizeof(text) - length, is_live ? "\e[J" : "\n");
    write_output(text, length);
}

/* Handle what has been typed. Returns false to quit. */
static bool handle_keys(void)
{
    char keys[64];
    int64_t count = read(STDIN, keys, sizeof(keys));
    if (count <= 0)
        return false;
    if (keys[0] == '\e')
        return true; /* the arrows and so on do nothing here */
    for (int64_t i = 0; i < count; i++) {
        if (keys[i] == 'q' || keys[i] == CTRL('C'))
            return false;
        for (size_t j = 0; j < ORDER_COUNT; j++) {
            if (keys[i] == orders[j].key)
                sorted_by = orders[j].column;
        }
    }
    return true;
}

static void refresh(void)
{
    int result = processes_refresh(&list);
    if (result >= 0)
        return;
    if (is_live) {
        printf("\n");
        console_mode(STDIN, CONSOLE_LINE_MODE);
    }
    complain("top", "processes", result);
    exit(1);
}

int main(int argc, char **argv)
{
    (void)argv;
    if (argc > 1) {
        fdprintf(STDERR, "usage: top\n");
        return 2;
    }
    refresh();
    struct console_info console;
    if (console_info(STDOUT, &console) != 0 || console_mode(STDIN, CONSOLE_RAW_MODE) != 0) {
        sleep(INTERVAL); /* there has to be something to compare with */
        refresh();
        show();
        return 0;
    }

    is_live = true;
    printf("\e[H\e[J");
    uint64_t next = uptime();
    for (;;) {
        uint64_t now = uptime(), ready;
        if (now >= next) {
            refresh();
            next = now + INTERVAL;
        }
        show();
        int input = STDIN;
        now = uptime();
        if (wait_files(&input, 1, &ready, now < next ? (int64_t)(next - now) : 0) != 0 &&
            !handle_keys())
            break;
    }
    printf("\n");
    console_mode(STDIN, CONSOLE_LINE_MODE);
    return 0;
}
