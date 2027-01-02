#include <gui.h>
#include <picture_file.h>

#include "lib/unicode.h"
#include "image.h"

#define TOOLBOX_WIDTH 94
#define TOOLS_TOP (TOOLBAR_HEIGHT + 6)
#define PALETTE_HEIGHT 54
#define SWATCH_STEP 22
#define SWATCH_X 40
#define DEFAULT_WIDTH 640
#define DEFAULT_HEIGHT 400

enum drawing_tool { PENCIL, BRUSH, ERASER, LINE, BOX, BUCKET, PICKER, DRAWING_TOOLS };

static const char *const tool_names[] = {
    "Pencil", "Brush", "Eraser", "Line", "Rectangle", "Fill", "Pick Colour",
};

static const uint32_t palette[] = {
    0x000000, 0x555753, 0x888A85, 0xD3D7CF, 0xFFFFFF,
    0xCC0000, 0xF57900, 0xEDD400, 0x73D216, 0x008080,
    0x3465A4, 0x75507B, 0xCC6699, 0x8F5902,
};
#define COLOURS ((int)(sizeof(palette) / sizeof(palette[0])))

static const int brush_sizes[] = { 1, 3, 7 };

struct point { int x, y; };

struct paint {
    struct window window;
    struct toolbar toolbar;
    struct image image;
    uint32_t *other; /* most recent undo or redo, when there is one */
    uint32_t *draft; /* the stroke in progress */
    uint64_t revision, other_revision, saved_revision, last_revision;
    bool can_redo;
    enum drawing_tool tool;
    int brush_size;
    uint32_t colour;
    struct point anchor, last;

    char source[PATH_MAX]; /* name shown in the title, even for an imported image */
    char path[PATH_MAX];   /* where Save writes, once a PNG is associated */
    char target[PATH_MAX];
    struct file_status saved_file, target_file;
    bool close_after_save;
};

static bool open_canvas(struct window *owner, const char *path);

static int smaller(int first, int second)
{
    return first < second ? first : second;
}

static int larger(int first, int second)
{
    return first > second ? first : second;
}

static size_t bytes_in(const struct image *image)
{
    return (size_t)image->width * image->height * sizeof(*image->pixels);
}

static const char *name_of(const struct paint *paint)
{
    return paint->source[0] ? base_name(paint->source) : "Untitled";
}

static void update_title(struct paint *paint)
{
    char title[64];
    bool modified = paint->revision != paint->saved_revision;
    snprintf(title, sizeof(title), "Paint - %s%s", modified ? "*" : "", name_of(paint));
    window_set_title(&paint->window, title);
    window_set_modified(&paint->window, modified);
}

static struct area canvas_area(const struct paint *paint, int width, int height)
{
    int room_x = larger(1, width - TOOLBOX_WIDTH - 16);
    int room_y = larger(1, height - TOOLBAR_HEIGHT - PALETTE_HEIGHT - 16);
    int x = smaller(room_x, paint->image.width), y = smaller(room_y, paint->image.height);
    if (x * paint->image.height < y * paint->image.width)
        y = larger(1, x * paint->image.height / paint->image.width);
    else
        x = larger(1, y * paint->image.width / paint->image.height);
    return (struct area){ TOOLBOX_WIDTH + 8 + (room_x - x) / 2,
                          TOOLBAR_HEIGHT + 8 + (room_y - y) / 2, x, y };
}

static struct area canvas(const struct paint *paint)
{
    return canvas_area(paint, paint->window.frame.width, paint->window.frame.height);
}

static struct area status_area(int width, int height)
{
    return (struct area){ 0, height - 23, width, 23 };
}

static struct area tool_area(int tool)
{
    return (struct area){ 6, TOOLS_TOP + tool * 25, TOOLBOX_WIDTH - 12, 23 };
}

static struct area size_area(int size)
{
    return (struct area){ 6 + size * 28, TOOLS_TOP + DRAWING_TOOLS * 25 + 19, 26, 22 };
}

static struct area swatch_area(int index, int height)
{
    return (struct area){ SWATCH_X + index * SWATCH_STEP, height - 48, 20, 20 };
}

static struct area colour_area(int height)
{
    return (struct area){ 6, height - 49, 26, 22 };
}

