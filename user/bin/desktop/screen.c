#include "desktop.h"

int screen_width, screen_height;
uint32_t background;
int display;

static uint32_t *picture; /* of the screen, row by row */

/* With a scale above 1, the picture is smaller than the screen, and every pixel of it becomes a
 * square. At the right and bottom edges these can be cut off. */
static int scale;                 /* 0 until there is a picture */
static struct display_mode mode;  /* of the screen */
static struct display_mode first; /* when the computer was started */
static uint32_t *enlarged; /* the picture as it is on the screen, or NULL if it is the same */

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

/* Returns the area on the screen. */
static struct display_area enlarge(struct area area)
{
    struct display_area result = { area.x * scale, area.y * scale, area.width * scale,
                                   area.height * scale };
    if (result.width > mode.width - result.x)
        result.width = mode.width - result.x;
    if (result.height > mode.height - result.y)
        result.height = mode.height - result.y;
    for (int y = result.y; y < result.y + result.height; y++) {
        uint32_t *row = enlarged + (size_t)y * (size_t)mode.width;
        if (y % scale != 0) {
            memcpy(row + result.x, row - mode.width + result.x,
                   (size_t)result.width * sizeof(*row));
            continue;
        }
        const uint32_t *source = pixels_at(0, y / scale);
        for (int x = result.x; x < result.x + result.width; x++)
            row[x] = source[x / scale];
    }
    return result;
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
        struct display_area place = { area.x, area.y, area.width, area.height };
        if (enlarged)
            place = enlarge(area);
        display_draw(display, enlarged ? enlarged : picture, &place);
    }
    uncover();
    to_show.count = 0;
}

/* --- The pointer ----------------------------------------------------------- */

static int pixel_x, pixel_y;

void screen_set_pointer(int x, int y)
{
    pixel_x = x;
    pixel_y = y;
}

/* The screen may have become smaller since. */
void screen_get_pointer(int *x, int *y)
{
    *x = pixel_x / scale < screen_width ? pixel_x / scale : screen_width - 1;
    *y = pixel_y / scale < screen_height ? pixel_y / scale : screen_height - 1;
}

void draw_on_screen(void)
{
    draw_on(picture, screen_width, screen_height);
}

/* --- Settings -------------------------------------------------------------- */

static uint32_t *create_picture(int width, int height)
{
    return malloc((size_t)width * (size_t)height * sizeof(uint32_t));
}

int screen_configure(const struct display_preferences *preferences)
{
    struct display_mode new_mode = is_mode(preferences->mode) ? preferences->mode : first;
    int new_scale = usable_scale(new_mode, preferences->scale);
    if (is_same_mode(new_mode, mode) && new_scale == scale) {
        background = preferences->background & 0xFFFFFF;
        wallpaper_configure(preferences->has_wallpaper ? preferences->wallpaper : NULL);
        draw_later((struct area){ 0, 0, screen_width, screen_height });
        return 0;
    }
    if (new_mode.width > MAX_DISPLAY_SIZE || new_mode.height > MAX_DISPLAY_SIZE)
        return -EINVAL;
    int width = (new_mode.width + new_scale - 1) / new_scale;
    int height = (new_mode.height + new_scale - 1) / new_scale;

    uint32_t *new_picture = create_picture(width, height);
    uint32_t *new_enlarged = new_scale > 1 ? create_picture(new_mode.width, new_mode.height) : NULL;
    int error = !new_picture || (new_scale > 1 && !new_enlarged) ? -ENOMEM : 0;
    if (!error && !is_same_mode(new_mode, mode))
        error = display_resize(display, new_mode.width, new_mode.height);
    if (error) {
        free(new_picture);
        free(new_enlarged);
        return error;
    }
    free(picture);
    free(enlarged);
    picture = new_picture;
    enlarged = new_enlarged;
    mode = new_mode;
    scale = new_scale;
    background = preferences->background & 0xFFFFFF;
    screen_width = width;
    screen_height = height;
    draw_on_screen();
    wallpaper_configure(preferences->has_wallpaper ? preferences->wallpaper : NULL);
    to_draw.count = to_show.count = 0; /* these can be beside the screen now */
    draw_later((struct area){ 0, 0, screen_width, screen_height });
    return 0;
}

int screen_init(void)
{
    struct display_info info;
    struct display_preferences preferences;
    display = display_open(&info);
    if (display < 0)
        return display;
    first = mode = (struct display_mode){ info.width, info.height };
    screen_set_pointer(info.width / 2, info.height / 2);
    load_display_preferences(&preferences);
    int error = screen_configure(&preferences);
    if (!error)
        return 0;
    /* It is from another computer, or the boot loader takes care of it. */
    preferences.mode = first;
    return screen_configure(&preferences);
}
