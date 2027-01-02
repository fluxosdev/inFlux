#include "desktop.h"

/*
 * The dock: a row of large buttons in the bottom left corner, above all windows. The first one
 * opens a menu, and the others start programs. After them comes a tile for each window that is
 * minimized, which brings it back. These get narrower if there is not enough room for them.
 */

#define TILE_SIZE DOCK_HEIGHT
#define ICON_SIZE 48
#define TITLE_Y   45 /* in the tile of a window */

/* The tiles share the black lines between them. */
#define TILE_STEP (TILE_SIZE - 1)

static const struct menu_item menu[] = {
    { "About This PC", ICON_LOGO, action_about, false, false },
    { "File Manager", ICON_FILES, action_files, false, true },
    { "Terminal", ICON_TERMINAL, action_terminal, false, false },
    { "Web Browser", ICON_BROWSER, action_browser, false, false },
    { "Text Editor", ICON_EDIT, action_editor, false, false },
    { "Paint", ICON_PAINT, action_paint, false, false },
    { "Audio Player", ICON_SOUND, action_audio_player, false, false },
    { "Disks", ICON_DISK, action_disks, false, false },
    { "Settings", ICON_SETTINGS, action_settings, false, false },
    { "Task Manager", ICON_MONITOR, action_processes, false, false },
    { "Gears", ICON_GEARS, action_gears, false, false },
    { "Minesweeper", ICON_MINESWEEPER, action_minesweeper, false, false },
    { "Install inFlux", ICON_INSTALL, action_install, false, false },
    { "Shut Down", ICON_SHUT_DOWN, action_shut_down, false, true },
    { "Restart", ICON_RESTART, action_restart, false, false },
};

_Static_assert(sizeof(menu) / sizeof(menu[0]) <= MAX_MENU_ITEMS, "the size of the menu");

static const struct {
    enum icon_name icon;
    void (*action)(struct window *window); /* or NULL for the menu */
} tiles[] = {
    { ICON_LOGO, NULL },
    { ICON_FILES, action_files },
    { ICON_TERMINAL, action_terminal },
};

#define TILE_COUNT ((int)(sizeof(tiles) / sizeof(tiles[0])))

/* The tile on which the button has been pressed. Those of the windows have the numbers from TILE_COUNT
 * on. */
#define NO_TILE   (-1)
#define GONE_TILE (-2) /* it is not there any more */

static int held = NO_TILE;
static bool pressed; /* the pointer is still there */

static int window_count(void)
{
    int count = 0;
    for (const struct window *window = windows_minimized(); window; window = window->below)
        count++;
    return count;
}

/* How far it is from one window to the next one. */
static int window_step(void)
{
    int count = window_count(), room = clock_area().x - TILE_COUNT * TILE_STEP - 1;
    if (count == 0 || room / count >= TILE_STEP)
        return TILE_STEP;
    return room / count > 0 ? room / count : 1;
}

static struct area area_of(int tile)
{
    int y = screen_height - TILE_SIZE, number = tile - TILE_COUNT, step = window_step();
    if (number < 0)
        return (struct area){ tile * TILE_STEP, y, TILE_SIZE, TILE_SIZE };
    return (struct area){ TILE_COUNT * TILE_STEP + number * step, y, step + 1, TILE_SIZE };
}

struct area dock_area(void)
{
    struct area last = area_of(TILE_COUNT + window_count() - 1);
    return (struct area){ 0, last.y, last.x + last.width, last.height };
}

/* The tile at a place within the dock. The line at the right end belongs to the last one. */
static int tile_at(int x)
{
    int last = TILE_COUNT + window_count() - 1, beyond = x - TILE_COUNT * TILE_STEP;
    int tile = beyond < 0 ? x / TILE_STEP : TILE_COUNT + beyond / window_step();
    return tile < last ? tile : last;
}

void draw_tile(int width, int height, bool down)
{
    fill(0, 0, width, height, COLOUR_FACE);
    draw_outline(0, 0, width, height, COLOUR_OUTLINE);
    for (int edge = 1; edge <= 2; edge++) {
        if (down)
            draw_sunken(edge, edge, width - 2 * edge, height - 2 * edge);
        else
            draw_raised(edge, edge, width - 2 * edge, height - 2 * edge);
    }
}

