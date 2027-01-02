#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/display.h"

struct boot_info;

/*
 * The screen, which is the framebuffer that the bootloader has set up. It shows a text terminal
 * for the output of the kernel, see terminal.h, unless a program has taken it to draw on it. Only
 * then can it have another resolution, if there is a driver for that.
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

/* What a graphics card needs to know to draw the picture itself. */
struct screen_picture {
    uint64_t address; /* in physical memory */
    uint64_t pitch;   /* bytes per row of pixels */
    unsigned width, height;
};

/* Returns false if there is none, or if its colours are not 0xRRGGBB. */
bool screen_get_picture(struct screen_picture *picture);

void screen_get_status(struct display_status *status);

/* The resolutions that the screen can have, from the smallest to the largest. Returns false if there
 * is none with this index. */
bool screen_get_mode(uint64_t index, struct display_mode *mode);

/* How a driver sets a resolution, where a row of the picture takes `pitch` bytes. It can be called
 * in a panic, so it must not wait for anything. Returns false if that does not work. */
typedef bool screen_set_mode(const struct display_mode *mode, uint64_t pitch);

/* A driver has found the graphics card that shows the picture, and can change its resolution. The
 * picture starts at the beginning of its memory, which has this size. */
void screen_add_driver(screen_set_mode *set_mode, uint64_t address, uint64_t size,
                       unsigned width_multiple);

/* Change the resolution to one of those above, for the program that has taken the screen. Returns 0, -EINVAL if it
 * is none of them, -ENOSYS if there is no driver, or -EIO if the card does not do it. */
int screen_resize(int64_t width, int64_t height);

/* Stop showing the text, or show it again, in the first resolution. */
void screen_take(void);
void screen_give_back(void);

/* Draw a part of a row, while the screen is taken. The colours are 0xRRGGBB. Nothing happens if it is
 * not within the screen, as somebody may just have changed the resolution. */
void screen_draw(unsigned x, unsigned y, const uint32_t *colours, unsigned count);
