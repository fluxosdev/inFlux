#pragma once

/*
 * There is one console with the screen and the keyboard, and one for each terminal window of the
 * desktop, see terminal.h. A process belongs to the one that it has been started with as its input.
 *
 * Any process can print to the console, but only the process group in the foreground can read
 * from it. Others that try wait until it is their turn. In line mode, Ctrl-C kills the
 * foreground group.
 *
 * That group can pass the foreground on to another one, and later take it back, no matter who
 * has it by then. Nobody else can change it, or the mode. So a program in the background cannot
 * take the console away from the one that is being used.
 */

/* How reading from the console works. */
enum console_mode {
    /* A line at a time, which is echoed and can be corrected with Backspace and Ctrl-U.
     * Ctrl-D ends it without a newline, and in an empty line means the end of the input. */
    CONSOLE_LINE_MODE,
    /* Characters as they are typed, including Ctrl-C. Keys without one give an escape sequence,
     * such as "\e[A" for the up arrow. */
    CONSOLE_RAW_MODE,
};

struct console_info {
    int columns, rows;
    int cursor_column; /* counted from 0 */
    int foreground;    /* 1 if the calling process is in the foreground, and 0 if not */
};
