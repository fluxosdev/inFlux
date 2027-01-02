#include "desktop.h"

/*
 * The clock: a tile like those of the dock, in the bottom right corner and above all windows. It
 * shows the time of day in the digits of a digital clock, and the date below.
 */

#define TILE_WIDTH 80 /* enough for the date */

#define DISPLAY_X      7
#define DISPLAY_Y      7
#define DISPLAY_WIDTH  (TILE_WIDTH - 2 * DISPLAY_X)
#define DISPLAY_HEIGHT 30
#define DATE_Y         42

#define COLOUR_DISPLAY 0x000000
#define COLOUR_DIGIT   0x33FF66

#define DIGIT_WIDTH  10
#define DIGIT_HEIGHT 18
#define STROKE       2
#define SPACE        3 /* between digits, and around the colon */

static struct date_time shown;
static struct screen_layer layer;

struct area clock_area(void)
{
    return (struct area){ screen_width - TILE_WIDTH, screen_height - DOCK_HEIGHT, TILE_WIDTH,
                          DOCK_HEIGHT };
}

void clock_update(void)
{
    struct date_time now;
    if (current_time(&now) < 0)
        return;
    if (now.minute == shown.minute && now.hour == shown.hour && now.day == shown.day &&
        now.month == shown.month && now.year == shown.year)
        return; /* the seconds are not shown */
    shown = now;
    layer_changed(&layer, clock_area(), clock_area());
}

/* Seven strokes, as in a display with liquid crystals. */
static void draw_digit(int x, int y, unsigned digit)
{
    enum { TOP = 1, TOP_RIGHT = 2, BOTTOM_RIGHT = 4, BOTTOM = 8, BOTTOM_LEFT = 16,
           TOP_LEFT = 32, MIDDLE = 64 };
    static const uint8_t strokes[10] = { 0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F,
                                         0x6F };
    unsigned lit = strokes[digit % 10];
    int half = (DIGIT_HEIGHT + STROKE) / 2; /* both halves share the stroke in the middle */
    int right = x + DIGIT_WIDTH - STROKE, middle = y + half - STROKE;
    if (lit & TOP)
        fill(x, y, DIGIT_WIDTH, STROKE, COLOUR_DIGIT);
    if (lit & MIDDLE)
        fill(x, middle, DIGIT_WIDTH, STROKE, COLOUR_DIGIT);
    if (lit & BOTTOM)
        fill(x, y + DIGIT_HEIGHT - STROKE, DIGIT_WIDTH, STROKE, COLOUR_DIGIT);
    if (lit & TOP_LEFT)
        fill(x, y, STROKE, half, COLOUR_DIGIT);
    if (lit & TOP_RIGHT)
        fill(right, y, STROKE, half, COLOUR_DIGIT);
    if (lit & BOTTOM_LEFT)
        fill(x, middle, STROKE, half, COLOUR_DIGIT);
    if (lit & BOTTOM_RIGHT)
        fill(right, middle, STROKE, half, COLOUR_DIGIT);
}

void clock_draw(struct area area)
{
    struct area tile = clock_area(), visible = area_intersect(area, tile);
    if (visible.width == 0)
        return;
    draw_within(visible, tile.x, tile.y);
    draw_tile(tile.width, tile.height, false);

    fill(DISPLAY_X, DISPLAY_Y, DISPLAY_WIDTH, DISPLAY_HEIGHT, COLOUR_DISPLAY);
    draw_sunken(DISPLAY_X - 1, DISPLAY_Y - 1, DISPLAY_WIDTH + 2, DISPLAY_HEIGHT + 2);
    const unsigned digits[4] = { shown.hour / 10, shown.hour, shown.minute / 10, shown.minute };
    int width = 4 * DIGIT_WIDTH + STROKE + 4 * SPACE;
    int x = (TILE_WIDTH - width) / 2, y = DISPLAY_Y + (DISPLAY_HEIGHT - DIGIT_HEIGHT) / 2;
    for (int i = 0; i < 4; i++) {
        draw_digit(x, y, digits[i]);
        x += DIGIT_WIDTH + SPACE;
        if (i == 1) { /* the colon */
            fill(x, y + 4, STROKE, STROKE, COLOUR_DIGIT);
            fill(x, y + DIGIT_HEIGHT - 4 - STROKE, STROKE, STROKE, COLOUR_DIGIT);
            x += STROKE + SPACE;
        }
    }

    char date[32];
    snprintf(date, sizeof(date), "%u%u/%u%u/%u", shown.day / 10, shown.day % 10,
             shown.month / 10, shown.month % 10, shown.year);
    size_t length = strlen(date);
    draw_text(&font_regular, (TILE_WIDTH - text_width(&font_regular, date, length)) / 2, DATE_Y,
              date, length, COLOUR_TEXT);
}

static void draw_layer(const void *unused, struct area area)
{
    (void)unused;
    clock_draw(area);
}

void clock_show(void)
{
    layer_show(&layer, clock_area(), draw_layer, NULL);
}