static void draw_swatch(struct area area, uint32_t colour, bool selected)
{
    draw_outline(area.x, area.y, area.width, area.height, COLOUR_OUTLINE);
    if (selected)
        draw_sunken(area.x + 1, area.y + 1, area.width - 2, area.height - 2);
    else
        draw_raised(area.x + 1, area.y + 1, area.width - 2, area.height - 2);
    fill(area.x + 2, area.y + 2, area.width - 4, area.height - 4, colour);
    if (selected)
        draw_outline(area.x + 3, area.y + 3, area.width - 6, area.height - 6,
                     colour < 0x808080 ? COLOUR_LIGHT : COLOUR_OUTLINE);
}

static void draw_canvas(const struct paint *paint, struct area area)
{
    draw_sunken(area.x - 1, area.y - 1, area.width + 2, area.height + 2);
    struct area visible = area_intersect(drawn_area(), area);
    const uint32_t *pixels = paint->draft ? paint->draft : paint->image.pixels;
    int width = paint->image.width, height = paint->image.height;
    for (int y = visible.y; y < visible.y + visible.height; y++) {
        const uint32_t *row = pixels + (size_t)((y - area.y) * height / area.height) * width;
        uint32_t *out = row_start(visible.x, y, visible.width);
        for (int x = visible.x; x < visible.x + visible.width; x++)
            *out++ = row[(x - area.x) * width / area.width];
        row_end();
    }
}

static void draw(struct window *window, int width, int height)
{
    const struct paint *paint = (const struct paint *)window;
    struct area status = status_area(width, height);
    fill(0, 0, width, height, COLOUR_FACE);
    toolbar_draw(&paint->toolbar, window);

    fill(TOOLBOX_WIDTH, TOOLBAR_HEIGHT, width - TOOLBOX_WIDTH,
         height - TOOLBAR_HEIGHT - PALETTE_HEIGHT, 0x747D7D);
    fill(TOOLBOX_WIDTH - 1, TOOLBAR_HEIGHT, 1,
         height - TOOLBAR_HEIGHT - PALETTE_HEIGHT, COLOUR_SHADE);
    for (enum drawing_tool i = PENCIL; i < DRAWING_TOOLS; i++)
        button_draw(tool_area(i), tool_names[i], false, paint->tool == i, true);
    draw_text(&font_regular, 7, size_area(0).y - 17, "Brush size", 10, COLOUR_TEXT);
    for (int i = 0; i < 3; i++) {
        char label[] = { (char)('0' + brush_sizes[i]), '\0' };
        button_draw(size_area(i), label, false, paint->brush_size == i, true);
    }

    draw_canvas(paint, canvas_area(paint, width, height));
    fill(0, height - PALETTE_HEIGHT, width, 1, COLOUR_LIGHT);
    draw_swatch(colour_area(height), paint->colour, false);
    for (int i = 0; i < COLOURS; i++)
        draw_swatch(swatch_area(i, height), palette[i], paint->colour == palette[i]);
    draw_sunken(2, status.y, width - 4, status.height - 2);

    char label[96];
    const char *help = toolbar_help(&paint->toolbar);
    if (!help) {
        snprintf(label, sizeof(label), "%d x %d   #%06X   %s", paint->image.width,
                 paint->image.height, (unsigned)paint->colour, tool_names[paint->tool]);
        help = label;
    }
    draw_text(&font_regular, 8, status.y + 3, help, strlen(help), COLOUR_TEXT);
}

static void refresh_colour(struct paint *paint)
{
    int width = paint->window.frame.width, height = paint->window.frame.height;
    window_area_changed(&paint->window, (struct area){ 0, height - PALETTE_HEIGHT,
                                                      width, PALETTE_HEIGHT });
}

static void new_canvas(struct window *window)
{
    open_canvas(window, NULL);
}

static int resolve_path(char path[PATH_MAX], const char *directory, const char *input)
{
    if (!input[0])
        return -EINVAL;
    int length = input[0] == '/' ? snprintf(path, PATH_MAX, "%s", input)
                                 : snprintf(path, PATH_MAX, "%s%s%s", directory,
                                            strcmp(directory, "/") == 0 ? "" : "/", input);
    return length >= PATH_MAX ? -ENAMETOOLONG : 0;
}

static void open_path(struct window *window, const char *input)
{
    char path[PATH_MAX];
    int error = resolve_path(path, home_directory(), input);
    if (error)
        dialog_error(window, error_text(error));
    else
        open_canvas(window, path);
}

