#pragma once

#include <stdbool.h>

#include "abi/console.h"

struct file;

/* The console: the keyboard as input, the terminal and the serial port as output. As a file
 * it is a device that any number of processes can share. */

/* Open the console for reading and writing. Returns 0 or a negated error number. */
int console_open(struct file **result);

/* Whether an open file is the console. */
bool console_is(const struct file *file);

/* Take a typed character. Called by the interrupt handlers of keyboards. */
void console_input(char c);

/* These two are for the running process. The second returns 0, or -EPERM if the process is not in
 * the foreground. */
void console_get_info(struct console_info *info);
int console_set_mode(enum console_mode mode);

/* Put a process group in the foreground. `by` is the group that wants it, or 0 for the kernel,
 * which always can. Returns 0, or -EPERM if `by` neither is in the foreground nor has passed it
 * on. */
int console_set_foreground(int by, int group, enum console_mode mode);
