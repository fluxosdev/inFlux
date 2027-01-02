#include "desktop.h"

/*
 * The windows and what their frames can do. From the outside to the inside, a frame has a black
 * line, a raised border, and a title bar with the title in the middle and buttons to minimize, to
 * maximize and to close the window on the right. The active window, which gets the keys, has a pattern of ridges next
 * to its title. Those that are minimized are only in the dock.
 */

#define BORDER        6
#define TITLE_HEIGHT  20
#define BUTTON_WIDTH  16
#define BUTTON_HEIGHT 14
#define BUTTON_STEP   (BUTTON_WIDTH + 2)

/* How far the corners go that change both sides. They end at the line below the title. */
#define CORNER (BORDER + TITLE_HEIGHT)

static struct window *top;       /* the active one */
static struct window *minimized; /* the first one; these are not below `top` */

/* On the title bar, from right to left. */
enum button { CLOSE_BUTTON, MAXIMIZE_BUTTON, MINIMIZE_BUTTON, NO_BUTTON };

/* --- Places ---------------------------------------------------------------- */

struct area window_content(const struct window *window)
{
    struct area frame = window->frame;
    return (struct area){ frame.x + BORDER, frame.y + BORDER + TITLE_HEIGHT,
                          frame.width - 2 * BORDER, frame.height - 2 * BORDER - TITLE_HEIGHT };
}

static bool has_button(const struct window *window, enum button button)
{
    return button == CLOSE_BUTTON || (button == MAXIMIZE_BUTTON && window->type->resized) ||
           (button == MINIMIZE_BUTTON && window->type->draw_small);
}

/* How many of the buttons before this one a window has, which is its place from the right. */
static int buttons_before(const struct window *window, enum button button)
{
    int count = 0;
    for (int i = 0; i < (int)button; i++)
        count += has_button(window, (enum button)i);
    return count;
}

static struct area button_of(const struct window *window, enum button button)
{
    struct area frame = window->frame;
    int from_right = BORDER + 1 + BUTTON_WIDTH + buttons_before(window, button) * BUTTON_STEP;
    return (struct area){ frame.x + frame.width - from_right, frame.y + BORDER + 1, BUTTON_WIDTH,
                          BUTTON_HEIGHT };
}

static enum button button_at(const struct window *window, int x, int y)
{
    for (int i = 0; i < NO_BUTTON; i++) {
        if (has_button(window, (enum button)i) &&
            area_contains(button_of(window, (enum button)i), x, y))
            return (enum button)i;
    }
    return NO_BUTTON;
}

static struct area title_of(const struct window *window)
{
    struct area frame = window->frame;
    return (struct area){ frame.x + BORDER, frame.y + BORDER, frame.width - 2 * BORDER,
                          TITLE_HEIGHT };
}

/* The topmost window at a place, or NULL. The dock and the clock are above all of them. */
static struct window *window_at(int x, int y)
{
    if (area_contains(dock_area(), x, y) || area_contains(clock_area(), x, y))
        return NULL;
    struct window *window = top;
    while (window && !area_contains(window->frame, x, y))
        window = window->below;
    return window;
}

/* The sides of a window that can be moved from a place. */
enum side {
    SIDE_LEFT = 1,
    SIDE_RIGHT = 2,
    SIDE_TOP = 4,
    SIDE_BOTTOM = 8,
};

static unsigned sides_at(const struct window *window, int x, int y)
{
    struct area frame = window->frame;
    struct area inside = { frame.x + BORDER, frame.y + BORDER, frame.width - 2 * BORDER,
                           frame.height - 2 * BORDER };
    if (!window->type->resized || window->is_maximized || !area_contains(frame, x, y) || area_contains(inside, x, y))
        return 0;
    x -= frame.x;
    y -= frame.y;
    unsigned sides = 0;
    if (x < BORDER || ((y < BORDER || y >= frame.height - BORDER) && x < CORNER))
        sides |= SIDE_LEFT;
    else if (x >= frame.width - BORDER ||
             ((y < BORDER || y >= frame.height - BORDER) && x >= frame.width - CORNER))
        sides |= SIDE_RIGHT;
    if (y < BORDER || (x < BORDER && y < CORNER) || (x >= frame.width - BORDER && y < CORNER))
        sides |= SIDE_TOP;
    else if (y >= frame.height - BORDER || ((x < BORDER || x >= frame.width - BORDER) &&
                                            y >= frame.height - CORNER))
        sides |= SIDE_BOTTOM;
    return sides;
}

