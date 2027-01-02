#include "desktop.h"

/*
 * The dock: a row of large buttons in the bottom left corner, above all windows. The first one
 * opens a menu, and the others start programs.
 */

#define TILE_SIZE DOCK_HEIGHT
#define ICON_SIZE 48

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

static int held = -1; /* the tile on which the button has been pressed, or -1 */
static bool pressed;  /* the pointer is still there */

struct area dock_area(void)
{
    return (struct area){ 0, screen_height - TILE_SIZE, TILE_COUNT * TILE_STEP + 1, TILE_SIZE };
}

static struct area area_of(int tile)
{
    return (struct area){ tile * TILE_STEP, screen_height - TILE_SIZE, TILE_SIZE, TILE_SIZE };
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

void dock_draw(struct area area)
{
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

bool dock_is_used(void)
{
    return held >= 0;
}

static void press(int tile)
{
    if (!tiles[tile].action) {
        menu_open_at(area_of(tile), menu, sizeof(menu) / sizeof(menu[0]), NULL);
        return; /* that gets the release */
    }
    held = tile;
    pressed = true;
    draw_later(area_of(tile));
}

bool dock_pointer(const struct pointer *pointer)
{
    if (held < 0) {
        if (area_contains(clock_area(), pointer->x, pointer->y))
            return true; /* nothing happens there */
        if (!area_contains(dock_area(), pointer->x, pointer->y))
            return false;
        /* A double click should not open two windows. */
        if (pointer->action == POINTER_PRESSED && pointer->button == BUTTON_LEFT && !pointer->twice)
            press(pointer->x / TILE_STEP < TILE_COUNT ? pointer->x / TILE_STEP : TILE_COUNT - 1);
        return true;
    }

    bool inside = area_contains(area_of(held), pointer->x, pointer->y);
    if (inside != pressed)
        draw_later(area_of(held));
    pressed = inside;
    if (pointer->action == POINTER_RELEASED && pointer->button == BUTTON_LEFT) {
        int tile = held;
        held = -1;
        draw_later(area_of(tile));
        if (inside)
            tiles[tile].action(NULL);
    }
    return true;
}