static void ask_to_open(struct window *window)
{
    dialog_ask(window, "Open Picture", "Path of the picture to open", "", "Open", open_path);
}

static void write_image(struct window *window, const char *input)
{
    (void)input;
    struct paint *paint = (struct paint *)window;
    bool close_after = paint->close_after_save;
    paint->close_after_save = false;
    int error = paint_write(paint->target, &paint->image, &paint->target_file);
    if (error) {
        dialog_error(window, error == -EBUSY ? "The destination changed. Try saving again."
                                             : error_text(error));
        return;
    }
    strcpy(paint->path, paint->target);
    strcpy(paint->source, paint->path);
    paint->saved_file = (struct file_status){ 0 };
    stat(paint->path, &paint->saved_file);
    paint->saved_revision = paint->revision;
    update_title(paint);
    if (close_after)
        window_close(window);
}

static void save_target(struct paint *paint)
{
    struct window *window = &paint->window;
    paint->target_file = (struct file_status){ 0 };
    int error = stat(paint->target, &paint->target_file);
    if (error == -ENOENT) {
        write_image(window, NULL);
    } else if (error || paint->target_file.type != INODE_FILE) {
        paint->close_after_save = false;
        dialog_error(window, error ? error_text(error) : "Choose a regular file for the picture.");
    } else if (paint->saved_file.id == paint->target_file.id &&
               paint->saved_file.version == paint->target_file.version) {
        write_image(window, NULL);
    } else {
        dialog_ask(window, "Replace Picture", "A file already exists at this path. Replace it?",
                   NULL, "Replace", write_image);
    }
}

static void save_path(struct window *window, const char *input)
{
    struct paint *paint = (struct paint *)window;
    int error = resolve_path(paint->target, home_directory(), input);
    if (!error) {
        size_t size = strlen(paint->target);
        if (paint->target[size - 1] == '/')
            error = -EISDIR;
        else if (size < 4 || !utf8_equal_ignoring_case(paint->target + size - 4, ".png")) {
            if (size + 4 >= sizeof(paint->target))
                error = -ENAMETOOLONG;
            else
                strcpy(paint->target + size, ".png");
        }
    }
    if (error) {
        paint->close_after_save = false;
        dialog_error(window, error_text(error));
        return;
    }
    save_target(paint);
}

static void ask_to_save(struct paint *paint)
{
    const char *name = paint->path[0] ? paint->path : "Untitled.png";
    if (strlen(name) > NAME_MAX)
        name = base_name(name);
    dialog_ask(&paint->window, "Save PNG As", "Path of the PNG file", name, "Save", save_path);
}

static void start_save(struct paint *paint, bool close_after)
{
    paint->close_after_save = close_after;
    if (paint->path[0]) {
        strcpy(paint->target, paint->path);
        save_target(paint);
    } else {
        ask_to_save(paint);
    }
}

static void save(struct window *window)
{
    start_save((struct paint *)window, false);
}

static void save_as(struct window *window)
{
    struct paint *paint = (struct paint *)window;
    paint->close_after_save = false;
    ask_to_save(paint);
}

static bool can_undo(const struct window *window)
{
    const struct paint *paint = (const struct paint *)window;
    return paint->other && !paint->can_redo;
}

static bool can_redo(const struct window *window)
{
    const struct paint *paint = (const struct paint *)window;
    return paint->other && paint->can_redo;
}

static void switch_revision(struct window *window)
{
    struct paint *paint = (struct paint *)window;
    uint32_t *pixels = paint->image.pixels;
    uint64_t revision = paint->revision;
    paint->image.pixels = paint->other;
    paint->revision = paint->other_revision;
    paint->other = pixels;
    paint->other_revision = revision;
    paint->can_redo = !paint->can_redo;
    update_title(paint);
    window_changed(window);
}

static const struct tool toolbar_tools[] = {
    { ICON_NEW, "New picture (Ctrl-N)", new_canvas, NULL, false },
    { ICON_OPEN, "Open a picture (Ctrl-O)", ask_to_open, NULL, false },
    { ICON_SAVE, "Save PNG (Ctrl-S)", save, NULL, false },
    { ICON_SAVE_AS, "Save PNG As", save_as, NULL, false },
    { ICON_UNDO, "Undo (Ctrl-Z)", switch_revision, can_undo, true },
    { ICON_REDO, "Redo (Ctrl-Y)", switch_revision, can_redo, false },
};

