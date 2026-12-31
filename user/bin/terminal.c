#include <gui.h>

#include "drivers/font.h"

/*
 * A terminal in a window: terminal [-d DIRECTORY] [PROGRAM]
 *
 * It starts in a directory with a shell, or with another program, and then the window stays there
 * until the user has seen what that has printed. The kernel does the work of a terminal, see
 * abi/terminal.h, so all there is to do here is to show its screen and to pass on the keys.
 */

#define COLUMNS 80
#define ROWS    25

#define EDGE   4 /* around the text */
#define EXTRA_WIDTH  (2 * EDGE + SCROLLBAR_WIDTH)
#define EXTRA_HEIGHT (2 * EDGE)

#define REFRESH_INTERVAL 16 /* milliseconds */

struct terminal {
    struct window window;
    int fd;
    int columns, rows;
    struct terminal_cell *cells; /* what is shown */
    struct terminal_state state;
    struct scrollbar bar; /* the first line of the history has position 0 */
    bool is_program;      /* the window stays there when the program has ended */
};

static const uint32_t palette[TERMINAL_COLOURS] = TERMINAL_PALETTE;

static struct terminal *terminal_window; /* the only one, or NULL when it has been closed */

/* --- Drawing --------------------------------------------------------------- */

/* The area of some cells of a row. */
static struct area cells_area(int row, int column, int count)
{
    return (struct area){ EDGE + column * FONT_WIDTH, EDGE + row * FONT_HEIGHT,
                          count * FONT_WIDTH, FONT_HEIGHT };
}

static struct area bar_area(int width, int height)
{
    return (struct area){ width - SCROLLBAR_WIDTH, 0, SCROLLBAR_WIDTH, height };
}

/* The row of the window where the cursor is; this can be below the last one. */
static int cursor_row(const struct terminal *terminal)
{
    return terminal->state.cursor_row + terminal->state.history - terminal->bar.position;
}

static void draw(struct window *window, int width, int height)
{
    const struct terminal *terminal = (const struct terminal *)window;
    int text_width = width - SCROLLBAR_WIDTH;
    uint32_t background = palette[0];
    fill(0, 0, text_width, EDGE, background);
    fill(0, height - EDGE, text_width, EDGE, background);
    fill(0, 0, EDGE, height, background);
    fill(text_width - EDGE, 0, EDGE, height, background);
    draw_sunken(0, 0, text_width, height);
    scrollbar_draw(&terminal->bar, bar_area(width, height));

    for (int row = 0; row < terminal->rows; row++) {
        struct area line = area_intersect(drawn_area(), cells_area(row, 0, terminal->columns));
        if (line.width == 0)
            continue;
        int first = (line.x - EDGE) / FONT_WIDTH;
        int end = (line.x + line.width - EDGE + FONT_WIDTH - 1) / FONT_WIDTH;
        const struct terminal_cell *cells = terminal->cells + row * terminal->columns;
        for (int column = first; column < end; column++) {
            struct terminal_cell cell = cells[column];
            bool cursor = row == cursor_row(terminal) && terminal->state.in_use &&
                          column == terminal->state.cursor_column;
            uint32_t text = palette[cell.foreground % TERMINAL_COLOURS];
            uint32_t empty = palette[cell.background % TERMINAL_COLOURS];
            struct area area = cells_area(row, column, 1);
            if (cursor && window_is_active(window))
                draw_character(area.x, area.y, cell.character, empty, text);
            else
                draw_character(area.x, area.y, cell.character, text, empty);
            if (cursor && !window_is_active(window))
                draw_outline(area.x, area.y, area.width, area.height, text);
        }
    }
}

/* --- Contents -------------------------------------------------------------- */

static bool same_cell(struct terminal_cell a, struct terminal_cell b)
{
    return a.character == b.character && a.foreground == b.foreground &&
           a.background == b.background;
}

/* Exchange the cells for new ones, and draw what is different. */
static void show_cells(struct terminal *terminal, const struct terminal_cell *cells)
{
    for (int row = 0; row < terminal->rows; row++) {
        struct terminal_cell *old = terminal->cells + row * terminal->columns;
        const struct terminal_cell *new = cells + row * terminal->columns;
        int first = 0, end = terminal->columns;
        while (first < end && same_cell(old[first], new[first]))
            first++;
        while (end > first && same_cell(old[end - 1], new[end - 1]))
            end--;
        if (first == end)
            continue;
        memcpy(old + first, new + first, (size_t)(end - first) * sizeof(*old));
        window_area_changed(&terminal->window, cells_area(row, first, end - first));
    }
}