/* --- Drawing --------------------------------------------------------------- */

static enum button pressed_button = NO_BUTTON; /* the one of the active window */

static void draw_button(const struct window *window, enum button button)
{
    static const char *const restore[7] = {
        "  XXXXXX",
        "  X    X",
        "XXXXXX X",
        "XXXXXX X",
        "X    XXX",
        "X    X  ",
        "XXXXXX  ",
    };
    static const char *const patterns[][7] = {
        [CLOSE_BUTTON] = {
            "XX    XX",
            " XX  XX ",
            "  XXXX  ",
            "   XX   ",
            "  XXXX  ",
            " XX  XX ",
            "XX    XX",
        },
        [MAXIMIZE_BUTTON] = {
            "XXXXXXXX",
            "XXXXXXXX",
            "X      X",
            "X      X",
            "X      X",
            "X      X",
            "XXXXXXXX",
        },
        [MINIMIZE_BUTTON] = {
            "        ",
            "        ",
            "        ",
            "        ",
            "        ",
            "XXXXXXXX",
            "XXXXXXXX",
        },
    };
    struct area area = button_of(window, button);
    bool pressed = button == pressed_button && window == top;
    int x = area.x - window->frame.x, y = area.y - window->frame.y;
    fill(x, y, area.width, area.height, COLOUR_FACE);
    draw_outline(x, y, area.width, area.height, COLOUR_OUTLINE);
    if (pressed)
        draw_sunken(x + 1, y + 1, area.width - 2, area.height - 2);
    else
        draw_raised(x + 1, y + 1, area.width - 2, area.height - 2);
    bool is_restore = button == MAXIMIZE_BUTTON && window->is_maximized;
    draw_pattern(x + 4 + pressed, y + 3 + pressed, is_restore ? restore : patterns[button], 7, 0);
}

static void draw_title(const struct window *window)
{
    int width = window->frame.width;
    /* The same on both sides, to be in the middle. */
    int margin = BORDER + BUTTON_WIDTH + 6 +
                 (buttons_before(window, NO_BUTTON) - 1) * BUTTON_STEP;
    char title[sizeof(window->title) + 4];
    shorten_text(&font_bold, window->title, width - 2 * margin, title, sizeof(title));
    int text = text_width(&font_bold, title, strlen(title));
    int x = (width - text) / 2, y = BORDER + 1;

    if (window != top) {
        draw_text(&font_bold, x + 1, y + 1, title, strlen(title), COLOUR_LIGHT);
        draw_text(&font_bold, x, y, title, strlen(title), COLOUR_SHADE);
        return;
    }
    int left = BORDER + 3, right = width - margin + 1;
    for (int ridge = 0; ridge < 6; ridge++) {
        fill(left, y + 1 + ridge * 2, x - 8 - left, 1, COLOUR_LIGHT);
        fill(left + 1, y + 2 + ridge * 2, x - 8 - left, 1, COLOUR_SHADE);
        fill(x + text + 8, y + 1 + ridge * 2, right - x - text - 8, 1, COLOUR_LIGHT);
        fill(x + text + 9, y + 2 + ridge * 2, right - x - text - 8, 1, COLOUR_SHADE);
    }
    draw_text(&font_bold, x, y, title, strlen(title), COLOUR_TEXT);
}

/* Divide the border into raised pieces: the corners that change both sides, and what is between
 * them. Each notch is the dark end of one piece and the light start of the next. */
static void draw_corners(int width, int height)
{
    const int columns[] = { CORNER - 2, width - CORNER }, rows[] = { CORNER - 2, height - CORNER };
    const int left[] = { 1, width - BORDER }, top_edge[] = { 1, height - BORDER };
    for (int i = 0; i < 2; i++) {
        for (int j = 0; j < 2; j++) {
            fill(columns[i], top_edge[j], 1, BORDER - 1, COLOUR_SHADE);
            fill(columns[i] + 1, top_edge[j], 1, BORDER - 2, COLOUR_LIGHT);
            fill(left[j], rows[i], BORDER - 1, 1, COLOUR_SHADE);
            fill(left[j], rows[i] + 1, BORDER - 2, 1, COLOUR_LIGHT);
        }
    }
}

