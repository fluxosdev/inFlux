#pragma once

#include <gui.h>

/*
 * The settings. There is one window, with a list on the left and a page for each subject, which has
 * a file of its own. The coordinates of a page start at its top left corner.
 */

#define PAGE_WIDTH    420
#define MARGIN        10
#define LINE_HEIGHT   18
#define BUTTON_WIDTH  84
#define BUTTON_HEIGHT 26

struct page {
    const char *name; /* for the command line */
    const char *title;
    enum icon_name icon;
    void (*start)(void);  /* before anything else, and before there is a window */
    int (*height)(void);  /* which cannot change later */
    void (*update)(void); /* when the page appears, and then once a second */
    void (*draw)(void);
    void (*key)(const struct key *key);
    /* Once a button has been pressed on a page, it gets everything until the release. */
    void (*pointer)(const struct pointer *pointer);
    void (*leave)(void); /* the page disappears, maybe with the window; can be left out */
};

extern const struct page display_page, network_page, sound_page;

/* --- display.c ------------------------------------------------------------- */

/* The computer has been started with a resolution that was to be tried. Take that back, and ask
 * whether to keep it, without opening the window. */
void finish_trial(void);

/* --- chooser.c ------------------------------------------------------------- */

/* Open a window to choose a picture for a screen with this size, starting in the folder of `path`.
 * The function is called unless the user cancels that. */
void choose_wallpaper(const char *path, struct display_mode mode,
                      void (*chosen)(const char *path));

/* --- main.c ---------------------------------------------------------------- */

/* For dialogs and tasks, or NULL if the window is not there any more. */
struct window *settings_window(void);

/* Call `ready` when there is something to read from a file. There can only be one. With -1, this
 * ends. */
void watch_file(int file, void (*ready)(void));

/* The page has to be drawn again. */
void page_changed(void);

/* Whether inFlux runs from a disk, and not from the CD, so that files are still there later. */
bool is_installed(void);

/* Tell the user that something did not work, and why. */
void complain_about(const char *what, int error);

/* A text that is shortened if it takes more than `width` pixels. */
void draw_line(const struct font *font, int x, int y, const char *text, int width,
               uint32_t colour);

/* A text on up to `lines` lines, over the whole width of the page except for the margins. */
void draw_note(int y, const char *text, int width, int lines);

/* A white field at the top of the page with a large icon. */
void draw_header(int height, enum icon_name icon, bool enabled);

#define HEADER_TEXT_X     56
#define MIN_HEADER_HEIGHT 52

/* Some buttons, which are numbered from 0. */
struct buttons {
    int count;
    struct area (*area)(int button);
    void (*clicked)(int button);
    int used, pressed; /* on which the mouse button went down, and whether it is there, or -1 */
};

/* Let them react to the pointer. Returns whether it is about them. */
bool buttons_pointer(struct buttons *buttons, const struct pointer *pointer);
