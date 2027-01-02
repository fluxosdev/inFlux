#include <gui.h>
#include <processes.h>

/*
 * The task manager: taskmanager
 *
 * It lists all processes, with how much time of the processor and how much memory
 * they use, and can end them. Below that are graphs for the whole computer: the processor, the memory,
 * and the graphics card, if there is one that draws. A right click on the one for the processor shows
 * each processor by itself instead. There is only one such window.
 */

#define HEADER_HEIGHT 22
#define ROW_HEIGHT    18
#define ROWS          12
#define MARGIN        10
#define GRAPH_HEIGHT  56
#define GRAPH_STEP    4 /* pixels per measurement */
#define GRID_SIZE     14
#define LABEL_HEIGHT  20
#define BUTTON_WIDTH  84
#define BUTTON_HEIGHT 26
/* Below the list. */
#define PANEL_HEIGHT (6 + LABEL_HEIGHT + GRAPH_HEIGHT + 10 + BUTTON_HEIGHT + 10)

/* So that the labels of the graphs fit. */
#define MIN_WIDTH          480
#define MIN_WIDTH_WITH_GPU 620

#define COLOUR_GRAPH 0x000000
#define COLOUR_GRID  0x004400
#define COLOUR_CURVE 0x33CC33

enum graph { GRAPH_CPU, GRAPH_MEMORY, GRAPH_GPU };

#define HISTORY 256 /* measurements, for a very wide window */

static const struct {
    const char *title;
    int width; /* the first one gets what remains */
    bool is_number;
} columns[COLUMN_COUNT] = {
    [COLUMN_NAME] = { "Name", 0, false },
    [COLUMN_ID] = { "ID", 54, true },
    [COLUMN_STATE] = { "State", 74, false },
    [COLUMN_CPU] = { "CPU", 64, true },
    [COLUMN_MEMORY] = { "Memory", 84, true },
    [COLUMN_TIME] = { "CPU Time", 84, true },
};

struct manager {
    struct window window;
    int width, height; /* of the content */

    struct process_list list;
    int selected;         /* the id of a process, or 0 */
    struct scrollbar bar; /* in rows */
    enum process_column sorted_by;
    bool descending;

    /* In percent, the latest one first. */
    uint8_t cpu_history[HISTORY], memory_history[HISTORY], gpu_history[HISTORY];
    uint8_t processor_history[PROCESSORS_MAX][HISTORY]; /* the same for each one */
    int history_length;
    bool per_processor; /* their graphs are shown instead of the one for all of them */

    bool used, pressed; /* the button: whether the mouse button went down there, and still is */

    int target; /* the process that the user is being asked about */
    char target_name[PROCESS_NAME_SIZE];
};

static struct manager *manager; /* NULL when the window has been closed */

/* --- Places ---------------------------------------------------------------- */

static struct area list_area(void)
{
    return (struct area){ 0, HEADER_HEIGHT, manager->width - SCROLLBAR_WIDTH,
                          manager->height - HEADER_HEIGHT - PANEL_HEIGHT };
}

static struct area bar_area(void)
{
    struct area list = list_area();
    return (struct area){ list.width, 0, SCROLLBAR_WIDTH, HEADER_HEIGHT + list.height };
}

static struct area column_area(enum process_column column)
{
    int fixed = 0, x = 0;
    for (enum process_column i = COLUMN_NAME; i < COLUMN_COUNT; i++)
        fixed += columns[i].width;
    int first = list_area().width - fixed;
    for (enum process_column i = COLUMN_NAME; i < column; i++)
        x += i == COLUMN_NAME ? first : columns[i].width;
    return (struct area){ x, 0, column == COLUMN_NAME ? first : columns[column].width,
                          HEADER_HEIGHT };
}

static struct area graph_area(enum graph graph)
{
    int count = manager->list.system.has_gpu ? 3 : 2;
    int width = (manager->width - (count + 1) * MARGIN) / count;
    return (struct area){ MARGIN + (int)graph * (width + MARGIN),
                          manager->height - PANEL_HEIGHT + 6 + LABEL_HEIGHT, width, GRAPH_HEIGHT };
}

static struct area button_area(void)
{
    return (struct area){ manager->width - MARGIN - BUTTON_WIDTH,
                          manager->height - MARGIN - BUTTON_HEIGHT, BUTTON_WIDTH, BUTTON_HEIGHT };
}