static void draw_frame(const struct window *window)
{
    int width = window->frame.width, height = window->frame.height;
    fill(0, 0, width, BORDER + TITLE_HEIGHT, COLOUR_FACE);
    fill(0, 0, BORDER, height, COLOUR_FACE);
    fill(width - BORDER, 0, BORDER, height, COLOUR_FACE);
    fill(0, height - BORDER, width, BORDER, COLOUR_FACE);
    draw_outline(0, 0, width, height, COLOUR_OUTLINE);
    draw_raised(1, 1, width - 2, height - 2);
    draw_sunken(BORDER - 1, BORDER - 1, width - 2 * BORDER + 2, height - 2 * BORDER + 2);
    if (window->type->resized && !window->is_maximized)
        draw_corners(width, height);
    fill(BORDER, BORDER + TITLE_HEIGHT - 2, width - 2 * BORDER, 1, COLOUR_SHADE);
    fill(BORDER, BORDER + TITLE_HEIGHT - 1, width - 2 * BORDER, 1, COLOUR_LIGHT);
    draw_title(window);
    for (int i = 0; i < NO_BUTTON; i++) {
        if (has_button(window, (enum button)i))
            draw_button(window, (enum button)i);
    }
}

static bool covers(struct area outer, struct area inner)
{
    return area_contains(outer, inner.x, inner.y) &&
           area_contains(outer, inner.x + inner.width - 1, inner.y + inner.height - 1);
}

/* Draw a window, with its frame. */
static void draw_window(const void *what, struct area area)
{
    const struct window *window = what;
    struct area visible = area_intersect(area, window->frame), content = window_content(window);
    if (visible.width == 0)
        return;
    if (!covers(content, visible)) {
        draw_within(visible, window->frame.x, window->frame.y);
        draw_frame(window);
    }
    struct area inside = area_intersect(visible, content);
    if (inside.width > 0) {
        draw_within(inside, content.x, content.y);
        window->type->draw((struct window *)window, content.width, content.height);
    }
}

/* The same after all below it that can be seen. */
static void draw_from(const struct window *window, struct area area)
{
    if (!window) {
        wallpaper_draw(area);
        return;
    }
    if (!covers(window->frame, area))
        draw_from(window->below, area);
    draw_window(window, area);
}

void windows_draw(struct area area)
{
    draw_from(top, area);
}

static void show_from(struct window *window)
{
    if (!window)
        return;
    show_from(window->below);
    layer_show(&window->layer, window->frame, draw_window, window);
}

void windows_show(void)
{
    show_from(top);
}

/* A part of a window looks different. The area is on the screen. */
static void redraw(struct window *window, struct area area)
{
    layer_changed(&window->layer, window->frame, area);
}

void window_changed(struct window *window)
{
    if (window->is_minimized) {
        window->is_outdated = true;
        return;
    }
    redraw(window, window_content(window));
}

void window_area_changed(struct window *window, struct area area)
{
    struct area content = window_content(window);
    if (window->is_minimized) {
        window->is_outdated = true;
        return;
    }
    area.x += content.x;
    area.y += content.y;
    redraw(window, area_intersect(area, content));
}

/* --- Order ----------------------------------------------------------------- */

bool window_is_active(const struct window *window)
{
    return window == top;
}

/* This also takes it out of the dock. */
static void take_out(struct window *window)
{
    struct window **link = window->is_minimized ? &minimized : &top;
    int number = 0;
    for (; *link != window; number++)
        link = &(*link)->below;
    *link = window->below;
    if (window->is_minimized) {
        window->is_minimized = false;
        dock_window_removed(number);
    }
}

struct window *windows_minimized(void)
{
    return minimized;
}

static void set_active(struct window *window, bool is_active)
{
    draw_later(window->frame);
    redraw(window, title_of(window));
    if (window->type->activated)
        window->type->activated(window, is_active);
    else
        redraw(window, window_content(window));
}

/* Tell the windows about it if the active one has changed. */
static void update_active(struct window *old)
{
    if (old == top)
        return;
    if (old)
        set_active(old, false);
    if (top)
        set_active(top, true);
}

/* The window that has to be closed before one can be used, or NULL. */
static struct window *find_owned(const struct window *owner)
{
    struct window *window = top;
    while (window && window->owner != owner)
        window = window->below;
    return window;
}

static void move_to(struct window *window, int x, int y);

