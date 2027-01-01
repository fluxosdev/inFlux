#pragma once

#include <influx.h>

/* Small text files in which settings are kept. Each line is one of them, such as volume=75. */

#define PREFERENCES_SIZE (PATH_MAX + 256)

/* Read such a file. The text is empty if there is none. */
void load_preferences(const char *path, char text[PREFERENCES_SIZE]);

/* Get a number up to `max`. If it is missing or makes no sense, the value stays as it is. */
void take_preference(const char *text, const char *name, uint32_t max, uint32_t *value);

/* The same for a colour, which consists of six hexadecimal digits, and for a resolution, such as
 * 1280x800. */
void take_preferred_colour(const char *text, const char *name, uint32_t *colour);
void take_preferred_mode(const char *text, const char *name, struct display_mode *mode);

/* The same for the path of a file, which starts with a slash. */
void take_preferred_path(const char *text, const char *name, char path[PATH_MAX]);

/* Read a resolution, which ends at the first character that is not a part of it. Returns where that
 * is, or NULL if it is none. */
const char *read_mode(const char *text, struct display_mode *mode);

/* Write such a file. Returns 0 or an error. */
int save_preferences(const char *path, const char *text);
