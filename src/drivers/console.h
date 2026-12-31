#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "abi/console.h"
#include "abi/terminal.h"

struct file;
struct console;

/*
 * Consoles: a keyboard as input, and a terminal as output. As a file, one is a device that any
 * number of processes can share. The main console uses the screen and the serial port. The others
 * are shown in windows, and there the program that shows them has another file, for its side.
 */

/* The main console. */
struct console *console_main(void);

/* Open it for reading and writing. Returns 0 or a negated error number. */
int console_open(struct file **result);

/*
 * Create a console that is shown in a window, which `window` is for. What is written there counts
 * as typed, and when it is closed, all processes on the console are killed. It cannot be read, but
 * one can wait for it: it is ready when something has changed since console_start_reading().
 * Returns 0 or a negated error number.
 */
int console_create(int columns, int rows, struct file **window, struct file **console);

/* The console that an open file is, or NULL. The second one is for the side of the window. */
struct console *console_from_file(const struct file *file);
struct console *console_from_window(const struct file *file);

/* Processes remember which console they were started on, even if they do not have it open. */
void console_get(struct console *console);
void console_put(struct console *console);

/* Take typed characters. Can be called by interrupt handlers. */
void console_input(struct console *console, const char *text, size_t length);

/* Print a message of the kernel for the user of this console, who does not get to see the others
 * unless it is the main one. */
void console_notify(struct console *console, const char *text, size_t length);

/* These two are for the running process. The second returns 0, or -EPERM if the process is not in
 * the foreground. */
void console_get_info(struct console *console, struct console_info *info);
int console_set_mode(struct console *console, enum console_mode mode);

/* Put a process group in the foreground. `by` is the group that wants it, or 0 for the kernel,
 * which always can. Returns 0, or -EPERM if `by` neither is in the foreground nor has passed it
 * on. If nobody has had the foreground yet, anybody can take it. */
int console_set_foreground(struct console *console, int by, int group, enum console_mode mode);

/* Whether the window has been closed. */
bool console_is_closed(struct console *console);

/* For the side of the window. */

/* Change the size. Returns 0 or a negated error number. */
int console_resize(struct console *console, int columns, int rows);

/* From here on, changes count as new. */
void console_start_reading(struct console *console);

/* Get a line of the screen, or a negative one from the history, along with the state. The line
 * is empty if there is none with this number. `cells` has room for TERMINAL_MAX_COLUMNS. */
void console_read_screen(struct console *console, int row, struct terminal_cell *cells,
                         struct terminal_state *state);