static void draw_cursor_later(struct terminal *terminal)
{
    window_area_changed(&terminal->window,
                        cells_area(cursor_row(terminal), terminal->state.cursor_column, 1));
}

static int read_screen(struct terminal *terminal, struct terminal_cell *cells,
                       struct terminal_state *state)
{
    return terminal_read(terminal->fd, terminal->bar.position - terminal->state.history,
                         terminal->rows, cells, state);
}

/* Show what the terminal looks like now. */
static void update(struct terminal *terminal)
{
    static struct terminal_cell cells[TERMINAL_MAX_COLUMNS * TERMINAL_MAX_ROWS];
    struct terminal_state state;
    draw_cursor_later(terminal);
    if (read_screen(terminal, cells, &state) != 0)
        return;

    /* While the user looks at old lines they stay where they are, as long as they exist. */
    struct scrollbar bar = terminal->bar;
    bool at_end = bar.position == terminal->state.history;
    int lost = (int)(state.scrolled - terminal->state.scrolled) -
               (state.history - terminal->state.history);
    bar.total = state.history + state.rows;
    bar.visible = state.rows;
    scrollbar_move(&bar, at_end ? state.history : bar.position - lost);

    if (bar.total != terminal->bar.total || bar.visible != terminal->bar.visible ||
        bar.position != terminal->bar.position) {
        struct area frame = { 0, 0, terminal->columns * FONT_WIDTH + EXTRA_WIDTH,
                              terminal->rows * FONT_HEIGHT + EXTRA_HEIGHT };
        window_area_changed(&terminal->window, bar_area(frame.width, frame.height));
    }
    bool again = bar.position - state.history != terminal->bar.position - terminal->state.history;
    terminal->bar = bar;
    terminal->state = state;
    if (again)
        read_screen(terminal, cells, &state);
    show_cells(terminal, cells);
    draw_cursor_later(terminal);
}

/* See whether all programs in the terminal have ended. */
static void look_at_end(void)
{
    struct terminal *terminal = terminal_window;
    if (!terminal || terminal->state.in_use)
        return;
    if (!terminal->is_program) {
        window_close(&terminal->window);
    } else if (strncmp(terminal->window.title, "Finished: ", 10) != 0) {
        char title[sizeof(terminal->window.title)];
        snprintf(title, sizeof(title), "Finished: %s", terminal->window.title);
        window_set_title(&terminal->window, title);
    }
}

/* The terminal has something new. This does not happen too often, so that a program that prints a
 * lot does not have to wait. */
static void show_news(void)
{
    static uint64_t last_update;
    uint64_t passed = uptime() - last_update;
    if (passed < REFRESH_INTERVAL)
        sleep(REFRESH_INTERVAL - passed);
    last_update = uptime();
    if (terminal_window)
        update(terminal_window);
    look_at_end();
}

/* --- Input ----------------------------------------------------------------- */

static void scroll_to(struct terminal *terminal, int position)
{
    int before = terminal->bar.position;
    scrollbar_move(&terminal->bar, position);
    if (terminal->bar.position == before)
        return;
    window_changed(&terminal->window);
    update(terminal);
}

static void handle_key(struct window *window, const struct key *key)
{
    struct terminal *terminal = (struct terminal *)window;
    if (!terminal->state.in_use) {
        window_close(window); /* the program has ended, and the user has seen that */
    } else if (key->code == KEY_PAGE_UP || key->code == KEY_PAGE_DOWN) {
        int step = key->code == KEY_PAGE_UP ? 1 - terminal->rows : terminal->rows - 1;
        scroll_to(terminal, terminal->bar.position + step);
    } else {
        scroll_to(terminal, terminal->state.history);
        write(terminal->fd, key->text, key->length);
    }
}

static void handle_pointer(struct window *window, const struct pointer *pointer)
{
    struct terminal *terminal = (struct terminal *)window;
    struct scrollbar bar = terminal->bar;
    struct area area = bar_area(terminal->columns * FONT_WIDTH + EXTRA_WIDTH,
                                terminal->rows * FONT_HEIGHT + EXTRA_HEIGHT);
    scrollbar_pointer(&bar, area, pointer);
    int position = bar.position;
    bar.position = terminal->bar.position;
    terminal->bar = bar;
    scroll_to(terminal, position);
}

/* --- Opening, resizing and closing ----------------------------------------- */

static struct terminal_cell *allocate_cells(int columns, int rows)
{
    size_t size = (size_t)columns * (size_t)rows * sizeof(struct terminal_cell);
    struct terminal_cell *cells = malloc(size);
    if (cells)
        memset(cells, 0, size);
    return cells;
}