/* --- The list -------------------------------------------------------------- */

static void remember(uint8_t history[HISTORY], int tenths)
{
    memmove(history + 1, history, HISTORY - 1);
    history[0] = (uint8_t)((tenths + 5) / 10);
}

static void update_bar(void)
{
    manager->bar.total = manager->list.count;
    manager->bar.visible = (list_area().height - 2) / ROW_HEIGHT;
    scrollbar_move(&manager->bar, manager->bar.position);
}

static void sort(void)
{
    processes_sort(&manager->list, manager->sorted_by, manager->descending);
}

/* Look at everything again. If that is not possible, what was known before stays. */
static void refresh(void)
{
    if (!manager)
        return;
    const struct system_info *system = &manager->list.system;
    int result = processes_refresh(&manager->list);
    if (result < 0)
        return;
    if (result == 1) {
        remember(manager->cpu_history, manager->list.cpu);
        for (unsigned i = 0; i < system->processors; i++)
            remember(manager->processor_history[i], manager->list.processor_cpu[i]);
        remember(manager->memory_history,
                 share(system->total_memory - system->free_memory, system->total_memory));
        remember(manager->gpu_history, manager->list.gpu);
        if (manager->history_length < HISTORY)
            manager->history_length++;
    }
    if (processes_find(&manager->list, manager->selected) < 0)
        manager->selected = 0; /* and no other one, which the user could end by mistake */
    sort();
    update_bar();
    window_changed(&manager->window);
}

static void select_row(int index)
{
    if (index >= manager->list.count)
        index = manager->list.count - 1;
    if (index < 0)
        index = 0;
    if (manager->list.count == 0)
        return;
    manager->selected = manager->list.rows[index].info.id;
    if (index < manager->bar.position)
        scrollbar_move(&manager->bar, index);
    else if (index >= manager->bar.position + manager->bar.visible)
        scrollbar_move(&manager->bar, index - manager->bar.visible + 1);
    window_changed(&manager->window);
}

/* --- Ending a process ------------------------------------------------------ */

static const struct process_info *selected_process(void)
{
    int row = processes_find(&manager->list, manager->selected);
    return row >= 0 ? &manager->list.rows[row].info : NULL;
}

/* Whether there would be no desktop without this one. */
static bool is_needed(const struct process_info *process)
{
    return process->is_essential || process->id == desktop_process();
}

static bool can_end(void)
{
    const struct process_info *process = selected_process();
    return process && !is_needed(process);
}

static void end_target(struct window *window, const char *input)
{
    (void)input;
    int error = kill_process(manager->target); /* no other process ever gets this id */
    if (error && error != -ESRCH) { /* or it has ended by itself, which is just as good */
        char message[128];
        snprintf(message, sizeof(message), "%s cannot be ended: %s.", manager->target_name,
                 error_text(error));
        dialog_error(window, message);
    }
}

static void ask_to_end(struct window *window)
{
    if (!can_end())
        return;
    const struct process_info *process = selected_process();
    char message[200];
    manager->target = process->id;
    strcpy(manager->target_name, process->name);
    snprintf(message, sizeof(message), "End \"%s\" (%d)? What it has not saved will be lost.",
             process->name, process->id);
    dialog_ask(window, "End Task", message, NULL, "End Task", end_target);
}

/* --- Drawing --------------------------------------------------------------- */

static void draw_cell(enum process_column column, int y, const char *text, uint32_t colour)
{
    struct area area = column_area(column);
    char shown[PROCESS_NAME_SIZE + 8];
    shorten_text(&font_regular, text, area.width - 14, shown, sizeof(shown));
    size_t length = strlen(shown);
    int x = area.x + 8;
    if (columns[column].is_number)
        x = area.x + area.width - 8 - text_width(&font_regular, shown, length);
    draw_text(&font_regular, x, y, shown, length, colour);
}

