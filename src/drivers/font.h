#pragma once

#include <stdint.h>

#define FONT_WIDTH  8
#define FONT_HEIGHT 16

/* The rows of a character from top to bottom, with the leftmost pixel in the highest bit.
 * Characters outside of ASCII all look the same: an empty box. */
const uint8_t *font_glyph(char c);