/* Bring a window to the top, and then what it owns. */
static void raise(struct window *window)
{
    struct window *old = top, *restored = window->is_minimized ? window : NULL;
    for (; window; window = find_owned(window)) {
        if (window == top)
            continue;
        take_out(window);
        window->below = top;
        top = window;
        draw_later(window->frame); /* any other window could have been above it */
    }
    if (restored) /* the dock can have become larger since */
        move_to(restored, restored->frame.x, restored->frame.y);
    update_active(old);
}

void window_raise(struct window *window)
{
    raise(window);
}

/* --- Opening and closing --------------------------------------------------- */

/* What the pointer is doing, from pressing a button to releasing it. */
static enum {
    NOTHING,
    MOVING,
    RESIZING,
    PUSHING, /* a button on the title bar is held down */
    INSIDE,  /* the content of the window gets all events */
} action;
static struct window *used;    /* the window for that */
static struct window *entered; /* the one whose content the pointer is on */
static enum button pushed;    /* the button for PUSHING; the pointer can be somewhere else now */
static unsigned moved_sides;
static int start_x, start_y;
static struct area start_frame;

static void fit_to_screen(struct window *window);

void window_open(struct window *window, const struct window_type *type, int width, int height,
                 const char *title, struct window *owner)
{
    static int position;
    if (owner && owner->is_minimized)
        raise(owner); /* the user has to see what this is about */
    width += 2 * BORDER;
    height += 2 * BORDER + TITLE_HEIGHT;
    int x = (screen_width - width) / 2, y = (screen_height - height) / 2;
    if (owner) {
        x = owner->frame.x + (owner->frame.width - width) / 2;
        y = owner->frame.y + (owner->frame.height - height) / 2;
    } else if (type->resized) { /* these are a bit below and right of the one before */
        x = 80 + position * 32;
        y = 56 + position * 32;
        position = (position + 1) % 8;
    }
    if (x + width > screen_width)
        x = screen_width - width;
    if (y + height > dock_area().y)
        y = dock_area().y - height;

    struct window *old = top;
    *window = (struct window){
        .type = type,
        .below = top,
        .frame = { x < 0 ? 0 : x, y < 0 ? 0 : y, width, height },
        .owner = owner,
    };
    top = window;
    window_set_title(window, title);
    update_active(old);
    if (type->resized)
        fit_to_screen(window);
}

void window_close(struct window *window)
{
    menu_close(); /* it could be for this window */
    for (struct window *owned; (owned = find_owned(window));)
        window_close(owned);
    if (used == window) {
        action = NOTHING;
        used = NULL;
        pressed_button = NO_BUTTON;
    }
    if (entered == window)
        entered = NULL;

    struct window *old = top;
    take_out(window);
    draw_later(window->frame);
    layer_free(&window->layer);
    update_active(old == window ? NULL : old);
    window->type->closed(window);
}

void window_set_title(struct window *window, const char *title)
{
    if (strncmp(window->title, title, sizeof(window->title) - 1) == 0)
        return;
    snprintf(window->title, sizeof(window->title), "%s", title);
    if (window->is_minimized)
        window->is_outdated = true;
    else
        redraw(window, title_of(window));
}

/* --- Moving and resizing --------------------------------------------------- */

static void set_frame(struct window *window, struct area frame)
{
    struct area old = window->frame;
    if (frame.x == old.x && frame.y == old.y && frame.width == old.width &&
        frame.height == old.height)
        return;
    draw_later(old);
    window->frame = frame;
    draw_later(frame);
    if (frame.width != old.width || frame.height != old.height) {
        struct area content = window_content(window);
        window->type->resized(window, content.width, content.height);
    }
}

/* The title bar must not get out of reach, or behind the dock or the clock. */
static void move_to(struct window *window, int x, int y)
{
    struct area frame = window->frame, dock = dock_area();
    int min_x = 60 - frame.width, max_x = screen_width - 60;
    frame.x = x < min_x ? min_x : x > max_x ? max_x : x;
    int left = dock.x + dock.width, right = clock_area().x; /* what is between them */
    if (frame.x > left)
        left = frame.x;
    if (frame.x + frame.width < right)
        right = frame.x + frame.width;
    int max_y = (right - left >= 60 ? screen_height : dock.y) - BORDER - TITLE_HEIGHT;
    frame.y = y < 0 ? 0 : y > max_y ? max_y : y;
    set_frame(window, frame);
}