static void resized(struct window *window, int width, int height)
{
    struct terminal *terminal = (struct terminal *)window;
    int columns = (width - EXTRA_WIDTH) / FONT_WIDTH, rows = (height - EXTRA_HEIGHT) / FONT_HEIGHT;
    struct terminal_cell *cells = allocate_cells(columns, rows);
    if (!cells || terminal_resize(terminal->fd, columns, rows) != 0) {
        free(cells);
        return;
    }
    free(terminal->cells);
    terminal->cells = cells;
    terminal->columns = columns;
    terminal->rows = rows;
    update(terminal);
    scroll_to(terminal, terminal->state.history);
    window_changed(window);
}

static void activated(struct window *window, bool active)
{
    (void)active;
    draw_cursor_later((struct terminal *)window);
}

static void closed(struct window *window)
{
    struct terminal *terminal = (struct terminal *)window;
    terminal_window = NULL;
    close(terminal->fd); /* this also ends all programs in there */
    free(terminal->cells);
    free(terminal);
}

static const struct window_type type = {
    .draw = draw,
    .key = handle_key,
    .pointer = handle_pointer,
    .resized = resized,
    .activated = activated,
    .closed = closed,
    .min_width = 20 * FONT_WIDTH + EXTRA_WIDTH,
    .min_height = 5 * FONT_HEIGHT + EXTRA_HEIGHT,
    .max_width = TERMINAL_MAX_COLUMNS * FONT_WIDTH + EXTRA_WIDTH,
    .max_height = TERMINAL_MAX_ROWS * FONT_HEIGHT + EXTRA_HEIGHT,
    .step_x = FONT_WIDTH,
    .step_y = FONT_HEIGHT,
};

/* Start a program in a new terminal. Returns the file for the window, or an error. */
static int start(const char *directory, const char *path)
{
    int fds[2];
    int error = terminal_open(COLUMNS, ROWS, fds);
    if (error)
        return error;
    /* The program inherits the directory. We do not stay there, so that it can be unmounted. */
    error = chdir(directory);
    if (!error) {
        char *const arguments[] = { (char *)path, NULL };
        int pid = spawn_in_group(path, arguments, (const int[]){ fds[1], fds[1], fds[1] },
                                 GROUP_FOREGROUND);
        chdir("/");
        error = pid < 0 ? pid : 0;
    }
    close(fds[1]);
    if (!error)
        return fds[0];
    close(fds[0]);
    return error;
}

static void open_window(const char *directory, const char *path, bool is_program)
{
    struct terminal *terminal = malloc(sizeof(*terminal));
    struct terminal_cell *cells = allocate_cells(COLUMNS, ROWS);
    int fd = terminal && cells ? start(directory, path) : -ENOMEM;
    if (fd < 0) {
        char message[PATH_MAX + 64];
        snprintf(message, sizeof(message), "%s cannot be started: %s.", path, error_text(fd));
        dialog_error(NULL, message);
        free(terminal);
        free(cells);
        return;
    }
    *terminal = (struct terminal){
        .fd = fd,
        .columns = COLUMNS,
        .rows = ROWS,
        .cells = cells,
        .state = { .in_use = true },
        .bar = { .total = ROWS, .visible = ROWS },
        .is_program = is_program,
    };
    terminal_window = terminal;
    window_open(&terminal->window, &type, COLUMNS * FONT_WIDTH + EXTRA_WIDTH,
                ROWS * FONT_HEIGHT + EXTRA_HEIGHT, is_program ? base_name(path) : "Terminal", NULL);
}

int main(int argc, char **argv)
{
    char directory[PATH_MAX];
    int next = argc > 1 && strcmp(argv[1], "-d") == 0 ? 3 : 1;
    if (argc < next || argc > next + 1) {
        fdprintf(STDERR, "usage: terminal [-d DIRECTORY] [PROGRAM]\n");
        return 2;
    }
    int error = next == 3 ? chdir(argv[2]) : 0;
    if (!error)
        error = getcwd(directory, sizeof(directory));
    if (error < 0) {
        complain("terminal", next == 3 ? argv[2] : "the directory", error);
        return 1;
    }
    chdir("/"); /* only what runs in the terminal keeps the disk from being unmounted */

    gui_start("terminal");
    open_window(directory, argc > next ? argv[next] : "/bin/sh", argc > next);
    gui_run(&(struct application){
        .update = look_at_end,
        .ready = show_news,
        .files = { terminal_window ? terminal_window->fd : -1 },
        .file_count = terminal_window ? 1 : 0,
    });
    return 0;
}
