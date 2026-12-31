#include "desktop.h"

int screen_width, screen_height;
int display;

static uint32_t *picture; /* of the screen, row by row */

/* --- The picture ----------------------------------------------------------- */

static uint32_t *pixels_at(int x, int y)
{
    return picture + (size_t)y * (size_t)screen_width + x;
}

void picture_save(struct area area, uint32_t *pixels)
{
    area = area_intersect(area, (struct area){ 0, 0, screen_width, screen_height });
    for (int row = 0; row < area.height; row++, pixels += area.width)
        memcpy(pixels, pixels_at(area.x, area.y + row), (size_t)area.width * sizeof(*pixels));
}

void picture_restore(struct area area, const uint32_t *pixels)
{
    area = area_intersect(area, (struct area){ 0, 0, screen_width, screen_height });
    for (int row = 0; row < area.height; row++, pixels += area.width)
        memcpy(pixels_at(area.x, area.y + row), pixels, (size_t)area.width * sizeof(*pixels));
}

/* --- What has changed ------------------------------------------------------ */

static struct area_list to_draw, to_show;

/* What is beside the screen does not matter. */
static void add_area(struct area_list *list, struct area area)
{
    area = area_intersect(area, (struct area){ 0, 0, screen_width, screen_height });
    if (area.width > 0)
        areas_add(list, area);
}

void draw_later(struct area area)
{
    add_area(&to_draw, area);
}

void show_later(struct area area)
{
    add_area(&to_show, area);
}

void draw_now(void (*draw)(struct area area), void (*cover)(void), void (*uncover)(void))
{
    for (int i = 0; i < to_draw.count; i++) {
        draw(to_draw.areas[i]);
        show_later(to_draw.areas[i]);
    }
    to_draw.count = 0;
    if (to_show.count == 0)
        return;

    cover();
    for (int i = 0; i < to_show.count; i++) {
        struct area area = to_show.areas[i];
        display_draw(display, picture,
                     &(struct display_area){ area.x, area.y, area.width, area.height });
    }
    uncover();
    to_show.count = 0;
}

int screen_init(void)
{
    struct display_info info;
    display = display_open(&info);
    if (display < 0)
        return display;
    screen_width = info.width;
    screen_height = info.height;
    picture = malloc((size_t)screen_width * (size_t)screen_height * sizeof(*picture));
    if (!picture)
        return -ENOMEM;
    draw_on_screen();
    return 0;
}

void draw_on_screen(void)
{
    draw_on(picture, screen_width, screen_height);
}
