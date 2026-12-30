#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Conversion between UTF-8, in which this system keeps all text, and the UTF-16 that some file
 * systems use for names. What is not valid turns into REPLACEMENT_CHARACTER.
 */

#define REPLACEMENT_CHARACTER 0xFFFD

/* Decode the character at *text, which is not at its end, and move on to the next one. */
uint32_t utf8_next(const char **text);

/* Convert a string. Returns the number of units, -EINVAL if it is not valid UTF-8, or
 * -ENAMETOOLONG if there would be more than `size`. */
int utf8_to_utf16(const char *text, uint16_t *units, size_t size);

/* Convert `count` units into a string. Returns false if it does not fit into `size` bytes. */
bool utf16_to_utf8(const uint16_t *units, size_t count, char *text, size_t size);

/* Whether two strings are the same if upper and lower case do not matter. That is known for the
 * Latin, Greek and Cyrillic alphabets. */
bool utf8_equal_ignoring_case(const char *a, const char *b);
