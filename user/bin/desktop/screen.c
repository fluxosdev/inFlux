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
static bool antialiasing;
static uint32_t *output; /* the scaled or filtered picture, when needed */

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
    if (antialiasing && area.width > 0 && area.height > 0) {
        /* The filter also reads the four neighbours of each changed pixel. */
        area = (struct area){ area.x - 1, area.y - 1, area.width + 2, area.height + 2 };
    }
    add_area(&to_show, area);
}

/* Returns the area on the screen. */
static struct display_area copy_to_output(struct area area)
{
    struct display_area result = { area.x * scale, area.y * scale, area.width * scale,
                                   area.height * scale };
    if (result.width > mode.width - result.x)
        result.width = mode.width - result.x;
    if (result.height > mode.height - result.y)
        result.height = mode.height - result.y;
    for (int y = result.y; y < result.y + result.height; y++) {
        uint32_t *row = output + (size_t)y * (size_t)mode.width;
        if (scale == 1) {
            memcpy(row + result.x, pixels_at(result.x, y), (size_t)result.width * sizeof(*row));
            continue;
        }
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

static uint32_t blend_corner(uint32_t center, uint32_t horizontal, uint32_t vertical)
{
    /* Add the weights without carrying between colour channels. */
    const uint32_t red_blue = 0xFF00FF, green = 0x00FF00;
    uint32_t rb = 6 * (center & red_blue) + (horizontal & red_blue) + (vertical & red_blue);
    uint32_t g = 6 * (center & green) + (horizontal & green) + (vertical & green);
    return ((rb >> 3) & red_blue) | ((g >> 3) & green);
}

/* Two matching neighbours across a corner suggest a diagonal when the opposite neighbours
 * match the center. Soften that corner while keeping straight horizontal and vertical edges. */
static void smooth_corners(struct area area)
{
    const uint32_t colour_mask = 0xF0F0F0; /* compare the upper four bits of each channel */
    int bottom = area.y + area.height, right = area.x + area.width;
    for (int y = area.y; y < bottom; y++) {
        const uint32_t *row = pixels_at(0, y);
        const uint32_t *north = y > 0 ? row - screen_width : row;
        const uint32_t *south = y + 1 < screen_height ? row + screen_width : row;
        for (int x = area.x; x < right; x++) {
            uint32_t west = x > 0 ? row[x - 1] : row[x];
            uint32_t east = x + 1 < screen_width ? row[x + 1] : row[x];
            if (((west ^ east) & colour_mask) == 0 ||
                ((north[x] ^ south[x]) & colour_mask) == 0)
                continue;

            bool at_left = ((east ^ row[x]) & colour_mask) == 0;
            bool at_top = ((south[x] ^ row[x]) & colour_mask) == 0;
            uint32_t side = at_left ? west : east;
            uint32_t vertical = at_top ? north[x] : south[x];
            uint32_t other = at_left ? east : west;
            uint32_t opposite = at_top ? south[x] : north[x];
            if ((((side ^ vertical) | (other ^ row[x]) | (opposite ^ row[x])) & colour_mask) != 0)
                continue;

            int px = x * scale + (at_left ? 0 : scale - 1);
            int py = y * scale + (at_top ? 0 : scale - 1);
            if (px < mode.width && py < mode.height)
                output[(size_t)py * (size_t)mode.width + px] = blend_corner(row[x], side, vertical);
        }
    }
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
        if (output)
            place = copy_to_output(area);
        if (antialiasing)
            smooth_corners(area);
        display_draw(display, output ? output : picture, &place);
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
    if (new_mode.width > MAX_DISPLAY_SIZE || new_mode.height > MAX_DISPLAY_SIZE)
        return -EINVAL;
    int width = (new_mode.width + new_scale - 1) / new_scale;
    int height = (new_mode.height + new_scale - 1) / new_scale;

    bool same_mode = is_same_mode(new_mode, mode);
    bool same_geometry = same_mode && new_scale == scale;
    bool new_antialiasing = preferences->antialiasing == 1;
    bool needs_output = new_scale > 1 || new_antialiasing;
    uint32_t *new_picture = same_geometry ? picture : create_picture(width, height);
    uint32_t *new_output = needs_output && same_mode ? output : NULL;
    if (needs_output && !new_output)
        new_output = create_picture(new_mode.width, new_mode.height);
    int error = !new_picture || (needs_output && !new_output) ? -ENOMEM : 0;
    if (!error && !same_mode)
        error = display_resize(display, new_mode.width, new_mode.height);
    if (error) {
        if (new_picture != picture)
            free(new_picture);
        if (new_output != output)
            free(new_output);
        return error;
    }
    if (new_picture != picture)
        free(picture);
    if (new_output != output)
        free(output);
    picture = new_picture;
    output = new_output;
    mode = new_mode;
    scale = new_scale;
    antialiasing = new_antialiasing;
    background = preferences->background & 0xFFFFFF;
    screen_width = width;
    screen_height = height;
    if (!same_geometry) {
        draw_on_screen();
        to_draw.count = to_show.count = 0; /* these can be beside the screen now */
    }
    wallpaper_configure(preferences->has_wallpaper ? preferences->wallpaper : NULL);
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