static void draw_header(void)
{
    static const char *const up[] = { "   #   ", "  ###  ", " ##### ", "#######" };
    static const char *const down[] = { "#######", " ##### ", "  ###  ", "   #   " };
    for (enum process_column i = COLUMN_NAME; i < COLUMN_COUNT; i++) {
        struct area area = column_area(i);
        draw_raised(area.x, area.y, area.width, area.height);
        draw_cell(i, area.y + 4, columns[i].title, COLOUR_TEXT);
        if (i != manager->sorted_by)
            continue;
        /* On the side where the title is not. */
        int x = columns[i].is_number ? area.x + 6 : area.x + area.width - 14;
        draw_pattern(x, area.y + 9, manager->descending ? down : up, 4, COLOUR_SHADE);
    }
}

static void draw_row(const struct process_row *row, int y)
{
    const struct process_info *info = &row->info;
    bool selected = info->id == manager->selected;
    uint32_t colour = selected ? COLOUR_SELECTED : COLOUR_TEXT;
    char text[32];
    if (selected)
        fill(1, y, list_area().width - 2, ROW_HEIGHT, COLOUR_SELECTION);
    y += 2;
    draw_cell(COLUMN_NAME, y, info->name, colour);
    snprintf(text, sizeof(text), "%d", info->id);
    draw_cell(COLUMN_ID, y, text, colour);
    draw_cell(COLUMN_STATE, y, info->state == PROCESS_RUNNING ? "Running" : "Waiting", colour);
    snprintf(text, sizeof(text), "%d.%d%%", row->cpu / 10, row->cpu % 10);
    draw_cell(COLUMN_CPU, y, text, colour);
    format_size(text, sizeof(text), info->memory);
    draw_cell(COLUMN_MEMORY, y, text, colour);
    format_cpu_time(text, sizeof(text), info->cpu_time);
    draw_cell(COLUMN_TIME, y, text, colour);
}

/* The latest measurement is on the right, and the others move to the left. */
static void draw_plot(struct area area, const uint8_t history[HISTORY])
{
    struct area before = drawn_area();
    fill(area.x, area.y, area.width, area.height, COLOUR_GRAPH);
    draw_sunken(area.x, area.y, area.width, area.height);
    draw_only((struct area){ area.x + 1, area.y + 1, area.width - 2, area.height - 2 });
    int right = area.x + area.width - 1, bottom = area.y + area.height - 2;
    for (int x = right - GRID_SIZE; x > area.x; x -= GRID_SIZE)
        fill(x, area.y, 1, area.height, COLOUR_GRID);
    for (int y = bottom - GRID_SIZE; y > area.y; y -= GRID_SIZE)
        fill(area.x, y, area.width, 1, COLOUR_GRID);

    int last = 0;
    for (int i = 0; i < manager->history_length; i++) {
        int x = right - (i + 1) * GRAPH_STEP;
        int y = bottom - history[i] * (area.height - 4) / 100;
        if (i > 0) /* connect it with the one on its right */
            fill(x + GRAPH_STEP, y < last ? y : last, 1, (y < last ? last - y : y - last) + 1,
                 COLOUR_CURVE);
        fill(x, y, GRAPH_STEP, 1, COLOUR_CURVE);
        last = y;
    }
    set_drawn_area(before);
}

/* One graph for each processor, in the place of a single one. They are arranged so that they are
 * about twice as wide as high, as far as that is possible. */
static void draw_processors(struct area area)
{
    int count = (int)manager->list.system.processors, across = 1, best = 0;
    for (int i = 1; i <= count; i++) {
        int width = area.width / i / 2, height = area.height / ((count + i - 1) / i);
        int size = width < height ? width : height;
        if (size > best) {
            best = size;
            across = i;
        }
    }
    int down = (count + across - 1) / across;
    for (int i = 0; i < count; i++) {
        int column = i % across, row = i / across;
        /* With a gap of one pixel between them. */
        int left = area.x + column * (area.width + 1) / across;
        int right = area.x + (column + 1) * (area.width + 1) / across - 1;
        int top = area.y + row * (area.height + 1) / down;
        int bottom = area.y + (row + 1) * (area.height + 1) / down - 1;
        draw_plot((struct area){ left, top, right - left, bottom - top },
                  manager->processor_history[i]);
    }
}

static void draw_label(enum graph graph, const char *label)
{
    struct area area = graph_area(graph);
    char shown[128];
    shorten_text(&font_regular, label, area.width, shown, sizeof(shown));
    draw_text(&font_regular, area.x, area.y - LABEL_HEIGHT + 3, shown, strlen(shown), COLOUR_TEXT);
}

