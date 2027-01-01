#pragma once

#include <influx.h>

#define PAINT_MAX_SIDE 2048
#define PAINT_MAX_PIXELS (1 << 20)

struct image {
    int width, height;
    uint32_t *pixels;
};

/* The canvas is opaque RGB. Imported transparency is composited on white. */
const char *paint_read(const char *path, struct image *image, struct file_status *status,
                       bool *is_opaque_png);
int paint_write(const char *path, const struct image *image, const struct file_status *expected);