static bool begin_edit(struct paint *paint)
{
    size_t size = bytes_in(&paint->image);
    paint->draft = memory_get(size, false);
    if (!paint->draft) {
        dialog_error(&paint->window, error_text(ENOMEM));
        return false;
    }
    memcpy(paint->draft, paint->image.pixels, size);
    return true;
}

static void finish_edit(struct paint *paint)
{
    if (memcmp(paint->draft, paint->image.pixels, bytes_in(&paint->image)) == 0) {
        free(paint->draft);
    } else {
        free(paint->other);
        paint->other = paint->image.pixels;
        paint->other_revision = paint->revision;
        paint->image.pixels = paint->draft;
        paint->revision = ++paint->last_revision;
        paint->can_redo = false;
        update_title(paint);
        window_area_changed(&paint->window,
                            (struct area){ 0, 0, paint->window.frame.width, TOOLBAR_HEIGHT });
    }
    paint->draft = NULL;
}

static void dab(struct paint *paint, struct point point, int radius, uint32_t colour)
{
    int width = paint->image.width, height = paint->image.height;
    for (int y = larger(0, point.y - radius); y <= smaller(height - 1, point.y + radius); y++)
        for (int x = larger(0, point.x - radius); x <= smaller(width - 1, point.x + radius); x++) {
            int dx = x - point.x, dy = y - point.y;
            if (dx * dx + dy * dy <= radius * radius + radius)
                paint->draft[y * width + x] = colour;
        }
}

static void draw_line(struct paint *paint, struct point from, struct point to, int radius,
                      uint32_t colour)
{
    int dx = larger(from.x, to.x) - smaller(from.x, to.x);
    int dy = larger(from.y, to.y) - smaller(from.y, to.y);
    int sx = from.x < to.x ? 1 : -1, sy = from.y < to.y ? 1 : -1;
    int error = dx - dy;
    for (;;) {
        dab(paint, from, radius, colour);
        if (from.x == to.x && from.y == to.y)
            return;
        int doubled = error * 2;
        if (doubled > -dy) {
            error -= dy;
            from.x += sx;
        }
        if (doubled < dx) {
            error += dx;
            from.y += sy;
        }
    }
}

static void redraw_stroke(struct paint *paint, struct point from, struct point to, int radius)
{
    struct area area = canvas(paint);
    int width = paint->image.width, height = paint->image.height;
    int left = larger(0, smaller(from.x, to.x) - radius) * area.width / width;
    int top = larger(0, smaller(from.y, to.y) - radius) * area.height / height;
    int right = (smaller(width, larger(from.x, to.x) + radius + 1) * area.width + width - 1) /
                width;
    int bottom = (smaller(height, larger(from.y, to.y) + radius + 1) * area.height + height - 1) /
                 height;
    window_area_changed(&paint->window,
                        (struct area){ area.x + left, area.y + top, right - left, bottom - top });
}

static void stroke_to(struct paint *paint, struct point point)
{
    int radius = paint->tool == PENCIL ? 0 : brush_sizes[paint->brush_size] / 2;
    uint32_t colour = paint->tool == ERASER ? COLOUR_PAPER : paint->colour;
    struct point from = paint->last;
    if (paint->tool == LINE || paint->tool == BOX) {
        redraw_stroke(paint, paint->anchor, from, radius);
        memcpy(paint->draft, paint->image.pixels, bytes_in(&paint->image));
        from = paint->anchor;
    }
    if (paint->tool == BOX) {
        struct point top = { point.x, from.y }, side = { from.x, point.y };
        draw_line(paint, from, top, radius, colour);
        draw_line(paint, top, point, radius, colour);
        draw_line(paint, point, side, radius, colour);
        draw_line(paint, side, from, radius, colour);
    } else {
        draw_line(paint, from, point, radius, colour);
    }
    redraw_stroke(paint, from, point, radius);
    paint->last = point;
}

