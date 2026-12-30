#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * Turns the keys of a keyboard into characters, with the US layout. They are what a terminal
 * would send: Ctrl+letter gives a control character, and keys without a character give an
 * escape sequence, such as "\e[A" for the up arrow.
 */
struct keys {
    void (*typed)(char c); /* is called for every character */
    bool left_shift, right_shift, left_ctrl, right_ctrl;
    bool caps_lock, caps_lock_held;
};

/* A key has been pressed or released, or repeats because it is held down. Keys are identified by
 * their scancode in set 1. The ones that the original PC lacked are `extended`. */
void keys_handle(struct keys *keys, uint8_t scancode, bool extended, bool pressed);
