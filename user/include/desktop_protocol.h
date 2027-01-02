#pragma once

#include "gui.h"

/*
 * What the desktop and the programs with windows tell each other, over the files described in
 * abi/display.h. Every message is one of these structures. Some of those to the desktop have more
 * data after it, whose length follows from that of the message. The programs choose the numbers of
 * their windows, starting with 1.
 */

enum message_type {
    /* From a program to the desktop */
    MESSAGE_OPEN,     /* followed by the title */
    MESSAGE_CLOSE,    /* the program has closed the window */
    MESSAGE_RAISE,
    MESSAGE_TITLE,    /* followed by the title */
    MESSAGE_IDENTITY, /* followed by the identity, see window_set_identity() */
    MESSAGE_MODIFIED,
    MESSAGE_DRAW,     /* followed by the colours of the area */
    MESSAGE_MENU,     /* followed by a structure for each item */

    /* These get an answer. */
    MESSAGE_SHOW,      /* followed by an identity */
    MESSAGE_CONFIGURE, /* followed by a struct display_preferences */

    /* From the desktop to a program */
    MESSAGE_HELLO, /* the first one */
    MESSAGE_SIZE,  /* the size is different now, or is known for the first time */
    MESSAGE_ACTIVE,
    MESSAGE_KEY,
    MESSAGE_POINTER,
    MESSAGE_CLOSING, /* the user wants to close the window, but the program decides */
    MESSAGE_CHOICE,  /* from the last menu */
    MESSAGE_ASKED,   /* somebody wants to see this part of the window */
    MESSAGE_ANSWER,
    MESSAGE_STYLE, /* how to draw is different now, so everything has to be drawn again */

    /* In both directions */
    MESSAGE_CLIPBOARD, /* it has changed */
};

struct message {
    enum message_type type;
    int window;
    union {
        struct {
            int owner; /* or 0 */
            int width, height;
            int is_resizable;
            int min_width, min_height, max_width, max_height, step_x, step_y;
        } open;
        struct {
            struct area area;
            int width, height; /* of the content that it is a part of */
            int scale;         /* how many pixels there are for 1 in these, in both directions */
            int is_last;       /* nothing is shown before that */
        } draw;
        struct {
            int x, y; /* in the window */
        } menu;
        struct {
            int width, height;
        } size;
        struct {
            int code;
            int shift, ctrl;
            int length;
            char text[EVENT_TEXT_SIZE];
        } key;
        struct pointer pointer;
        struct gui_style style;
        struct {
            int process;
            struct gui_style style;
        } hello;
        int choice;
        int part;   /* MESSAGE_SHOW, where it is negative if that does not matter, and MESSAGE_ASKED */
        int yes;    /* MESSAGE_MODIFIED and MESSAGE_ACTIVE */
        int answer; /* to MESSAGE_SHOW whether there is such a window, or else 0 or an error */
    };
};

struct message_item {
    char text[48];
    int icon;
    int is_disabled, is_separated;
};