static void fill_region(struct paint *paint, struct point point)
{
    int width = paint->image.width, height = paint->image.height, count = width * height;
    int start = point.y * width + point.x;
    uint32_t before = paint->image.pixels[start];
    if (before == paint->colour)
        return;
    int *queue = memory_get((size_t)count * sizeof(*queue), false);
    if (!queue) {
        dialog_error(&paint->window, error_text(ENOMEM));
        return;
    }
    if (!begin_edit(paint)) {
        free(queue);
        return;
    }
    int used = 1;
    queue[0] = start;
    paint->draft[start] = paint->colour;
    for (int at = 0; at < used; at++) {
        int i = queue[at], x = i % width;
        int adjacent[] = { x > 0 ? i - 1 : -1, x + 1 < width ? i + 1 : -1,
                           i - width, i + width };
        for (int j = 0; j < 4; j++) {
            int next = adjacent[j];
            if (next >= 0 && next < count && paint->draft[next] == before) {
                paint->draft[next] = paint->colour;
                queue[used++] = next;
            }
        }
    }
    free(queue);
    finish_edit(paint);
    window_area_changed(&paint->window, canvas(paint));
}

static void set_colour(struct window *window, const char *input)
{
    struct paint *paint = (struct paint *)window;
    const char *hex = input + (input[0] == '#');
    uint32_t colour = 0;
    if (strlen(hex) == 6) {
        for (int i = 0; i < 6; i++) {
            char c = hex[i];
            int digit = c >= '0' && c <= '9' ? c - '0'
                      : c >= 'a' && c <= 'f' ? c - 'a' + 10
                      : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (digit < 0)
                goto invalid;
            colour = colour * 16 + (uint32_t)digit;
        }
        paint->colour = colour;
        refresh_colour(paint);
        return;
    }
invalid:
    dialog_error(window, "Enter six hexadecimal digits, for example #3465A4.");
}

static struct point canvas_point(const struct paint *paint, struct area area,
                                 const struct pointer *pointer)
{
    int x = larger(0, smaller(area.width - 1, pointer->x - area.x));
    int y = larger(0, smaller(area.height - 1, pointer->y - area.y));
    return (struct point){ x * paint->image.width / area.width,
                           y * paint->image.height / area.height };
}

static void handle_pointer(struct window *window, const struct pointer *pointer)
{
    struct paint *paint = (struct paint *)window;
    struct area area = canvas(paint);
    int x = pointer->x, y = pointer->y;
    int width = window->frame.width, height = window->frame.height;
    if (paint->draft) {
        bool release = pointer->action == POINTER_RELEASED && pointer->button == BUTTON_LEFT;
        if (release || pointer->action == POINTER_MOVED) {
            struct point point = canvas_point(paint, area, pointer);
            if (point.x != paint->last.x || point.y != paint->last.y)
                stroke_to(paint, point);
        }
        if (release)
            finish_edit(paint);
        return;
    }
    if (toolbar_pointer(&paint->toolbar, window, pointer, status_area(width, height)))
        return;
    if (pointer->action != POINTER_PRESSED || pointer->button != BUTTON_LEFT)
        return;

    if (area_contains(area, x, y)) {
        struct point point = canvas_point(paint, area, pointer);
        if (paint->tool == PICKER) {
            paint->colour = paint->image.pixels[point.y * paint->image.width + point.x];
            refresh_colour(paint);
        } else if (paint->tool == BUCKET) {
            fill_region(paint, point);
        } else if (begin_edit(paint)) {
            paint->anchor = paint->last = point;
            stroke_to(paint, point);
        }
        return;
    }
    for (int i = 0; i < DRAWING_TOOLS; i++)
        if (area_contains(tool_area(i), x, y)) {
            paint->tool = i;
            window_changed(window);
            return;
        }
    for (int i = 0; i < 3; i++)
        if (area_contains(size_area(i), x, y)) {
            paint->brush_size = i;
            if (paint->tool == PENCIL)
                paint->tool = BRUSH;
            window_changed(window);
            return;
        }
    for (int i = 0; i < COLOURS; i++)
        if (area_contains(swatch_area(i, height), x, y)) {
            paint->colour = palette[i];
            refresh_colour(paint);
            return;
        }
    if (area_contains(colour_area(height), x, y)) {
        char hex[8];
        snprintf(hex, sizeof(hex), "#%06X", (unsigned)paint->colour);
        dialog_ask(window, "Custom Colour", "RGB colour in hexadecimal", hex, "Use", set_colour);
    }
}

