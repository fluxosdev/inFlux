#include "desktop.h"

/* --- The menu of the desktop ----------------------------------------------- */

static void action_display_settings(struct window *window)
{
    char *const arguments[] = { "settings", "display", NULL };
    launch(window, arguments);
}

static const struct menu_item menu[] = {
    { "Display Settings", ICON_SETTINGS, action_display_settings, false, false },
    { "Task Manager", ICON_MONITOR, action_processes, false, false },
};

/* --- The pointer ----------------------------------------------------------- */

#define SHAPE_SIZE 19

struct shape {
    int x, y; /* the pixel that points */
    const char *const *pattern;
    int rows;
};

static const char *const arrow[] = {
    "X           ",
    "XX          ",
    "X.X         ",
    "X..X        ",
    "X...X       ",
    "X....X      ",
    "X.....X     ",
    "X......X    ",
    "X.......X   ",
    "X........X  ",
    "X.........X ",
    "X......XXXXX",
    "X...X..X    ",
    "X..XX..X    ",
    "X.X  X..X   ",
    "XX   X..X   ",
    "X     X..X  ",
    "      X..X  ",
    "       XX   ",
};

static const char *const left_right[] = {
    "    XX     XX    ",
    "   X.X     X.X   ",
    "  X..X     X..X  ",
    " X...XXXXXXX...X ",
    "X...............X",
    " X...XXXXXXX...X ",
    "  X..X     X..X  ",
    "   X.X     X.X   ",
    "    XX     XX    ",
};

static const char *const up_down[] = {
    "    X    ",
    "   X.X   ",
    "  X...X  ",
    " X.....X ",
    "XXXX.XXXX",
    "   X.X   ",
    "   X.X   ",
    "   X.X   ",
    "   X.X   ",
    "   X.X   ",
    "   X.X   ",
    "   X.X   ",
    "XXXX.XXXX",
    " X.....X ",
    "  X...X  ",
    "   X.X   ",
    "    X    ",
};

/* From the top left to the bottom right. */
static const char *const diagonal[] = {
    "XXXXXXX      ",
    "X.....X      ",
    "X....X       ",
    "X...X        ",
    "X..X.X       ",
    "X.X X.X      ",
    "XX   X.X   XX",
    "      X.X X.X",
    "       X.X..X",
    "        X...X",
    "       X....X",
    "      X.....X",
    "      XXXXXXX",
};

static const char *const other_diagonal[] = {
    "      XXXXXXX",
    "      X.....X",
    "       X....X",
    "        X...X",
    "       X.X..X",
    "      X.X X.X",
    "XX   X.X   XX",
    "X.X X.X      ",
    "X..X.X       ",
    "X...X        ",
    "X....X       ",
    "X.....X      ",
    "XXXXXXX      ",
};

static const struct shape shapes[] = {
    { 0, 0, arrow, 19 },
    { 8, 4, left_right, 9 },
    { 4, 8, up_down, 17 },
    { 6, 6, diagonal, 13 },
    { 6, 6, other_diagonal, 13 },
};

static int pointer_x, pointer_y;
static struct area shown_at; /* the pointer, on the screen */
static const struct shape *shape;
static struct screen_layer layer = { .is_transparent = true };

/* What is below the pointer, while that is in the picture. */
static uint32_t pixels_below[SHAPE_SIZE * SHAPE_SIZE * MAX_DISPLAY_SCALE * MAX_DISPLAY_SCALE];

/* Find the shape that shows what can be done here, given the sides that can be moved. */
static const struct shape *find_shape(void)
{
    static const uint8_t indices[16] = {
        [1] = 1, [2] = 1, [4] = 2, [8] = 2,
        [1 + 4] = 3, [2 + 8] = 3, [2 + 4] = 4, [1 + 8] = 4,
    };
    return &shapes[indices[menu_is_open() ? 0 : windows_sides_at(pointer_x, pointer_y)]];
}

