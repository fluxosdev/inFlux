#pragma once

#include <influx.h>

/*
 * Reading pictures from PNG, JPEG, GIF, WebP and SVG files. This can take a while, and the files can
 * be broken, so it is best done by a process of its own.
 */

/* Get memory from malloc(), but only if enough is left for all other programs. Returns NULL if not.
 * With `is_optional`, more has to be left, as it is for something that one can do without. */
void *memory_get(size_t size, bool is_optional);

/* Pictures that are larger are only kept with less detail. */
#define MAX_PIXELS (4 << 20)

/* A picture that has been read from a file. */
struct decoded {
    int width, height;
    int stored_width, stored_height, factor; /* what is kept of it, and how much smaller that is */
    bool is_opaque;
    bool is_drawing; /* it is made of shapes, and so can be had sharp in every size */
    bool lacks_size; /* only the proportions are known, and it is up to others how large it is */

    /* For one that moves. */
    int change_count;
    int rounds;          /* how often it is shown from the start to the end, or 0 for no limit */
    size_t changes_size; /* of all changes, in bytes */
};

/* The step from a frame of a picture that moves to the next one, which replaces the pixels in an
 * area. They follow in memory, and then the next change. The last one leads back to the start. */
struct change {
    int delay; /* in milliseconds, for which the frame before it is shown */
    int x, y, width, height;
};

/* Something that takes a picture row by row, and makes it smaller. */
struct sink {
    struct decoded picture;
    uint32_t *pixels;
    uint32_t *sums;  /* four for each pixel of a row that is being put together */
    int row;         /* the next one */
    int orientation; /* how to turn it at the end, as in EXIF: from 1 to 8, or 0 */
    bool lacks_memory;

    /* For one that moves, if that is wanted. */
    bool wants_changes;
    uint8_t *changes;
    size_t changes_room;
    uint32_t *first, *shown; /* the first frame, and the last one that has been kept */
    int frame_count, step;   /* only one out of `step` frames is kept */
    int delay;               /* since the last one that has been kept */
};

/* Read a file. `width` and `height` are how large it will be shown, or 0 if that is not known. With
 * `wants_changes`, `changes` is not NULL if it moves. Returns NULL, or what is wrong. If a file ends
 * too early, the rest is transparent. */
const char *picture_decode(const uint8_t *data, size_t length, int width, int height,
                           bool wants_changes, struct sink *sink);

/* For the kinds of files. The first one is called as soon as the size is known, and returns false
 * if there is not enough memory. The second one takes colours as in draw_picture() in gui.h. */
bool sink_start(struct sink *sink, int width, int height);
void sink_row(struct sink *sink, const uint32_t *row);
/* Instead of the rows, take a whole frame of a picture that can move, which is shown for so many
 * milliseconds. Returns false if no more of them are needed. */
bool sink_frame(struct sink *sink, const uint32_t *pixels, int delay);

/* Put a colour together, with the parts multiplied by the opacity. */
static inline uint32_t picture_colour(uint32_t red, uint32_t green, uint32_t blue,
                                      uint32_t opacity)
{
    if (opacity == 0xFF)
        return 0xFF000000 | red << 16 | green << 8 | blue;
    red = (red * opacity + 127) / 255;
    green = (green * opacity + 127) / 255;
    blue = (blue * opacity + 127) / 255;
    return opacity << 24 | red << 16 | green << 8 | blue;
}

/* Find a colour that has a name, such as "red". Upper and lower case do not matter. */
bool colour_named(const char *name, size_t length, uint32_t *colour);

const char *png_decode(const uint8_t *data, size_t length, struct sink *sink);
const char *jpeg_decode(const uint8_t *data, size_t length, struct sink *sink);
const char *gif_decode(const uint8_t *data, size_t length, struct sink *sink);
const char *webp_decode(const uint8_t *data, size_t length, struct sink *sink);
const char *svg_decode(const uint8_t *data, size_t length, struct sink *sink);
/* Whether it looks like an SVG file, which has no special bytes at the start. */
bool svg_is(const uint8_t *data, size_t length);
/* How large a drawing is, from the attributes `width`, `height` and `viewBox`, which can be NULL. */
void svg_natural_size(const char *width, const char *height, const char *box, int *pixels_across,
                      int *pixels_down, bool *lacks_size);
