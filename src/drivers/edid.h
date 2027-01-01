#pragma once

#include <stdint.h>

#include "abi/display.h"

/* What a monitor tells about itself, in a format that is called EDID. */

#define EDID_SIZE 128

struct edid {
    struct display_mode best; /* 0 if it is not known */
    char name[14];            /* only ASCII, or empty */
};

/* Everything stays empty if the data makes no sense, such as if it is all zero. */
void edid_read(const uint8_t data[EDID_SIZE], struct edid *result);