static void update_pointer(void)
{
    const struct shape *new_shape = find_shape();
    struct area area = { pointer_x - new_shape->x, pointer_y - new_shape->y, SHAPE_SIZE,
                         SHAPE_SIZE };
    if (shape == new_shape && area.x == shown_at.x && area.y == shown_at.y)
        return;
    cover_later(shown_at);
    cover_later(area);
    if (shape != new_shape)
        layer_free(&layer);
    shape = new_shape;
    shown_at = area;
}

static void draw_pointer(const void *unused, struct area area)
{
    (void)unused;
    draw_within(area, shown_at.x, shown_at.y);
    draw_pattern(0, 0, shape->pattern, shape->rows, 0);
}

static void add_pointer(void)
{
    picture_save(shown_at, pixels_below);
    draw_pointer(NULL, shown_at);
}

static void remove_pointer(void)
{
    picture_restore(shown_at, pixels_below);
}

/* --- Input ----------------------------------------------------------------- */

#define DOUBLE_CLICK_TIME     500 /* milliseconds */
#define DOUBLE_CLICK_DISTANCE 4

static void handle_key(const struct event *event)
{
    static const struct {
        const char *text;
        int code;
    } keys[] = {
        { "\e[A", KEY_UP },       { "\e[B", KEY_DOWN },       { "\e[C", KEY_RIGHT },
        { "\e[D", KEY_LEFT },     { "\e[H", KEY_HOME },       { "\e[F", KEY_END },
        { "\e[5~", KEY_PAGE_UP }, { "\e[6~", KEY_PAGE_DOWN }, { "\e[3~", KEY_DELETE },
    };
    struct key key = { KEY_OTHER, event->text, (size_t)event->length, false, false };
    if (event->length == 1)
        key.code = (uint8_t)event->text[0];

    /* Take out Shift and Ctrl, which makes "\e[A" from "\e[1;2A", and "\e[5~" from "\e[5;2~". */
    char text[EVENT_TEXT_SIZE + 1] = "";
    memcpy(text, event->text, key.length);
    if (key.length == 6 && text[3] == ';') {
        int modifiers = text[4] - '1';
        key.shift = modifiers & 1;
        key.ctrl = modifiers & 4;
        text[text[5] == '~' ? 3 : 2] = text[5];
        text[text[5] == '~' ? 4 : 3] = '\0';
    }
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        if (strcmp(keys[i].text, text) == 0)
            key.code = keys[i].code;
    }
    if (menu_is_open())
        menu_key(&key);
    else
        windows_key(&key);
}

static void send_pointer(const struct pointer *pointer)
{
    /* A click beside the menu closes it, and then does what it would do without it. */
    if (menu_is_open() && menu_pointer(pointer))
        return;
    if (!dock_is_used() && windows_pointer(pointer))
        return;
    if (!dock_pointer(pointer) && pointer->action == POINTER_PRESSED &&
        pointer->button == BUTTON_RIGHT)
        menu_open(pointer->x, pointer->y, menu, sizeof(menu) / sizeof(menu[0]), NULL);
}

/* Find out whether a button has been pressed for the second time in a row. */
static bool is_double_click(const struct pointer *pointer, uint64_t time)
{
    static struct pointer last;
    static uint64_t last_time;
    int x = pointer->x - last.x, y = pointer->y - last.y;
    bool result = pointer->button == last.button && time - last_time <= DOUBLE_CLICK_TIME &&
                  x >= -DOUBLE_CLICK_DISTANCE && x <= DOUBLE_CLICK_DISTANCE &&
                  y >= -DOUBLE_CLICK_DISTANCE && y <= DOUBLE_CLICK_DISTANCE;
    last = *pointer;
    last_time = time;
    if (result)
        last.button = 0; /* a third time is the first one again */
    return result;
}