static void draw_panel(void)
{
    char text[128], used[24], total[24];
    const struct system_info *system = &manager->list.system;
    snprintf(text, sizeof(text), "CPU: %d%%", (manager->list.cpu + 5) / 10);
    draw_label(GRAPH_CPU, text);
    if (manager->per_processor)
        draw_processors(graph_area(GRAPH_CPU));
    else
        draw_plot(graph_area(GRAPH_CPU), manager->cpu_history);
    format_size(used, sizeof(used), system->total_memory - system->free_memory);
    format_size(total, sizeof(total), system->total_memory);
    snprintf(text, sizeof(text), "Memory: %s of %s", used, total);
    draw_label(GRAPH_MEMORY, text);
    draw_plot(graph_area(GRAPH_MEMORY), manager->memory_history);
    if (system->has_gpu) {
        snprintf(text, sizeof(text), "GPU: %d%%", (manager->list.gpu + 5) / 10);
        draw_label(GRAPH_GPU, text);
        draw_plot(graph_area(GRAPH_GPU), manager->gpu_history);
    }

    struct area button = button_area();
    button_draw(button, "End Task", false, manager->pressed && can_end(), can_end());
    const struct process_info *process = selected_process();
    unsigned minutes = (unsigned)(system->uptime / 60000);
    if (process && is_needed(process))
        snprintf(text, sizeof(text), "\"%s\" cannot be ended, as the desktop needs it.",
                 process->name);
    else
        snprintf(text, sizeof(text), "%d process%s, running for %u:%02u hours", manager->list.count,
                 manager->list.count == 1 ? "" : "es", minutes / 60, minutes % 60);
    char shown[sizeof(text) + 4];
    shorten_text(&font_regular, text, button.x - 2 * MARGIN, shown, sizeof(shown));
    draw_text(&font_regular, MARGIN, button.y + 6, shown, strlen(shown), COLOUR_TEXT);
}

static void draw(struct window *window, int width, int height)
{
    (void)window;
    fill(0, 0, width, height, COLOUR_FACE);
    draw_header();
    draw_panel();
    scrollbar_draw(&manager->bar, bar_area());

    struct area list = list_area();
    fill(list.x, list.y, list.width, list.height, COLOUR_PAPER);
    draw_sunken(list.x, list.y, list.width, list.height);
    draw_only((struct area){ list.x + 1, list.y + 1, list.width - 2, list.height - 2 });
    for (int i = manager->bar.position; i < manager->list.count; i++) {
        int y = list.y + 1 + (i - manager->bar.position) * ROW_HEIGHT;
        if (y >= list.y + list.height)
            break;
        draw_row(&manager->list.rows[i], y);
    }
}

/* --- Input ----------------------------------------------------------------- */

static void handle_key(struct window *window, const struct key *key)
{
    int row = processes_find(&manager->list, manager->selected), page = manager->bar.visible;
    switch (key->code) {
    case KEY_DELETE:    ask_to_end(window); break;
    case KEY_UP:        select_row(row - 1); break;
    case KEY_DOWN:      select_row(row + 1); break;
    case KEY_PAGE_UP:   select_row(row - page); break;
    case KEY_PAGE_DOWN: select_row(row + page); break;
    case KEY_HOME:      select_row(0); break;
    case KEY_END:       select_row(manager->list.count - 1); break;
    }
}

/* Sort by another column, or the other way round. The largest numbers are the interesting ones. */
static void use_header(int x)
{
    for (enum process_column i = COLUMN_NAME; i < COLUMN_COUNT; i++) {
        if (!area_contains(column_area(i), x, 0))
            continue;
        manager->descending = i == manager->sorted_by
                                  ? !manager->descending
                                  : columns[i].is_number && i != COLUMN_ID;
        manager->sorted_by = i;
    }
    sort();
    window_changed(&manager->window);
}

