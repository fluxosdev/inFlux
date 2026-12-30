#include "desktop.h"

#include "drivers/font.h"

/* A window that shows a text file. Lines that are too long continue on the next one. */

#define EDGE         4
#define EXTRA_WIDTH  (2 * EDGE + SCROLLBAR_WIDTH)
#define EXTRA_HEIGHT (2 * EDGE)
#define TAB_WIDTH    8
#define MAX_SIZE     (4 * 1024 * 1024)

struct viewer {
    struct window window;
    char *text;
    size_t length;
    size_t *lines; /* where each one starts */
    int columns;
    struct scrollbar bar;
};

/* Go through a line. Calls `draw` for every character, unless it is NULL, and returns where the
 * next line starts. */
static size_t read_line(const struct viewer *viewer, size_t at, int y,
                        void (*draw)(int column, int y, char c))
{
    int column = 0;
    for (; at < viewer->length; at++) {
        char c = viewer->text[at];
        if (c == '\n')
            return at + 1;
        if (c == '\r' || (c & 0xC0) == 0x80) /* the latter only continues a character */
            continue;
        if (column >= viewer->columns)
            return at;
        if (c == '\t') {
            column += TAB_WIDTH - column % TAB_WIDTH;
        } else {
            if (draw)
                draw(column, y, c);
            column++;
        }
    }
    return at;
}

/* Find out where the lines start, for a new width of the window. */
static void find_lines(struct viewer *viewer)
{
    int count = 0;
    for (int pass = 0; pass < 2; pass++) { /* the first one just counts them */
        count = 0;
        for (size_t at = 0; at < viewer->length; at = read_line(viewer, at, 0, NULL)) {
            if (pass == 1)
                viewer->lines[count] = at;
            count++;
        }
        if (pass == 0) {
            free(viewer->lines);
            viewer->lines = malloc((size_t)count * sizeof(viewer->lines[0]));
            if (!viewer->lines) {
                count = 0;
                break;
            }
        }
    }
    viewer->bar.total = count;
}

static void draw_in_line(int column, int y, char c)
{
    draw_character(EDGE + column * FONT_WIDTH, y, c, COLOUR_TEXT, COLOUR_PAPER);
}

static struct area bar_area(int width, int height)
{
    return (struct area){ width - SCROLLBAR_WIDTH, 0, SCROLLBAR_WIDTH, height };
}

static void draw(struct window *window, int width, int height)
{
    const struct viewer *viewer = (const struct viewer *)window;
    fill(0, 0, width - SCROLLBAR_WIDTH, height, COLOUR_PAPER);
    for (int i = 0; i < viewer->bar.visible && viewer->bar.position + i < viewer->bar.total; i++)
        read_line(viewer, viewer->lines[viewer->bar.position + i], EDGE + i * FONT_HEIGHT,
                  draw_in_line);
    draw_sunken(0, 0, width - SCROLLBAR_WIDTH, height);
    scrollbar_draw(&viewer->bar, bar_area(width, height));
}

static void scroll_to(struct viewer *viewer, int position)
{
    int before = viewer->bar.position;
    scrollbar_move(&viewer->bar, position);
    if (viewer->bar.position != before)
        window_changed(&viewer->window);
}

static void handle_key(struct window *window, const struct key *key)
{
    struct viewer *viewer = (struct viewer *)window;
    int position = viewer->bar.position, page = viewer->bar.visible - 1;
    switch (key->code) {
    case KEY_UP:        scroll_to(viewer, position - 1); break;
    case KEY_DOWN:      scroll_to(viewer, position + 1); break;
    case KEY_PAGE_UP:   scroll_to(viewer, position - page); break;
    case ' ':
    case KEY_PAGE_DOWN: scroll_to(viewer, position + page); break;
    case KEY_HOME:      scroll_to(viewer, 0); break;
    case KEY_END:       scroll_to(viewer, viewer->bar.total); break;
    case KEY_ESCAPE:    window_close(window); break;
    }
}

