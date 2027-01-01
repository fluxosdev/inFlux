#pragma once

#include <influx.h>

/*
 * Reading pictures from PNG and JPEG files. This can take a while, and the files can be broken, so
 * it is best done by a process of its own.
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
};

/* Something that takes a picture row by row, and makes it smaller. */
struct sink {
    struct decoded picture;
    uint32_t *pixels;
    uint32_t *sums;  /* four for each pixel of a row that is being put together */
    int row;         /* the next one */
    int orientation; /* how to turn it at the end, as in EXIF: from 1 to 8, or 0 */
    bool lacks_memory;
};

/* Read a PNG or JPEG file. `width` and `height` are how large it will be shown, or 0 if that is not
 * known. Returns NULL, or what is wrong. If a file ends too early, the rest is transparent. */
const char *picture_decode(const uint8_t *data, size_t length, int width, int height,
                           struct sink *sink);

/* For the two kinds of files. The first one is called as soon as the size is known, and returns
 * false if there is not enough memory. The second one takes colours as in draw_picture() in gui.h. */
bool sink_start(struct sink *sink, int width, int height);
void sink_row(struct sink *sink, const uint32_t *row);

const char *png_decode(const uint8_t *data, size_t length, struct sink *sink);
const char *jpeg_decode(const uint8_t *data, size_t length, struct sink *sink);
