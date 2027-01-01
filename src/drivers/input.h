#pragma once

#include <stddef.h>

/*
 * What is done with keyboards and mice. It goes to the program that has the display open, such as
 * the desktop, or else to the main console, which has no use for a mouse. The drivers call these
 * functions, usually from an interrupt handler.
 */

/* A key has been pressed, or repeats. It can give several characters; see keys.h. */
void input_typed(const char *text, size_t length);

/* The buttons are a sum of BUTTON_LEFT and so on, and `wheel` counts its steps towards the user. */

/* A mouse has been moved by a distance in pixels. */
void input_mouse_moved(int x, int y, unsigned buttons, int wheel);

/* Put the pointer in the middle of the screen, where it is when the display is opened. */
void input_center_pointer(void);

/* The screen may have become smaller, so the pointer may have to move to its edge. */
void input_limit_pointer(void);

/* A device that knows its position, such as a tablet, has been moved there. The coordinates go up
 * to INPUT_POSITION_MAX at the right and at the bottom. */
#define INPUT_POSITION_MAX 0xFFFF
void input_mouse_placed(unsigned x, unsigned y, unsigned buttons, int wheel);
