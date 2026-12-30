#include "desktop.h"

#include "drivers/font.h"
#include "lib/unicode.h"

int screen_width, screen_height;
int display;

static uint32_t *picture; /* of the screen, row by row */

/* --- Areas and the picture ------------------------------------------------- */

bool area_contains(struct area area, int x, int y)
{
    return x >= area.x && x < area.x + area.width && y >= area.y && y < area.y + area.height;
}

struct area area_intersect(struct area a, struct area b)
{
    int left = a.x > b.x ? a.x : b.x, top = a.y > b.y ? a.y : b.y;
    int right = a.x + a.width < b.x + b.width ? a.x + a.width : b.x + b.width;
    int bottom = a.y + a.height < b.y + b.height ? a.y + a.height : b.y + b.height;
    if (right <= left || bottom <= top)
        return (struct area){ 0 };
    return (struct area){ left, top, right - left, bottom - top };
}

/* The smallest area that contains both. */
static struct area join(struct area a, struct area b)
{
    int left = a.x < b.x ? a.x : b.x, top = a.y < b.y ? a.y : b.y;
    int right = a.x + a.width > b.x + b.width ? a.x + a.width : b.x + b.width;
    int bottom = a.y + a.height > b.y + b.height ? a.y + a.height : b.y + b.height;
    return (struct area){ left, top, right - left, bottom - top };
}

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

#define MAX_AREAS 24

struct area_list {
    struct area areas[MAX_AREAS];
    int count;
};

static struct area_list to_draw, to_show;

static int64_t size_of(struct area area)
{
    return (int64_t)area.width * area.height;
}

