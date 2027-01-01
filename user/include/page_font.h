#pragma once

#include <influx.h>

/*
 * The fonts in /usr/share/fonts, for web pages and for text in SVG files. The README there says what
 * is in the files. Programs draw the letters themselves.
 */

enum family {
    FAMILY_SERIF,
    FAMILY_SANS,
    FAMILY_MONO,
    FAMILY_COUNT,
};

/* A character, as it is in the file. */
struct glyph_entry {
    uint32_t bits; /* where they are in the file */
    uint16_t code;
    int8_t x, top; /* where the picture starts, from the current position and the baseline */
    uint8_t width, height;
    uint8_t advance; /* how far it is to the next one */
    uint8_t unused;
};

/* A font in one size. */
struct page_font {
    int ascent, descent; /* in pixels above and below the baseline */
    int size;            /* of the letters, for which the height is not exactly the same */
    int scale;           /* 2 if every pixel is drawn as four, for sizes without a font */
    const uint8_t *file;
    const struct glyph_entry *glyphs;
    int count;
};

/* Read the font that is used if another one is missing. Returns 0 or an error. */
int fonts_check(void);

/* Get the font that is closest to a size in pixels. Returns NULL only if fonts_check() has an
 * error. */
const struct page_font *font_get(enum family family, bool bold, bool italic, int size);

/* Find a character. Returns NULL if the font does not have it. */
const struct glyph_entry *font_find_glyph(const struct page_font *font, uint32_t code);
/* What is close to a character that is in no font, or NULL. An empty text is for those that cannot
 * be seen. */
const char *font_replacement(uint32_t code);
