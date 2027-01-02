#include "desktop.h"

/*
 * The menu that comes with the right mouse button, or with a button on the screen. Something can be
 * chosen by clicking on it, or by releasing the mouse button there after it has opened the menu.
 */

#define ITEM_HEIGHT    22
#define SEPARATOR      8 /* the additional height with a line */
#define EDGE           3
#define ICON_X         (EDGE + 5)
#define ICON_TEXT_X    29 /* for menus with icons */
#define PLAIN_TEXT_X   (EDGE + 6) /* for menus without icons */
#define ICON_RIGHT_PAD 14
#define PLAIN_RIGHT_PAD (EDGE + 6)
#define HOLD_TIME      300 /* milliseconds after which a release counts as choosing something */

static struct menu_item items[MAX_MENU_ITEMS];
static int item_count;
static int text_x;
static int selected; /* or -1 */
static int choice; /* the last one */
static struct window *window;
static struct area place; /* with a width of 0 if there is no menu */
static struct area opened_by; /* the button on the screen, whose size is 0 if there is none */
static uint64_t opened_at;
static struct screen_layer layer;

bool menu_is_open(void)
{
    return place.width > 0;
}

/* Get the top of an item, relative to the menu. With `item_count` it is the end of all. */
static int item_y(int index)
{
    int y = EDGE;
    for (int i = 0; i < index; i++)
        y += ITEM_HEIGHT + (i + 1 < item_count && items[i + 1].separated ? SEPARATOR : 0);
    return y;
}

void menu_open_at(struct area button, const struct menu_item new_items[], int count,
                  struct window *new_window)
{
    menu_close();
    if (count > MAX_MENU_ITEMS)
        count = MAX_MENU_ITEMS;
    memcpy(items, new_items, (size_t)count * sizeof(items[0]));
    item_count = count;
    window = new_window;
    selected = -1;
    opened_by = button;
    opened_at = uptime();

    int width = 0;
    bool has_icons = false;
    for (int i = 0; i < count; i++) {
        int text = text_width(&font_regular, items[i].text, strlen(items[i].text));
        if (text > width)
            width = text;
        if (items[i].icon < ICON_COUNT)
            has_icons = true;
    }
    text_x = has_icons ? ICON_TEXT_X : PLAIN_TEXT_X;
    width += text_x + (has_icons ? ICON_RIGHT_PAD : PLAIN_RIGHT_PAD);
    int height = item_y(count) + EDGE;
    int x = button.x, y = button.y + button.height;
    if (x + width > screen_width)
        x = screen_width - width;
    if (y + height > screen_height)
        y = button.y - height;
    place = (struct area){ x < 0 ? 0 : x, y < 0 ? 0 : y, width, height };
    layer_changed(&layer, place, place);
    dock_changed(opened_by);
}

void menu_open(int x, int y, const struct menu_item new_items[], int count,
               struct window *new_window)
{
    menu_open_at((struct area){ x, y, 0, 0 }, new_items, count, new_window);
}

bool menu_belongs_to(struct area button)
{
    return menu_is_open() && opened_by.width > 0 && opened_by.x == button.x &&
           opened_by.y == button.y;
}

void menu_close(void)
{
    if (!menu_is_open())
        return;
    draw_later(place);
    layer_free(&layer);
    dock_changed(opened_by);
    place.width = 0;
}

void menu_draw(struct area area)
{
    if (!menu_is_open() || area_intersect(area, place).width == 0)
        return;
    draw_within(area_intersect(area, place), place.x, place.y);
    fill(0, 0, place.width, place.height, COLOUR_FACE);
    draw_outline(0, 0, place.width, place.height, COLOUR_OUTLINE);
    draw_raised(1, 1, place.width - 2, place.height - 2);
    for (int i = 0; i < item_count; i++) {
        const struct menu_item *item = &items[i];
        int y = item_y(i);
        if (item->separated) {
            fill(EDGE + 1, y - SEPARATOR / 2 - 1, place.width - 2 * EDGE - 2, 1, COLOUR_SHADE);
            fill(EDGE + 1, y - SEPARATOR / 2, place.width - 2 * EDGE - 2, 1, COLOUR_LIGHT);
        }
        if (i == selected)
            fill(EDGE, y, place.width - 2 * EDGE, ITEM_HEIGHT, COLOUR_SELECTION);
        if (item->icon < ICON_COUNT)
            draw_icon(item->icon, ICON_SMALL, ICON_X, y + 3, !item->disabled);
        size_t length = strlen(item->text);
        if (item->disabled)
            draw_text(&font_regular, text_x + 1, y + 4, item->text, length, COLOUR_LIGHT);
        draw_text(&font_regular, text_x, y + 3, item->text, length,
                  item->disabled ? COLOUR_SHADE : i == selected ? COLOUR_SELECTED : COLOUR_TEXT);
    }
}

static void draw_layer(const void *unused, struct area area)
{
    (void)unused;
    menu_draw(area);
}

void menu_show(void)
{
    if (menu_is_open())
        layer_show(&layer, place, draw_layer, NULL);
}

static void select(int index)
{
    if (index >= 0 && items[index].disabled)
        index = -1;
    if (index != selected)
        layer_changed(&layer, place, place);
    selected = index;
}

static void choose(void)
{
    const struct menu_item *item = &items[selected];
    choice = selected;
    menu_close();
    item->action(window);
}

int menu_choice(void)
{
    return choice;
}

void menu_key(const struct key *key)
{
    switch (key->code) {
    case KEY_ESCAPE:
        menu_close();
        break;
    case KEY_ENTER:
        if (selected >= 0)
            choose();
        break;
    case KEY_UP:
    case KEY_DOWN: {
        int step = key->code == KEY_DOWN ? 1 : item_count - 1;
        int index = selected >= 0 ? selected : step == 1 ? item_count - 1 : 0;
        for (int i = 0; i < item_count; i++) {
            index = (index + step) % item_count;
            if (!items[index].disabled)
                break;
        }
        select(index);
        break;
    }
    }
}

bool menu_pointer(const struct pointer *pointer)
{
    bool inside = area_contains(place, pointer->x, pointer->y);
    int index = -1;
    for (int i = 0; i < item_count && inside; i++) {
        int y = pointer->y - place.y - item_y(i);
        if (y >= 0 && y < ITEM_HEIGHT)
            index = i;
    }
    select(index);
    if (pointer->action == POINTER_PRESSED && !inside) {
        menu_close();
        return area_contains(opened_by, pointer->x, pointer->y);
    }
    if (pointer->action == POINTER_RELEASED && selected >= 0 &&
        (pointer->button == BUTTON_LEFT || uptime() - opened_at > HOLD_TIME))
        choose();
    return true;
}
