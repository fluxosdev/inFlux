#pragma once

#include <stddef.h>

struct boot_info;

/*
 * A text terminal on the framebuffer. Besides printable ASCII it understands \n (which
 * includes \r), \r, \b, \t and these escape sequences, all as in xterm:
 *
 *   \e[nA \e[nB \e[nC \e[nD   move the cursor up, down, right, left
 *   \e[y;xH                   move the cursor to a position, counted from 1
 *   \e[nJ \e[nK               erase in the screen or line: 0 after, 1 before, 2 all
 *   \e[...m                   0 reset, 1 bold, 7 inverse, 22 and 27 their opposites,
 *                             30-37 39 90-97 text and 40-47 49 100-107 background colour
 *
 * Without a framebuffer it keeps track of the same things, but shows nothing.
 */
void terminal_init(const struct boot_info *boot);

/* From now on, draw in the background, so that writing takes little time even if a lot of
 * the screen changes. Needs the scheduler. */
void terminal_start(void);

/* From now on, draw immediately and without locking: nothing else will run any more. */
void terminal_enter_panic(void);

void terminal_write(const char *text, size_t length);

struct terminal_info {
    unsigned columns, rows;
    unsigned cursor_column; /* counted from 0 */
};

struct terminal_info terminal_get_info(void);