static void cancel_stroke(struct paint *paint)
{
    free(paint->draft);
    paint->draft = NULL;
    window_area_changed(&paint->window, canvas(paint));
}

static void handle_key(struct window *window, const struct key *key)
{
    struct paint *paint = (struct paint *)window;
    if (paint->draft) {
        if (key->code == KEY_ESCAPE)
            cancel_stroke(paint);
        return;
    }
    switch (key->code) {
    case CTRL('N'): new_canvas(window); break;
    case CTRL('O'): ask_to_open(window); break;
    case CTRL('S'): save(window); break;
    case CTRL('Z'):
        if (can_undo(window))
            switch_revision(window);
        break;
    case CTRL('Y'):
        if (can_redo(window))
            switch_revision(window);
        break;
    }
}

static void resized(struct window *window, int width, int height)
{
    (void)width;
    (void)height;
    struct paint *paint = (struct paint *)window;
    if (paint->draft)
        cancel_stroke(paint);
}

static void answer_closing(struct window *window, bool save_first)
{
    if (save_first)
        start_save((struct paint *)window, true);
    else
        window_close(window);
}

static bool closing(struct window *window)
{
    struct paint *paint = (struct paint *)window;
    if (paint->draft)
        finish_edit(paint);
    if (paint->revision == paint->saved_revision)
        return true;
    dialog_ask_to_save(window, "Save the changes to this picture before closing it?",
                       answer_closing);
    return false;
}

static void closed(struct window *window)
{
    struct paint *paint = (struct paint *)window;
    free(paint->image.pixels);
    free(paint->other);
    free(paint->draft);
    free(paint);
}

static const struct window_type type = {
    .draw = draw,
    .key = handle_key,
    .pointer = handle_pointer,
    .resized = resized,
    .closing = closing,
    .closed = closed,
    .min_width = SWATCH_X + COLOURS * SWATCH_STEP + 8,
    .min_height = TOOLS_TOP + DRAWING_TOOLS * 25 + 49 + PALETTE_HEIGHT,
};

static bool open_canvas(struct window *owner, const char *path)
{
    struct paint *paint = malloc(sizeof(*paint));
    if (!paint) {
        dialog_error(owner, error_text(ENOMEM));
        return false;
    }
    *paint = (struct paint){ .brush_size = 1 };
    const char *problem = NULL;
    if (path) {
        bool is_opaque_png;
        problem = paint_read(path, &paint->image, &paint->saved_file, &is_opaque_png);
        strcpy(paint->source, path);
        if (!problem && is_opaque_png)
            strcpy(paint->path, path);
        else
            paint->saved_file = (struct file_status){ 0 };
    } else {
        paint->image.width = DEFAULT_WIDTH;
        paint->image.height = DEFAULT_HEIGHT;
        paint->image.pixels = memory_get(bytes_in(&paint->image), false);
        if (paint->image.pixels)
            for (int i = 0; i < DEFAULT_WIDTH * DEFAULT_HEIGHT; i++)
                paint->image.pixels[i] = COLOUR_PAPER;
        else
            problem = error_text(ENOMEM);
    }
    if (problem) {
        dialog_error(owner, problem);
        free(paint);
        return false;
    }
    toolbar_init(&paint->toolbar, toolbar_tools, sizeof(toolbar_tools) / sizeof(toolbar_tools[0]));
    window_open(&paint->window, &type, DEFAULT_WIDTH + TOOLBOX_WIDTH + 16,
                DEFAULT_HEIGHT + TOOLBAR_HEIGHT + PALETTE_HEIGHT + 16, "Paint", NULL);
    update_title(paint);
    return true;
}

int main(int argc, char **argv)
{
    char path[PATH_MAX];
    if (argc > 2) {
        fdprintf(STDERR, "usage: paint [PICTURE]\n");
        return 2;
    }
    if (argc == 2) {
        char directory[PATH_MAX] = "/";
        int error = argv[1][0] == '/' ? 0 : getcwd(directory, sizeof(directory));
        if (error >= 0)
            error = resolve_path(path, directory, argv[1]);
        if (error < 0) {
            complain("paint", argv[1], error);
            return 1;
        }
        chdir("/");
    }
    gui_start("paint");
    bool opened = open_canvas(NULL, argc == 2 ? path : NULL);
    gui_run(&(struct application){ 0 });
    return opened ? 0 : 1;
}
