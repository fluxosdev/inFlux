#pragma once

#include <stdint.h>

/*
 * The screen, for a program that draws on all of it. While it has the display open, the kernel does
 * not show its own text there, and whatever is typed or done with the mouse becomes an event for
 * this program. The pointer starts in the middle. If the program changes the resolution, that lasts
 * until it closes the display.
 *
 * Other programs can have windows there too. They get a file with SYS_DESKTOP_CONNECT, and the
 * program with the display another one with SYS_DESKTOP_ACCEPT. What is written to one of them is
 * read from the other, as whole messages of up to MAX_TRANSFER bytes. The kernel does not care what
 * they mean. The side of the display never waits when reading or writing, but gets -EAGAIN.
 */

struct display_info {
    int width, height; /* in pixels */
};

/* For SYS_DISPLAY_MODE: a resolution that the screen can have. */
struct display_mode {
    int width, height;
};

/* For SYS_DISPLAY_STATUS. Like the one above, it can be used by every program. */
struct display_status {
    struct display_mode now;
    struct display_mode first; /* what the boot loader has chosen */
    struct display_mode best;  /* the one that the monitor is made for, or 0 if it does not tell */
    int can_change;            /* SYS_DISPLAY_RESIZE works with this graphics card */
    char monitor[16];          /* its name, or empty */
};

/* A part of the screen. */
struct display_area {
    int x, y, width, height;
};

enum event_type {
    EVENT_KEY,
    EVENT_POINTER,
};

#define EVENT_TEXT_SIZE 8

#define BUTTON_LEFT   1
#define BUTTON_RIGHT  2
#define BUTTON_MIDDLE 4

struct event {
    enum event_type type;
    uint64_t time; /* in milliseconds since boot */

    /* EVENT_KEY: what a key gives in the raw mode of a console, all in one piece. */
    int length;
    char text[EVENT_TEXT_SIZE];

    /* EVENT_POINTER: the state after the mouse has been moved or a button pressed or released. */
    int x, y;
    unsigned buttons; /* those that are held down */
    int wheel;        /* how many steps the wheel has been turned towards the user */
};
