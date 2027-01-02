#include <gui.h>

#include "drivers/font.h"
#include "lib/unicode.h"

/* --- Areas ----------------------------------------------------------------- */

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

static int64_t size_of(struct area area)
{
    return (int64_t)area.width * area.height;
}

void areas_add(struct area_list *list, struct area area)
{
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

/* --- Shapes ---------------------------------------------------------------- */

static uint32_t *picture; /* what is drawn on, row by row */
static int picture_width, picture_height;
static int scale = 1; /* how many pixels there are for 1 in the coordinates, in both directions */
static struct area limits; /* in the picture, and always within it */
static int origin_x, origin_y;
static int part_x, part_y; /* where the picture starts in the coordinates of draw_within() */

/* This takes pixels, and everything else coordinates, unless it says so. */
static uint32_t *pixels_at(int x, int y)
{
    return picture + (size_t)y * (size_t)(picture_width * scale) + x;
}

static struct area to_pixels(struct area area)
{
    return (struct area){ area.x * scale, area.y * scale, area.width * scale,
                          area.height * scale };
}

/* The pixels of an area, as far as they can be drawn on. */
static struct area visible_pixels(int x, int y, int width, int height)
{
    return to_pixels(area_intersect(limits, (struct area){ x + origin_x, y + origin_y, width,
                                                           height }));
}

void draw_on(uint32_t *pixels, int width, int height)
{
    draw_on_scaled(pixels, width, height, 1);
}

void draw_on_scaled(uint32_t *pixels, int width, int height, int pixel_scale)
{
    draw_on_part(pixels, (struct area){ 0, 0, width, height }, pixel_scale);
}

void draw_on_part(uint32_t *pixels, struct area part, int pixel_scale)
{
    scale = pixel_scale;
    picture = pixels;
    picture_width = part.width;
    picture_height = part.height;
    part_x = part.x;
    part_y = part.y;
    draw_within(part, part.x, part.y);
}

void draw_within(struct area area, int x, int y)
{
    area.x -= part_x;
    area.y -= part_y;
    limits = area_intersect(area, (struct area){ 0, 0, picture_width, picture_height });
    origin_x = x - part_x;
    origin_y = y - part_y;
}

void draw_moved(int x, int y)
{
    origin_x += x;
    origin_y += y;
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

void set_drawn_area(struct area area)
{
    limits = (struct area){ area.x + origin_x, area.y + origin_y, area.width, area.height };
}

uint32_t *drawn_pixels(int x, int y)
{
    return pixels_at((x + origin_x) * scale, (y + origin_y) * scale);
}

int drawn_scale(void)
{
    return scale;
}

int drawn_stride(void)
{
    return picture_width * scale;
}

void fill(int x, int y, int width, int height, uint32_t colour)
{
    struct area area = visible_pixels(x, y, width, height);
    for (int row = area.y; row < area.y + area.height; row++) {
        uint32_t *pixels = pixels_at(area.x, row);
        for (int i = 0; i < area.width; i++)
            pixels[i] = colour;
    }
}

void fill_dotted(int x, int y, int width, int height, uint32_t colour, uint32_t other)
{
    struct area area = visible_pixels(x, y, width, height);
    for (int row = area.y; row < area.y + area.height; row++) {
        uint32_t *pixels = pixels_at(area.x, row);
        for (int i = 0; i < area.width; i++)
            pixels[i] = ((area.x + i) / scale - origin_x + row / scale - origin_y) & 1 ? colour : other;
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
    struct area area = visible_pixels(x, y, size, size);
    for (int row = area.y; row < area.y + area.height; row++) {
        uint32_t *pixels = pixels_at(area.x, row);
        const uint8_t *start = image + ((row / scale - y - origin_y) * size + area.x / scale - x -
                                        origin_x) * 4;
        for (int i = 0; i < area.width; i++) {
            const uint8_t *source = start + i / scale * 4;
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

void fill_blended(int x, int y, int width, int height, uint32_t colour)
{
    uint32_t opacity = colour >> 24;
    if (opacity == 0xFF) {
        fill(x, y, width, height, colour & 0xFFFFFF);
        return;
    }
    struct area area = visible_pixels(x, y, width, height);
    for (int row = area.y; row < area.y + area.height; row++) {
        uint32_t *pixels = pixels_at(area.x, row);
        for (int i = 0; i < area.width; i++)
            pixels[i] = mix(pixels[i], colour, opacity, 16) | mix(pixels[i], colour, opacity, 8) |
                        mix(pixels[i], colour, opacity, 0);
    }
}

/* Between two colours, where `part` of 256 is of the second one. Two of the four parts of a colour
 * can be done at once. */
static uint32_t between(uint32_t a, uint32_t b, uint32_t part)
{
    uint32_t low = ((a & 0xFF00FF) * (256 - part) + (b & 0xFF00FF) * part) >> 8 & 0xFF00FF;
    uint32_t high = (a >> 8 & 0xFF00FF) * (256 - part) + (b >> 8 & 0xFF00FF) * part;
    return low | (high & 0xFF00FF00);
}

static uint32_t put_on(uint32_t below, uint32_t colour)
{
    uint32_t left = 256 - (colour >> 24) - (colour >> 31);
    return (colour & 0xFFFFFF) + ((((below & 0xFF00FF) * left) >> 8 & 0xFF00FF) |
                                  (((below & 0xFF00) * left) >> 8 & 0xFF00));
}

/* Where the middle of a pixel is in the picture, in 1/65536 of its pixels. */
static int64_t source_of(int at, int size, int shown)
{
    int64_t position = ((2 * (int64_t)at + 1) * size << 16) / (2 * (int64_t)shown) - 0x8000;
    int64_t last = (int64_t)(size - 1) << 16;
    return position < 0 ? 0 : position > last ? last : position;
}

void draw_picture(const uint32_t *pixels, int width, int height, struct area area, bool is_opaque)
{
    area.x += origin_x;
    area.y += origin_y;
    struct area drawn = to_pixels(area_intersect(limits, area));
    area = to_pixels(area);
    bool is_same = area.width == width && area.height == height;
    for (int row = drawn.y; row < drawn.y + drawn.height; row++) {
        uint32_t *target = pixels_at(drawn.x, row);
        if (is_same) {
            const uint32_t *source = pixels + (size_t)(row - area.y) * (size_t)width +
                                     (drawn.x - area.x);
            for (int i = 0; i < drawn.width; i++)
                target[i] = is_opaque ? source[i] & 0xFFFFFF : put_on(target[i], source[i]);
            continue;
        }
        int64_t y = source_of(row - area.y, height, area.height);
        const uint32_t *above = pixels + (size_t)(y >> 16) * (size_t)width;
        const uint32_t *below = (y >> 16) + 1 < height ? above + width : above;
        uint32_t down = (uint32_t)(y >> 8 & 0xFF);
        /* The steps are a bit too small, so this never goes beyond the end. */
        int64_t first = ((2 * (int64_t)(drawn.x - area.x) + 1) * width << 16) /
                            (2 * (int64_t)area.width) - 0x8000;
        int64_t step = ((int64_t)width << 16) / area.width;
        for (int i = 0; i < drawn.width; i++) {
            int64_t x = first + i * step;
            x = x < 0 ? 0 : x;
            size_t left = (size_t)(x >> 16), right = left + 1 < (size_t)width ? left + 1 : left;
            uint32_t across = (uint32_t)(x >> 8 & 0xFF);
            uint32_t colour = between(between(above[left], above[right], across),
                                      between(below[left], below[right], across), down);
            target[i] = is_opaque ? colour & 0xFFFFFF : put_on(target[i], colour);
        }
    }
}

void draw_bitmap(int x, int y, const uint8_t *bits, int width, int height, int bit_scale,
                 uint32_t colour)
{
    int row_size = (width + 7) / 8, size = bit_scale * scale;
    struct area area = to_pixels(limits);
    x = (x + origin_x) * scale;
    y = (y + origin_y) * scale;
    int left = area.x, right = area.x + area.width;
    int top = area.y, bottom = area.y + area.height;
    if (x >= right || y >= bottom || x + width * size <= left || y + height * size <= top)
        return;
    for (int row = 0; row < height * size; row++) {
        if (y + row < top || y + row >= bottom)
            continue;
        const uint8_t *source = bits + row / size * row_size;
        for (int column = 0; column < width * size; column++) {
            int bit = column / size;
            if (source[bit >> 3] & 0x80 >> (bit & 7) && x + column >= left && x + column < right)
                *pixels_at(x + column, y + row) = colour;
        }
    }
}

void draw_pixels(const uint32_t *pixels, int width, int height)
{
    draw_scaled_pixels(pixels, width, height, 1);
}

void draw_scaled_pixels(const uint32_t *pixels, int width, int height, int pixel_scale)
{
    struct area area = visible_pixels(0, 0, width, height);
    for (int row = area.y; row < area.y + area.height; row++) {
        uint32_t *target = pixels_at(area.x, row);
        const uint32_t *source = pixels + (size_t)((row - origin_y * scale) * pixel_scale / scale) *
                                          (size_t)(width * pixel_scale);
        int first = area.x - origin_x * scale;
        if (pixel_scale == scale) {
            memcpy(target, source + first, (size_t)area.width * sizeof(*target));
            continue;
        }
        for (int i = 0; i < area.width; i++)
            target[i] = source[(first + i) * pixel_scale / scale];
    }
}

/* --- Text ------------------------------------------------------------------ */

/* Draw one row of a character, whose leftmost pixel is the highest of 16 bits. */
static void draw_bits(int x, int y, uint16_t bits, uint32_t colour)
{
    for (; bits; bits = (uint16_t)(bits << 1), x++) {
        if (bits & 0x8000)
            fill(x, y, 1, 1, colour);
    }
}

static uint32_t shade(uint32_t below, uint32_t colour, uint32_t part)
{
    uint32_t opacity = part * 17;
    return mix(below, colour, opacity, 16) | mix(below, colour, opacity, 8) |
           mix(below, colour, opacity, 0);
}

/* Draw a character from a font that has the size for the scale. This takes pixels. */
static void draw_letter(const struct letter *letter, const uint8_t *pixels, bool is_smooth, int x,
                        int y, uint32_t colour)
{
    struct area area = { x + letter->x, y + letter->top, letter->width, letter->height };
    struct area visible = area_intersect(to_pixels(limits), area);
    int row_size = is_smooth ? (letter->width + 1) / 2 : (letter->width + 7) / 8;
    for (int row = visible.y; row < visible.y + visible.height; row++) {
        const uint8_t *source = pixels + (row - area.y) * row_size;
        uint32_t *target = pixels_at(visible.x, row);
        for (int i = 0; i < visible.width; i++) {
            int column = visible.x - area.x + i;
            uint32_t part = is_smooth ? source[column / 2] >> (column % 2 ? 0 : 4) & 15
                          : source[column / 8] & 0x80 >> column % 8 ? 15 : 0;
            if (part > 0)
                target[i] = shade(target[i], colour, part);
        }
    }
}

static struct gui_style style = { .scale = 1, .selection = USUAL_SELECTION };

/* All of them are about equally bright. */
static const struct {
    uint32_t face, shade;
} tints[TINT_COUNT] = {
    [TINT_GREY] = { 0xC0C0C0, 0x808080 },
    [TINT_WARM] = { 0xC6C0B7, 0x868077 },
    [TINT_COOL] = { 0xBAC1C9, 0x7A8189 },
};

uint32_t colour_face = 0xC0C0C0, colour_shade = 0x808080, colour_selection = USUAL_SELECTION;

void set_gui_style(struct gui_style new_style)
{
    style = new_style;
    colour_face = tints[style.tint].face;
    colour_shade = tints[style.tint].shade;
    colour_selection = style.selection;
}

struct gui_style gui_style(void)
{
    return style;
}

/* Get the place of the next character of a text in a font and move on. */
static int next_glyph(const char **text)
{
    uint32_t c = utf8_next(text);
    if (c >= 0x20 && c <= 0x7E)
        return (int)c - 0x20;
    if (c >= 0xA0 && c <= 0xFF)
        return (int)c - 0xA0 + 95;
    return 191;
}

/* In pixels, if there are that many of them for 1 in the coordinates. */
static int glyph_width(const struct font *font, int glyph, int text_scale)
{
    const uint8_t *pixels;
    const struct letter *letter = find_letter(font, text_scale, style.is_smooth, glyph, &pixels);
    if (letter)
        return letter->advance;
    return (style.is_smooth ? font->smooth[glyph].width : font->crisp[glyph].width) * text_scale;
}

int text_width(const struct font *font, const char *text, size_t length)
{
    int width = 0;
    for (const char *end = text + length; text < end;)
        width += glyph_width(font, next_glyph(&text), style.scale);
    return (width + style.scale - 1) / style.scale;
}

/* Draw a character of the usual size. This takes pixels. */
static void draw_small(const struct font *font, int glyph, int x, int y, uint32_t colour)
{
    struct area visible = area_intersect(to_pixels(limits), (struct area){
        x - scale, y, 16 * scale, TEXT_HEIGHT * scale });
    for (int i = visible.y; i < visible.y + visible.height; i++) {
        int row = (i - y) / scale;
        uint32_t *target = pixels_at(0, i);
        for (int j = visible.x; j < visible.x + visible.width; j++) {
            int column = (j - x + scale) / scale;
            uint32_t part = style.is_smooth
                          ? (uint32_t)(font->smooth[glyph].rows[row] >> (60 - 4 * column) & 15)
                          : font->crisp[glyph].rows[row] & 0x8000 >> column ? 15 : 0;
            if (part > 0)
                target[j] = shade(target[j], colour, part);
        }
    }
}

void draw_text(const struct font *font, int x, int y, const char *text, size_t length,
               uint32_t colour)
{
    x = (x + origin_x) * scale;
    y = (y + origin_y) * scale;
    for (const char *end = text + length; text < end;) {
        int glyph = next_glyph(&text);
        const uint8_t *pixels;
        const struct letter *letter = find_letter(font, scale, style.is_smooth, glyph, &pixels);
        if (letter)
            draw_letter(letter, pixels, style.is_smooth, x, y, colour);
        else
            draw_small(font, glyph, x, y, colour);
        x += glyph_width(font, glyph, scale);
    }
}

/* How many bytes of a text fit into a width. */
static size_t fitting_length(const struct font *font, const char *text, int width)
{
    const char *next = text;
    width *= style.scale;
    while (*next) {
        const char *end = next;
        width -= glyph_width(font, next_glyph(&end), style.scale);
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
