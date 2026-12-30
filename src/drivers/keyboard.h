#pragma once

#include <stdbool.h>

/*
 * Set up the PS/2 keyboard, whose interrupt handler will call `on_typed` for every character
 * typed; see keys.h for what these are. Returns false if there is no keyboard.
 */
bool keyboard_init(void (*on_typed)(char c));