static void add_area(struct area_list *list, struct area area)
{
    area = area_intersect(area, (struct area){ 0, 0, screen_width, screen_height });
    if (area.width == 0)
        return;
    /* Join it with others if that is not more to draw than both. */
    for (int i = 0; i < list->count;) {
        struct area joined = join(list->areas[i], area);
        if (list->count < MAX_AREAS && size_of(joined) > size_of(list->areas[i]) + size_of(area)) {
            i++;
            continue;
        }
        area = joined;
        list->areas[i] = list->areas[--list->count];
        i = 0; /* now it can be close to one that it was not close to before */
    }
    list->areas[list->count++] = area;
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

int draw_init(void)
{
    struct display_info info;
    display = display_open(&info);
    if (display < 0)
        return display;
    screen_width = info.width;
    screen_height = info.height;
    picture = malloc((size_t)screen_width * (size_t)screen_height * sizeof(*picture));
    return picture ? 0 : -ENOMEM;
}

/* --- Shapes ---------------------------------------------------------------- */

static struct area limits; /* on the screen, and always within it */
static int origin_x, origin_y;

void draw_within(struct area area, int x, int y)
{
    limits = area_intersect(area, (struct area){ 0, 0, screen_width, screen_height });
    origin_x = x;
    origin_y = y;
}

void draw_only(struct area area)
{
    area.x += origin_x;
    area.y += origin_y;
    limits = area_intersect(limits, area);
}

struct area drawn_area(void)
{
    return (struct area){ limits.x - origin_x, limits.y - origin_y, limits.width, limits.height };
}

void fill(int x, int y, int width, int height, uint32_t colour)
{
    struct area area = area_intersect(
        limits, (struct area){ x + origin_x, y + origin_y, width, height });
    for (int row = area.y; row < area.y + area.height; row++) {
        uint32_t *pixels = pixels_at(area.x, row);
        for (int i = 0; i < area.width; i++)
            pixels[i] = colour;
    }
}

void fill_dotted(int x, int y, int width, int height, uint32_t colour, uint32_t other)
{
    struct area area = area_intersect(
        limits, (struct area){ x + origin_x, y + origin_y, width, height });
    for (int row = area.y; row < area.y + area.height; row++) {
        uint32_t *pixels = pixels_at(area.x, row);
        for (int i = 0; i < area.width; i++)
            pixels[i] = (area.x + i + row) & 1 ? colour : other;
    }
}

static void draw_edges(int x, int y, int width, int height, uint32_t top_left,
                       uint32_t bottom_right)
{
    fill(x, y, width - 1, 1, top_left);
    fill(x, y, 1, height - 1, top_left);
    fill(x, y + height - 1, width, 1, bottom_right);
    fill(x + width - 1, y, 1, height, bottom_right);
}

void draw_outline(int x, int y, int width, int height, uint32_t colour)
{
    draw_edges(x, y, width, height, colour, colour);
}

void draw_raised(int x, int y, int width, int height)
{
    draw_edges(x, y, width, height, COLOUR_LIGHT, COLOUR_SHADE);
}

void draw_sunken(int x, int y, int width, int height)
{
    draw_edges(x, y, width, height, COLOUR_SHADE, COLOUR_LIGHT);
}

void draw_pattern(int x, int y, const char *const pattern[], int rows, uint32_t colour)
{
    for (int row = 0; row < rows; row++) {
        for (int column = 0; pattern[row][column]; column++) {
            char c = pattern[row][column];
            if (c == 'X' || c == '.' || c == '#')
                fill(x + column, y + row, 1, 1, c == 'X' ? 0x000000 : c == '.' ? 0xFFFFFF : colour);
        }
    }
}

static uint32_t mix(uint32_t below, uint32_t above, uint32_t opacity, int shift)
{
    uint32_t a = above >> shift & 0xFF, b = below >> shift & 0xFF;
    return (a * opacity + b * (255 - opacity) + 127) / 255 << shift;
}

void draw_image(const uint8_t *image, int size, int x, int y, bool enabled)
{
    struct area area = area_intersect(limits,
                                      (struct area){ x + origin_x, y + origin_y, size, size });
    for (int row = area.y; row < area.y + area.height; row++) {
        uint32_t *pixels = pixels_at(area.x, row);
        const uint8_t *source = image + ((row - y - origin_y) * size + area.x - x - origin_x) * 4;
        for (int i = 0; i < area.width; i++, source += 4) {
            uint32_t colour = (uint32_t)source[0] << 16 | (uint32_t)source[1] << 8 | source[2];
            uint32_t opacity = source[3];
            if (!enabled) {
                uint32_t grey = (source[0] * 3u + source[1] * 6u + source[2]) / 10;
                colour = grey << 16 | grey << 8 | grey;
                opacity = opacity * 2 / 5;
            }
            if (opacity > 0)
                pixels[i] = mix(pixels[i], colour, opacity, 16) |
                            mix(pixels[i], colour, opacity, 8) | mix(pixels[i], colour, opacity, 0);
        }
    }
}

/* --- Text ------------------------------------------------------------------ */

/* Draw one row of a character, whose leftmost pixel is the highest of 16 bits. */
static void draw_bits(int x, int y, uint16_t bits, uint32_t colour)
{
    x += origin_x;
    y += origin_y;
    if (!bits || y < limits.y || y >= limits.y + limits.height)
        return;
    for (; bits; bits = (uint16_t)(bits << 1), x++) {
        if (bits & 0x8000 && x >= limits.x && x < limits.x + limits.width)
            *pixels_at(x, y) = colour;
    }
}

/* Get the next character of a text and move on. */
static const struct glyph *next_glyph(const struct font *font, const char **text)
{
    uint32_t c = utf8_next(text);
    if (c >= 0x20 && c <= 0x7E)
        return &font->glyphs[c - 0x20];
    if (c >= 0xA0 && c <= 0xFF)
        return &font->glyphs[c - 0xA0 + 95];
    return &font->glyphs[191];
}

int text_width(const struct font *font, const char *text, size_t length)
{
    int width = 0;
    for (const char *end = text + length; text < end;)
        width += next_glyph(font, &text)->width;
    return width;
}

void draw_text(const struct font *font, int x, int y, const char *text, size_t length,
               uint32_t colour)
{
    for (const char *end = text + length; text < end;) {
        const struct glyph *glyph = next_glyph(font, &text);
        for (int row = 0; row < TEXT_HEIGHT; row++)
            draw_bits(x, y + row, glyph->rows[row], colour);
        x += glyph->width;
    }
}

/* How many bytes of a text fit into a width. */
static size_t fitting_length(const struct font *font, const char *text, int width)
{
    const char *next = text;
    while (*next) {
        const char *end = next;
        width -= next_glyph(font, &end)->width;
        if (width < 0)
            break;
        next = end;
    }
    return (size_t)(next - text);
}

void shorten_text(const struct font *font, const char *text, int width, char *result, size_t size)
{
    size_t length = strlen(text);
    bool fits = text_width(font, text, length) <= width;
    if (!fits)
        length = fitting_length(font, text, width - text_width(font, "...", 3));
    snprintf(result, size, "%.*s%s", (int)length, text, fits ? "" : "...");
}

size_t line_length(const struct font *font, const char *text, int width)
{
    size_t length = 0;
    while (text[length] && text[length] != '\n')
        length++;
    size_t fitting = fitting_length(font, text, width);
    if (fitting >= length)
        return length;
    for (size_t i = fitting; i > 0; i--) {
        if (text[i] == ' ')
            return i;
    }
    return fitting > 0 ? fitting : 1;
}

void draw_character(int x, int y, char c, uint32_t colour, uint32_t background)
{
    fill(x, y, FONT_WIDTH, FONT_HEIGHT, background);
    if (c == ' ')
        return;
    const uint8_t *glyph = font_glyph(c);
    for (int row = 0; row < FONT_HEIGHT; row++)
        draw_bits(x, y + row, (uint16_t)(glyph[row] << 8), colour);
}
