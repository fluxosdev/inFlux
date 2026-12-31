#include "drivers/keys.h"

#include <stddef.h>

#include "drivers/input.h"
#include "lib/string.h"

#define SCANCODE_CTRL        0x1D
#define SCANCODE_LEFT_SHIFT  0x2A
#define SCANCODE_RIGHT_SHIFT 0x36
#define SCANCODE_CAPS_LOCK   0x3A

static const char plain_keys[128] = {
    [0x01] = '\e', '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b',
    [0x0F] = '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',
    [0x1E] = 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
    [0x2B] = '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/',
    [0x37] = '*', [0x39] = ' ',
    [0x47] = '7', '8', '9', '-', '4', '5', '6', '+', '1', '2', '3', '0', '.',
    [0x56] = '\\',
};

static const char shifted_keys[128] = {
    [0x01] = '\e', '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b',
    [0x0F] = '\t', 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n',
    [0x1E] = 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~',
    [0x2B] = '|', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?',
    [0x37] = '*', [0x39] = ' ',
    [0x47] = '7', '8', '9', '-', '4', '5', '6', '+', '1', '2', '3', '0', '.',
    [0x56] = '|',
};

static const char *const extended_keys[128] = {
    [0x1C] = "\n",     /* keypad Enter */
    [0x35] = "/",      /* keypad / */
    [0x47] = "\e[H",   /* Home */
    [0x48] = "\e[A",   /* Up */
    [0x49] = "\e[5~",  /* Page Up */
    [0x4B] = "\e[D",   /* Left */
    [0x4D] = "\e[C",   /* Right */
    [0x4F] = "\e[F",   /* End */
    [0x50] = "\e[B",   /* Down */
    [0x51] = "\e[6~",  /* Page Down */
    [0x52] = "\e[2~",  /* Insert */
    [0x53] = "\e[3~",  /* Delete */
};

static void handle_extended_key(struct keys *keys, uint8_t key, bool pressed)
{
    if (key == SCANCODE_CTRL)
        keys->right_ctrl = pressed;
    if (!pressed || !extended_keys[key])
        return;
    char text[8];
    size_t length = strlen(extended_keys[key]);
    memcpy(text, extended_keys[key], length);
    int modifiers = (keys->left_shift || keys->right_shift ? 1 : 0) +
                    (keys->left_ctrl || keys->right_ctrl ? 4 : 0);
    if (modifiers && text[0] == '\e') { /* put them before the last character */
        char last = text[--length];
        if (last != '~')
            text[length++] = '1';
        text[length++] = ';';
        text[length++] = (char)('1' + modifiers);
        text[length++] = last;
    }
    input_typed(text, length);
}

static void handle_key(struct keys *keys, uint8_t key, bool pressed)
{
    switch (key) {
    case SCANCODE_LEFT_SHIFT:
        keys->left_shift = pressed;
        return;
    case SCANCODE_RIGHT_SHIFT:
        keys->right_shift = pressed;
        return;
    case SCANCODE_CTRL:
        keys->left_ctrl = pressed;
        return;
    case SCANCODE_CAPS_LOCK:
        if (pressed && !keys->caps_lock_held) /* a held key repeats */
            keys->caps_lock = !keys->caps_lock;
        keys->caps_lock_held = pressed;
        return;
    }
    if (!pressed)
        return;

    char plain = plain_keys[key];
    if (!plain)
        return;
    bool shift = keys->left_shift || keys->right_shift;
    if (plain >= 'a' && plain <= 'z' && keys->caps_lock)
        shift = !shift;
    char c = shift ? shifted_keys[key] : plain;
    /* Ctrl clears the upper bits of @, A-Z, [, \, ], ^ and _, in either case. */
    if ((keys->left_ctrl || keys->right_ctrl) && c >= '@' && c <= '~')
        c &= 0x1F;
    input_typed(&c, 1);
}

void keys_handle(struct keys *keys, uint8_t scancode, bool extended, bool pressed)
{
    if (scancode >= sizeof(plain_keys))
        return;
    if (extended)
        handle_extended_key(keys, scancode, pressed);
    else
        handle_key(keys, scancode, pressed);
}