/* A small picture of the window, with its title below. */
static void draw_window(struct window *window, int width, bool down)
{
    char title[sizeof(window->title) + 4];
    int margin = 5, inside = width - 2 * margin;
    if (inside < 1)
        return;
    draw_only((struct area){ margin, 0, inside + down, TILE_SIZE });
    window->type->draw_small(window, (struct area){ margin + down, margin + down, inside,
                                                    TITLE_Y - margin - 2 });
    shorten_text(&font_regular, window->title, inside, title, sizeof(title));
    size_t length = strlen(title);
    int x = (width - text_width(&font_regular, title, length)) / 2;
    draw_text(&font_regular, (x > margin ? x : margin) + down, TITLE_Y + down, title, length,
              COLOUR_TEXT);
}

void dock_draw(struct area area)
{
    struct window *window = windows_minimized();
    for (int i = TILE_COUNT; window; i++, window = window->below) {
        struct area tile = area_of(i), visible = area_intersect(area, tile);
        if (visible.width == 0)
            continue;
        bool down = i == held && pressed;
        draw_within(visible, tile.x, tile.y);
        draw_tile(tile.width, tile.height, down);
        draw_window(window, tile.width, down);
    }
    for (int i = 0; i < TILE_COUNT; i++) {
        struct area tile = area_of(i), visible = area_intersect(area, tile);
        if (visible.width == 0)
            continue;
        bool down = (i == held && pressed) || menu_belongs_to(tile);
        draw_within(visible, tile.x, tile.y);
        draw_tile(TILE_SIZE, TILE_SIZE, down);
        int margin = (TILE_SIZE - ICON_SIZE) / 2 + down;
        draw_icon(tiles[i].icon, ICON_HUGE, margin, margin, true);
    }
}

static struct screen_layer layer;

static void draw_layer(const void *unused, struct area area)
{
    (void)unused;
    dock_draw(area);
}

void dock_show(void)
{
    layer_show(&layer, dock_area(), draw_layer, NULL);
}

void dock_changed(struct area area)
{
    layer_changed(&layer, dock_area(), area);
}

bool dock_is_used(void)
{
    return held != NO_TILE;
}

/* Everything up to the clock, as the other windows can get another place or size. */
static void draw_all_later(void)
{
    dock_changed((struct area){ 0, screen_height - TILE_SIZE, screen_width, TILE_SIZE });
}

void dock_window_added(void)
{
    draw_all_later();
}

void dock_window_removed(int number)
{
    int tile = TILE_COUNT + number;
    if (held == tile)
        held = GONE_TILE;
    else if (held > tile)
        held--;
    draw_all_later();
}

void dock_update(void)
{
    struct window *window = windows_minimized();
    for (int i = TILE_COUNT; window; i++, window = window->below) {
        if (window->is_outdated)
            dock_changed(area_of(i));
        window->is_outdated = false;
    }
}

static struct window *window_of(int tile)
{
    struct window *window = windows_minimized();
    for (int i = TILE_COUNT; i < tile; i++)
        window = window->below;
    return window;
}

static void press(int tile)
{
    if (tile < TILE_COUNT && !tiles[tile].action) {
        menu_open_at(area_of(tile), menu, sizeof(menu) / sizeof(menu[0]), NULL);
        return; /* that gets the release */
    }
    held = tile;
    pressed = true;
    dock_changed(area_of(tile));
}

bool dock_pointer(const struct pointer *pointer)
{
    if (held == NO_TILE) {
        if (area_contains(clock_area(), pointer->x, pointer->y))
            return true; /* nothing happens there */
        if (!area_contains(dock_area(), pointer->x, pointer->y))
            return false;
        /* A double click should not open two windows. */
        if (pointer->action == POINTER_PRESSED && pointer->button == BUTTON_LEFT && !pointer->twice)
            press(tile_at(pointer->x));
        return true;
    }

    bool inside = held != GONE_TILE && area_contains(area_of(held), pointer->x, pointer->y);
    if (inside != pressed && held != GONE_TILE)
        dock_changed(area_of(held));
    pressed = inside;
    if (pointer->action == POINTER_RELEASED && pointer->button == BUTTON_LEFT) {
        int tile = held;
        held = NO_TILE;
        pressed = false;
        if (tile == GONE_TILE)
            return true;
        dock_changed(area_of(tile));
        if (inside && tile < TILE_COUNT)
            tiles[tile].action(NULL);
        else if (inside)
            window_raise(window_of(tile));
    }
    return true;
}
