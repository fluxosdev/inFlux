#pragma once

#include <stdint.h>

/*
 * Terminals that are shown in a window. SYS_TERMINAL_OPEN gives two files: one is a console, see
 * console.h, for the programs that run in the window. The other one is for the program that shows
 * the window: what it writes there counts as typed, and SYS_TERMINAL_READ tells it what the
 * window has to look like. With SYS_WAIT_FILES it can wait for that to change. When it closes that
 * file, all programs in the window are killed.
 */

#define TERMINAL_MAX_COLUMNS 240
#define TERMINAL_MAX_ROWS    100

/* One character. The colours are indices into the palette, which is that of xterm: black, red,
 * green, yellow, blue, magenta, cyan and white, and then the same ones brighter. */
struct terminal_cell {
    char character;
    uint8_t foreground, background;
};

#define TERMINAL_COLOURS 16
#define TERMINAL_PALETTE { \
    0x000000, 0xCD3131, 0x0DBC79, 0xE5E510, 0x2472C8, 0xBC3FBC, 0x11A8CD, 0xCCCCCC, \
    0x666666, 0xF14C4C, 0x23D18B, 0xF5F543, 0x3B8EEA, 0xD670D6, 0x29B8DB, 0xFFFFFF, \
}

struct terminal_state {
    int columns, rows;
    int cursor_column, cursor_row; /* on the screen, counted from 0 */
    int history;       /* how many lines that have left the screen at the top are still there */
    int in_use;        /* 1 while a program has the console open or runs on it, and 0 after that */
    uint64_t scrolled; /* how many lines have left the screen so far */
};