/* Turn the new state of the mouse into what has happened. */
static void handle_pointer(const struct event *event)
{
    static unsigned held;
    int x, y;
    screen_set_pointer(event->x, event->y);
    screen_get_pointer(&x, &y);
    struct pointer pointer = { .x = x, .y = y, .held = held };
    if (x != pointer_x || y != pointer_y) {
        pointer_x = x;
        pointer_y = y;
        pointer.action = POINTER_MOVED;
        send_pointer(&pointer);
    }
    for (unsigned button = BUTTON_LEFT; button <= BUTTON_MIDDLE; button <<= 1) {
        if (!((event->buttons ^ held) & button))
            continue;
        held ^= button;
        pointer.held = held;
        pointer.button = button;
        pointer.action = held & button ? POINTER_PRESSED : POINTER_RELEASED;
        pointer.twice = held & button && is_double_click(&pointer, event->time);
        send_pointer(&pointer);
    }
    if (event->wheel) {
        pointer.action = POINTER_WHEEL;
        pointer.button = 0;
        pointer.twice = false;
        pointer.wheel = event->wheel;
        send_pointer(&pointer);
    }
}

int configure(const struct display_preferences *preferences)
{
    int error = screen_configure(preferences);
    if (error)
        return error;
    menu_close();
    windows_fit();
    screen_get_pointer(&pointer_x, &pointer_y);
    return 0;
}

/* --- Everything ------------------------------------------------------------ */

#define MAX_EVENTS    100  /* to handle before drawing */
#define LOOK_INTERVAL 1000 /* milliseconds, for changes that nobody tells us about */

static void draw(struct area area)
{
    windows_draw(area);
    dock_draw(area);
    clock_draw(area);
    menu_draw(area);
}

static void show_layers(void)
{
    wallpaper_show();
    windows_show();
    dock_show();
    clock_show();
    menu_show();
    layer_show(&layer, shown_at, draw_pointer, NULL);
}

static const struct painter painter = { draw, add_pointer, remove_pointer, show_layers };

/* Handle some keys and what the mouse has done. Returns 0 or an error. */
static int handle_events(void)
{
    for (int i = 0; i < MAX_EVENTS; i++) {
        struct event event;
        int result = display_event(display, &event, 0);
        if (result != 1)
            return result;
        if (event.type == EVENT_KEY)
            handle_key(&event);
        else
            handle_pointer(&event);
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 5 && strcmp(argv[1], "--picture") == 0)
        return picture_send(argv[2], argv[3], argv[4]);
    int error = screen_init();
    if (error) {
        fdprintf(STDERR, "desktop: the screen cannot be used: %s\n",
                 error == -ENODEV ? "there is none" : error_text(error));
        return 1;
    }
    screen_get_pointer(&pointer_x, &pointer_y);
    if (!finish_trial()) /* a terminal could open above the question */
        action_terminal(NULL);
    play_startup_sound();

    uint64_t next_look = 0;
    for (;;) {
        uint64_t now = uptime();
        if (now >= next_look) {
            clock_update();
            dock_update();
            while (try_wait(-1, NULL) > 0)
                ; /* nobody needs to know how the programs have ended */
            next_look = now + LOOK_INTERVAL;
        }
        update_pointer();
        draw_now(&painter);
        programs_update();

        int fds[MAX_WAIT_FILES] = { display };
        uint64_t ready;
        int count = programs_get_files(fds), wallpaper = -1;
        if (wallpaper_file() >= 0 && count < MAX_WAIT_FILES) {
            wallpaper = count;
            fds[count++] = wallpaper_file();
        }
        int result = wait_files(fds, count, &ready, (int64_t)(next_look - now));
        if (result >= 0 && ready & 1)
            result = handle_events();
        if (result < 0) {
            complain("desktop", "events", result);
            return 1;
        }
        /* This comes first, as a program can change the settings, and so the file. */
        if (wallpaper >= 0 && ready >> wallpaper & 1) {
            wallpaper_read();
            ready &= ~(1ull << wallpaper);
        }
        programs_handle(ready);
        programs_accept();
    }
}
