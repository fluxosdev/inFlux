#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct boot_info;

/*
 * The screen, which is the framebuffer that the bootloader has set up. It shows a text terminal
 * for the output of the kernel, see terminal.h, unless a program has taken it to draw on it.
 *
 * Without a framebuffer the terminal still keeps track of what is written, but shows nothing.
 */
void screen_init(const struct boot_info *boot);

/* From now on, draw in the background, so that writing takes little time even if a lot of
 * the screen changes. Needs the scheduler. */
void screen_start(void);

/* From now on, show the text again, whoever has taken the screen, and draw immediately and
 * without locking: nothing else will run any more. */
void screen_enter_panic(void);

void screen_write(const char *text, size_t length);

struct screen_info {
    unsigned columns, rows;
    unsigned cursor_column; /* counted from 0 */
};

struct screen_info screen_get_info(void);

/* The size in pixels, or 0 if there is no screen. */
unsigned screen_width(void);
unsigned screen_height(void);

/* Where in physical memory the picture is, whatever its format. The size in bytes is 0 if there is
 * none. */
void screen_find_memory(uint64_t *address, uint64_t *size);

/* Stop showing the text, or show it again. */
void screen_take(void);
void screen_give_back(void);

/* Draw a part of a row, while the screen is taken. The colours are 0xRRGGBB, and it has to be
 * within the screen. */
void screen_draw(unsigned x, unsigned y, const uint32_t *colours, unsigned count);