static void resized(struct window *window, int width, int height)
{
    struct viewer *viewer = (struct viewer *)window;
    size_t first = viewer->bar.total > 0 ? viewer->lines[viewer->bar.position] : 0;
    int columns = (width - EXTRA_WIDTH) / FONT_WIDTH;
    if (columns != viewer->columns) {
        viewer->columns = columns;
        find_lines(viewer);
    }
    viewer->bar.visible = (height - EXTRA_HEIGHT) / FONT_HEIGHT;
    int position = 0; /* keep the same text at the top */
    while (position + 1 < viewer->bar.total && viewer->lines[position + 1] <= first)
        position++;
    scrollbar_move(&viewer->bar, position);
}

static void handle_pointer(struct window *window, const struct pointer *pointer)
{
    struct viewer *viewer = (struct viewer *)window;
    int before = viewer->bar.position;
    struct area area = bar_area(viewer->columns * FONT_WIDTH + EXTRA_WIDTH,
                                viewer->bar.visible * FONT_HEIGHT + EXTRA_HEIGHT);
    scrollbar_pointer(&viewer->bar, area, pointer);
    if (viewer->bar.position != before)
        window_changed(window);
}

static void closed(struct window *window)
{
    struct viewer *viewer = (struct viewer *)window;
    free(viewer->lines);
    free(viewer->text);
    free(viewer);
}

static const struct window_type type = {
    .draw = draw,
    .key = handle_key,
    .pointer = handle_pointer,
    .resized = resized,
    .closed = closed,
    .min_width = 20 * FONT_WIDTH + EXTRA_WIDTH,
    .min_height = 5 * FONT_HEIGHT + EXTRA_HEIGHT,
    .step_x = FONT_WIDTH,
    .step_y = FONT_HEIGHT,
};

/* Read a whole file. Returns NULL and why, if that is not possible. */
static char *read_file(const char *path, size_t *length, const char **problem)
{
    struct file_status status;
    int error = stat(path, &status);
    int fd = error ? error : open(path, O_RDONLY);
    *problem = error_text(fd);
    if (fd < 0)
        return NULL;
    char *text = NULL;
    if (status.type != INODE_FILE)
        *problem = "this is not a file";
    else if (status.size > MAX_SIZE)
        *problem = "the file is too large to be shown";
    else if (!(text = malloc(status.size + 1)))
        *problem = error_text(ENOMEM);

    *length = 0;
    int64_t count = 1;
    while (text && *length < status.size &&
           (count = read(fd, text + *length, status.size - *length)) > 0)
        *length += (size_t)count;
    close(fd);
    bool is_text = true;
    for (size_t i = 0; i < *length && i < 4096; i++)
        is_text &= text[i] != '\0';
    if (count < 0)
        *problem = error_text((int)count);
    else if (!is_text)
        *problem = "this is not a text file";
    if (text && (count < 0 || !is_text)) {
        free(text);
        return NULL;
    }
    return text;
}

void viewer_open(struct window *owner, const char *path)
{
    const char *problem;
    size_t length;
    char *text = read_file(path, &length, &problem);
    struct viewer *viewer = text ? malloc(sizeof(*viewer)) : NULL;
    if (text && !viewer) {
        free(text);
        problem = error_text(ENOMEM);
    }
    if (!viewer) {
        char message[NAME_MAX + 128];
        snprintf(message, sizeof(message), "%s cannot be opened: %s.", base_name(path), problem);
        dialog_error(owner, message);
        return;
    }
    enum { COLUMNS = 80, ROWS = 25 };
    *viewer = (struct viewer){
        .text = text,
        .length = length,
        .columns = COLUMNS,
        .bar = { .visible = ROWS },
    };
    find_lines(viewer);
    window_open(&viewer->window, &type, COLUMNS * FONT_WIDTH + EXTRA_WIDTH,
                ROWS * FONT_HEIGHT + EXTRA_HEIGHT, base_name(path), NULL);
}