/* Let the button react to the pointer. Returns whether it is about it. */
static bool use_button(const struct pointer *pointer)
{
    bool inside = pointer->action != POINTER_LEFT &&
                  area_contains(button_area(), pointer->x, pointer->y);
    bool is_left = pointer->button == BUTTON_LEFT, was_used = manager->used;
    if (pointer->action == POINTER_PRESSED && is_left)
        manager->used = was_used = inside;
    bool pressed = pointer->held & BUTTON_LEFT && inside && manager->used;
    if (pressed != manager->pressed)
        window_area_changed(&manager->window, button_area());
    manager->pressed = pressed;
    if (pointer->action == POINTER_RELEASED && is_left) {
        manager->used = false;
        if (was_used && inside)
            ask_to_end(&manager->window);
    }
    return inside || was_used;
}

static void switch_processors(struct window *window)
{
    manager->per_processor = !manager->per_processor;
    window_changed(window);
}

/* A right click on the graph of the processor, or on the line above it, offers the other view. */
static void offer_view(struct window *window, const struct pointer *pointer)
{
    struct area graph = graph_area(GRAPH_CPU);
    graph.y -= LABEL_HEIGHT;
    graph.height += LABEL_HEIGHT;
    if (!area_contains(graph, pointer->x, pointer->y))
        return;
    const struct menu_item items[] = {
        { manager->per_processor ? "Show All CPUs Together" : "Show Each CPU", ICON_COUNT,
          switch_processors, manager->list.system.processors < 2, false },
    };
    window_menu(window, pointer->x, pointer->y, items, 1);
}

static void handle_pointer(struct window *window, const struct pointer *pointer)
{
    int before = manager->bar.position;
    if (!manager->bar.dragging && use_button(pointer))
        return;
    if (pointer->action == POINTER_LEFT)
        return;
    if (scrollbar_pointer(&manager->bar, bar_area(), pointer)) {
        if (manager->bar.position != before)
            window_changed(window);
        return;
    }
    if (pointer->action != POINTER_PRESSED)
        return;
    if (pointer->button == BUTTON_RIGHT)
        offer_view(window, pointer);
    struct area list = list_area();
    if (pointer->y < list.y && pointer->button == BUTTON_LEFT) {
        use_header(pointer->x);
    } else if (area_contains(list, pointer->x, pointer->y)) {
        int row = manager->bar.position + (pointer->y - list.y - 1) / ROW_HEIGHT;
        if (row >= manager->list.count) {
            manager->selected = 0;
            window_changed(window);
            return;
        }
        select_row(row);
        if (pointer->button == BUTTON_RIGHT) {
            const struct menu_item items[] = {
                { "End Task", ICON_COUNT, ask_to_end, !can_end(), false },
            };
            window_menu(window, pointer->x, pointer->y, items, 1);
        }
    }
}

/* --- The window ------------------------------------------------------------ */

static void resized(struct window *window, int width, int height)
{
    (void)window;
    manager->width = width;
    manager->height = height;
    update_bar();
}

static void closed(struct window *window)
{
    (void)window;
    free(manager->list.rows);
    free(manager);
    manager = NULL;
}

static struct window_type type = {
    .draw = draw,
    .key = handle_key,
    .pointer = handle_pointer,
    .resized = resized,
    .closed = closed,
    .min_width = MIN_WIDTH,
    .min_height = HEADER_HEIGHT + 4 * ROW_HEIGHT + 2 + PANEL_HEIGHT,
};

static void open_window(void)
{
    manager = malloc(sizeof(*manager));
    if (!manager) {
        dialog_error(NULL, "There is not enough memory for the window.");
        return;
    }
    memset(manager, 0, sizeof(*manager));
    struct system_info system;
    bool has_gpu = system_info(&system) == 0 && system.has_gpu;
    type.min_width = has_gpu ? MIN_WIDTH_WITH_GPU : MIN_WIDTH;
    manager->width = has_gpu ? 660 : 540;
    manager->height = HEADER_HEIGHT + ROWS * ROW_HEIGHT + 2 + PANEL_HEIGHT;
    window_open(&manager->window, &type, manager->width, manager->height, "Task Manager", NULL);
    window_set_identity(&manager->window, "taskmanager");
    refresh();
}

int main(int argc, char **argv)
{
    (void)argv;
    if (argc > 1) {
        fdprintf(STDERR, "usage: taskmanager\n");
        return 2;
    }
    gui_start("taskmanager");
    if (show_window("taskmanager"))
        return 0;
    open_window();
    gui_run(&(struct application){ .update = refresh });
    return 0;
}