/* Put a window into the dock, after the others there. It must not own any. */
static void minimize(struct window *window)
{
    struct window *old = top, **link = &minimized;
    take_out(window);
    while (*link)
        link = &(*link)->below;
    *link = window;
    window->below = NULL;
    window->is_minimized = true;
    window->is_outdated = false;
    if (entered == window)
        entered = NULL;
    draw_later(window->frame);
    layer_free(&window->layer); /* what changes from now on is only drawn when it comes back */
    update_active(old);
    dock_window_added();
    /* The title bar of another one can be where the dock is now. */
    for (struct window *other = top; other; other = other->below)
        move_to(other, other->frame.x, other->frame.y);
}

/* Find the best allowed size, given the one that the user wants. */
static int limit_size(int size, int minimum, int maximum, int step, int border)
{
    size -= border;
    if (maximum > 0 && size > maximum)
        size = maximum;
    if (size < minimum)
        size = minimum;
    if (step > 0)
        size -= (size - minimum) % step;
    return size + border;
}

/* Windows start above the dock, as they would be partly behind it otherwise. */
static void fit_to_screen(struct window *window)
{
    const struct window_type *type = window->type;
    struct area frame = window->frame;
    if (frame.width > screen_width)
        frame.width = limit_size(screen_width, type->min_width, type->max_width, type->step_x,
                                 2 * BORDER);
    if (frame.height > dock_area().y)
        frame.height = limit_size(dock_area().y, type->min_height, type->max_height, type->step_y,
                                  2 * BORDER + TITLE_HEIGHT);
    set_frame(window, frame);
}

/* Make a window smaller if needed, and move it until all of it is above the dock, if possible. */
static void fit(struct window *window)
{
    if (window->type->resized)
        fit_to_screen(window);
    struct area frame = window->frame;
    if (frame.x + frame.width > screen_width)
        frame.x = screen_width - frame.width;
    if (frame.y + frame.height > dock_area().y)
        frame.y = dock_area().y - frame.height;
    if (frame.x < 0)
        frame.x = 0;
    if (frame.y < 0)
        frame.y = 0;
    set_frame(window, frame);
}

/* All of the screen above the dock, as far as the window can be that large. The steps of its size do
 * not matter here, so that no gap is left. */
static struct area maximized_frame(const struct window *window)
{
    const struct window_type *type = window->type;
    return (struct area){ 0, 0,
        limit_size(screen_width, type->min_width, type->max_width, 0, 2 * BORDER),
        limit_size(dock_area().y, type->min_height, type->max_height, 0,
                   2 * BORDER + TITLE_HEIGHT) };
}

/* Maximize a window, or give it the place and size from before. */
static void toggle_maximized(struct window *window)
{
    window->is_maximized = !window->is_maximized;
    if (window->is_maximized) {
        window->restored = window->frame;
        set_frame(window, maximized_frame(window));
    } else {
        set_frame(window, window->restored);
        fit(window); /* the screen can have become smaller since */
    }
    redraw(window, window->frame); /* the button and the border look different in any case */
}

static void fit_all(struct window *first)
{
    for (struct window *window = first; window; window = window->below) {
        if (window->is_maximized)
            set_frame(window, maximized_frame(window));
        else
            fit(window);
    }
}

void windows_fit(void)
{
    fit_all(top);
    fit_all(minimized);
}

static void resize_by(struct window *window, int x, int y)
{
    const struct window_type *type = window->type;
    struct area frame = start_frame;
    int width = moved_sides & SIDE_LEFT ? frame.width - x
              : moved_sides & SIDE_RIGHT ? frame.width + x : frame.width;
    int height = moved_sides & SIDE_TOP ? frame.height - y
               : moved_sides & SIDE_BOTTOM ? frame.height + y : frame.height;
    if (moved_sides & SIDE_TOP && height > frame.y + frame.height)
        height = frame.y + frame.height; /* not above the screen */
    if (moved_sides & (SIDE_LEFT | SIDE_RIGHT))
        width = limit_size(width, type->min_width, type->max_width, type->step_x,
                           2 * BORDER);
    if (moved_sides & (SIDE_TOP | SIDE_BOTTOM))
        height = limit_size(height, type->min_height, type->max_height, type->step_y,
                            2 * BORDER + TITLE_HEIGHT);
    /* The opposite side stays where it is. */
    if (moved_sides & SIDE_LEFT)
        frame.x += frame.width - width;
    if (moved_sides & SIDE_TOP)
        frame.y += frame.height - height;
    frame.width = width;
    frame.height = height;
    set_frame(window, frame);
}

