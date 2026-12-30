#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/terminal.h"

/*
 * The contents of a text terminal. Besides printable ASCII it understands \n (which
 * includes \r), \r, \b, \t and these escape sequences, all as in xterm:
 *
 *   \e[nA \e[nB \e[nC \e[nD   move the cursor up, down, right, left
 *   \e[y;xH                   move the cursor to a position, counted from 1
 *   \e[nJ \e[nK               erase in the screen or line: 0 after, 1 before, 2 all
 *   \e[...m                   0 reset, 1 bold, 7 inverse, 22 and 27 their opposites,
 *                             30-37 39 90-97 text and 40-47 49 100-107 background colour
 *
 * Whoever has one is responsible for locking, and for showing it.
 */

#define TERMINAL_MAX_PARAMETERS 8

struct terminal {
    unsigned columns, rows;
    unsigned cursor_row, cursor_column;

    /* A ring of lines. The screen starts with line `top`, and `history` lines before that are
     * what has been there earlier. This way scrolling does not have to move them. */
    struct terminal_cell *cells;
    unsigned lines; /* at least as many as there are rows */
    unsigned top, history;
    uint64_t scrolled; /* how many lines have left the screen so far */

    bool wrap_pending; /* the last column was written to; the next character wraps */
    uint8_t foreground, background;
    bool bold, inverse;

    /* The escape sequence that is being read. */
    enum {
        TERMINAL_TEXT,
        TERMINAL_AFTER_ESCAPE,
        TERMINAL_IN_SEQUENCE, /* after "\e[" */
    } state;
    unsigned parameters[TERMINAL_MAX_PARAMETERS], parameter_count;
    bool unknown_sequence;
};

/* Start with an empty screen. `cells` has room for `lines` lines of `columns` cells, and has to
 * stay there as long as the terminal is used. */
void terminal_init(struct terminal *terminal, struct terminal_cell *cells, unsigned columns,
                   unsigned rows, unsigned lines);

/* Change the size and move everything to other cells. Lines that become too long are cut off.
 * Those that no longer fit on the screen become part of the history, and they come back from
 * there if there is room again. */
void terminal_resize(struct terminal *terminal, struct terminal_cell *cells, unsigned columns,
                     unsigned rows, unsigned lines);

void terminal_write(struct terminal *terminal, const char *text, size_t length);

/* Go back to the default colours, and forget about an unfinished escape sequence. */
void terminal_reset(struct terminal *terminal);

/* The cells of a line, counted from the top of the screen; negative ones are in the history. */
const struct terminal_cell *terminal_line(const struct terminal *terminal, int row);
