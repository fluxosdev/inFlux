#pragma once

#include <stdbool.h>

/*
 * Set up the PS/2 keyboard, whose interrupt handler will call `on_typed` for every character
 * typed. They are what a terminal would send: Ctrl+letter gives a control character, and
 * keys without a character give an escape sequence, such as "\e[A" for the up arrow.
 * Returns false if there is no keyboard.
 */
bool keyboard_init(void (*on_typed)(char c));
