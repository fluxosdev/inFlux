#include "desktop.h"

/* --- The menu of the desktop ----------------------------------------------- */

static void open_terminal(struct window *window)
{
    (void)window;
    terminal_open_shell("/");
}

static void open_files(struct window *window)
{
    (void)window;
    files_open("/");
}

static void use_power(enum power_action action)
{
    char message[128];
    int error = power(action); /* this only returns if it fails */
    snprintf(message, sizeof(message), "The computer cannot be %s: %s.",
             action == POWER_OFF ? "switched off" : "restarted", error_text(error));
    dialog_error(NULL, message);
}

static void shut_down(struct window *window)
{
    (void)window;
    use_power(POWER_OFF);
}

static void restart(struct window *window)
{
    (void)window;
    use_power(POWER_RESTART);
}

static const struct menu_item menu[] = {
    { "Terminal", ICON_TERMINAL, open_terminal, false, false },
    { "Files", ICON_FILES, open_files, false, false },
    { "Shut Down", ICON_SHUT_DOWN, shut_down, false, true },
    { "Restart", ICON_RESTART, restart, false, false },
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

/* What is below the pointer, while that is in the picture. */
static uint32_t pixels_below[SHAPE_SIZE * SHAPE_SIZE];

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
    show_later(shown_at);
    show_later(area);
    shape = new_shape;
    shown_at = area;
}

static void draw_pointer(void)
{
    picture_save(shown_at, pixels_below);
    draw_within(shown_at, shown_at.x, shown_at.y);
    draw_pattern(0, 0, shape->pattern, shape->rows, 0);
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
    struct key key = { KEY_OTHER, event->text, (size_t)event->length };
    if (event->length == 1)
        key.code = (uint8_t)event->text[0];
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        if (strlen(keys[i].text) == key.length && memcmp(keys[i].text, key.text, key.length) == 0)
            key.code = keys[i].code;
    }
    if (menu_is_open())
        menu_key(&key);
    else
        windows_key(&key);
}

static void send_pointer(const struct pointer *pointer)
{
    if (menu_is_open()) {
        menu_pointer(pointer);
        /* A click beside the menu closes it, and then does what it would do without it. */
        if (menu_is_open() || pointer->action != POINTER_PRESSED)
            return;
    }
    if (!windows_pointer(pointer) && pointer->action == POINTER_PRESSED &&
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
    struct pointer pointer = { .x = event->x, .y = event->y, .held = held };
    if (event->x != pointer_x || event->y != pointer_y) {
        pointer_x = event->x;
        pointer_y = event->y;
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

static void handle_event(const struct event *event)
{
    switch (event->type) {
    case EVENT_KEY:
        handle_key(event);
        break;
    case EVENT_POINTER:
        handle_pointer(event);
        break;
    case EVENT_TERMINAL:
        terminal_changed(event->terminal);
        break;
    }
}

/* --- Everything ------------------------------------------------------------ */

#define MAX_EVENTS     100  /* to handle before drawing */
#define LOOK_INTERVAL  1000 /* milliseconds, for changes that nobody tells us about */
#define TASKS_INTERVAL 50   /* the same while there are tasks */

static void draw(struct area area)
{
    windows_draw(area);
    menu_draw(area);
}

int main(void)
{
    int error = draw_init();
    if (error) {
        fdprintf(STDERR, "desktop: the screen cannot be used: %s\n",
                 error == -ENODEV ? "there is none" : error_text(error));
        return 1;
    }
    icons_load();
    pointer_x = screen_width / 2;
    pointer_y = screen_height / 2;
    draw_later((struct area){ 0, 0, screen_width, screen_height });
    terminal_open_shell("/");

    uint64_t next_look = 0;
    for (;;) {
        uint64_t now = uptime();
        if (now >= next_look) {
            files_update();
            next_look = now + LOOK_INTERVAL;
        }
        int timeout = (int)(next_look - now);
        if (tasks_update() && timeout > TASKS_INTERVAL)
            timeout = TASKS_INTERVAL;
        int refresh = terminals_update(now);
        if (refresh >= 0 && timeout > refresh)
            timeout = refresh;
        update_pointer();
        draw_now(draw, draw_pointer, remove_pointer);

        struct event event;
        int result = display_event(display, &event, timeout);
        for (int i = 0; result == 1 && i < MAX_EVENTS; i++) {
            handle_event(&event);
            result = i + 1 < MAX_EVENTS ? display_event(display, &event, 0) : 0;
        }
        if (result < 0) {
            complain("desktop", "events", result);
            return 1;
        }
    }
}
