#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/display.h"

struct file;

/*
 * The screen as a device, for the program that draws the desktop; see abi/display.h. Only one can
 * have it open at a time.
 */

/* Returns 0, -ENODEV if there is no screen, -EBUSY if somebody has it, or another error. */
int display_open(struct file **result);

/* Whether an open file is the display. */
bool display_is(const struct file *file);

/* Wait for the next event until timer_ticks() reaches `tick`. Returns 1, 0 if there is none, or
 * -EINTR if the process is being killed. */
int display_get_event(struct event *event, uint64_t tick);

/* The rest can be called by interrupt handlers. */

/* A key has been pressed. Returns false if nobody has the display open. */
bool display_typed(const char *text, size_t length);

/* The mouse has been moved to a position on the screen, or its buttons or wheel used. */
void display_pointer(int x, int y, unsigned buttons, int wheel);

/* A terminal has changed. `id` is its file descriptor in the program that has the display. */
void display_terminal_changed(int id);