/* --- Input ----------------------------------------------------------------- */

void windows_key(const struct key *key)
{
    if (top && action == NOTHING && top->type->key)
        top->type->key(top, key);
}

static void send_pointer(struct window *window, const struct pointer *pointer)
{
    if (!window->type->pointer)
        return;
    struct area content = window_content(window);
    struct pointer relative = *pointer;
    relative.x -= content.x;
    relative.y -= content.y;
    window->type->pointer(window, &relative);
}

unsigned windows_sides_at(int x, int y)
{
    if (action == RESIZING)
        return moved_sides;
    if (action != NOTHING)
        return 0;
    const struct window *window = window_at(x, y);
    return window && !find_owned(window) ? sides_at(window, x, y) : 0;
}

static void enter(struct window *window, const struct pointer *pointer)
{
    if (window && (find_owned(window) ||
                   !area_contains(window_content(window), pointer->x, pointer->y)))
        window = NULL;
    if (entered && entered != window) {
        struct pointer left = *pointer;
        left.action = POINTER_LEFT;
        send_pointer(entered, &left);
    }
    entered = window;
}

static void press(struct window *window, const struct pointer *pointer)
{
    raise(window);
    if (window != top)
        return; /* there is a question to be answered first */
    used = window;
    start_x = pointer->x;
    start_y = pointer->y;
    start_frame = window->frame;
    if (area_contains(window_content(window), pointer->x, pointer->y)) {
        action = INSIDE;
        send_pointer(window, pointer);
    } else if (pointer->button != BUTTON_LEFT) {
        return;
    } else if ((pushed = button_at(window, pointer->x, pointer->y)) != NO_BUTTON) {
        action = PUSHING;
        pressed_button = pushed;
        redraw(window, button_of(window, pushed));
    } else if ((moved_sides = sides_at(window, pointer->x, pointer->y))) {
        action = RESIZING;
    } else if (!window->is_maximized && area_contains(title_of(window), pointer->x, pointer->y)) {
        action = MOVING;
    }
}

bool windows_let_go(void)
{
    if (action != NOTHING && action != INSIDE)
        return false;
    action = NOTHING;
    used = NULL;
    return true;
}

static void release(const struct pointer *pointer)
{
    struct window *window = used;
    bool (*closing)(struct window *) = window->type->closing;
    bool inside = button_at(window, pointer->x, pointer->y) == pushed;
    if (action == INSIDE)
        send_pointer(window, pointer);
    if (pointer->held != 0 || used != window)
        return; /* until all are released, or it has been closed by that */
    if (action == PUSHING) {
        pressed_button = NO_BUTTON;
        redraw(window, button_of(window, pushed));
        action = NOTHING;
        used = NULL;
        if (inside && pushed == MINIMIZE_BUTTON)
            minimize(window);
        else if (inside && pushed == MAXIMIZE_BUTTON)
            toggle_maximized(window);
        else if (inside && (!closing || closing(window)))
            window_close(window);
        return;
    } else if (action == RESIZING) { /* that can bring the title bar out of reach */
        move_to(window, window->frame.x, window->frame.y);
    }
    action = NOTHING;
    used = NULL;
}

static void move(const struct pointer *pointer)
{
    int x = pointer->x - start_x, y = pointer->y - start_y;
    enum button button = button_at(used, pointer->x, pointer->y) == pushed ? pushed : NO_BUTTON;
    switch (action) {
    case MOVING:
        move_to(used, start_frame.x + x, start_frame.y + y);
        break;
    case RESIZING:
        resize_by(used, x, y);
        break;
    case PUSHING:
        if (button != pressed_button)
            redraw(used, button_of(used, pushed));
        pressed_button = button;
        break;
    case INSIDE:
        send_pointer(used, pointer);
        break;
    case NOTHING:
        break;
    }
}

bool windows_pointer(const struct pointer *pointer)
{
    struct window *window = window_at(pointer->x, pointer->y);
    if (action != NOTHING) {
        if (pointer->action == POINTER_RELEASED)
            release(pointer);
        else if (pointer->action != POINTER_WHEEL)
            action == INSIDE ? send_pointer(used, pointer) : move(pointer);
        return true;
    }
    enter(window, pointer);
    if (pointer->action == POINTER_PRESSED && window)
        press(window, pointer);
    else if (entered)
        send_pointer(entered, pointer);
    return window;
}
