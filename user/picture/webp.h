#pragma once

#include <picture_file.h>

/* What the parts of the reader of WebP files have in common. There are two ways in which a picture
 * can be in such a file, which have nothing to do with each other. */

/* --- vp8.c: as in videos, with some loss ------------------------------------- */

/* A picture with a brightness for each pixel, and two differences of colours for each four. */
struct vp8_picture {
    int width, height;
    int rows; /* so many are there, if the file ends too early */
    uint8_t *brightness, *blue, *red;
    int stride, colour_stride; /* from one row to the next */
    void *memory;
};

/* Returns NULL, or what is wrong. The memory has to be freed in both cases. */
const char *vp8_decode(const uint8_t *data, size_t length, struct vp8_picture *picture,
                       bool *lacks_memory);
/* Get the colours of a row, all of which are opaque. */
void vp8_row(const struct vp8_picture *picture, int y, uint32_t *row);

/* vp8_tables.c */
extern const uint8_t vp8_average_factors[128];
extern const uint16_t vp8_detail_factors[128];
extern const uint8_t vp8_mode_chances[10][10][9];
extern const uint8_t vp8_usual_chances[4][8][3][11];
extern const uint8_t vp8_change_chances[4][8][3][11];

/* --- vp8l.c: without any loss --------------------------------------------------- */

/* Read the size. Returns false if it is not such a picture. */
bool vp8l_size(const uint8_t *data, size_t length, int *width, int *height);
/* Read the pixels, whose parts are not multiplied by the opacity. With `has_header`, it starts with
 * the size. Returns how many rows are there. */
int vp8l_decode(const uint8_t *data, size_t length, bool has_header, int width, int height,
                uint32_t *pixels);
