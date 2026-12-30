#pragma once

#include <influx.h>

/*
 * The desktop: windows, a dock, menus, terminals and a file manager, all in one program. It keeps
 * a picture of the whole screen in memory. What has changed is drawn again there, from the bottom
 * to the top, and then copied to the screen.
 */

/* --- draw.c ---------------------------------------------------------------- */

#define COLOUR_DESKTOP   0x005555
#define COLOUR_FACE      0xC0C0C0 /* windows, buttons and menus */
#define COLOUR_LIGHT     0xFFFFFF /* their edges that face the light, at the top left */
#define COLOUR_SHADE     0x808080 /* the other edges */
#define COLOUR_OUTLINE   0x000000
#define COLOUR_TEXT      0x000000
#define COLOUR_PAPER     0xFFFFFF /* where there are contents */
#define COLOUR_SELECTION 0x005555 /* behind COLOUR_SELECTED */
#define COLOUR_SELECTED  0xFFFFFF

struct area {
    int x, y, width, height;
};

bool area_contains(struct area area, int x, int y);
struct area area_intersect(struct area a, struct area b);

extern int screen_width, screen_height;

/* The file for events; see display_event(). */
extern int display;

/* Take the screen. Returns 0 or an error. */
int draw_init(void);

/* Say that a part of the screen has to be drawn again. */
void draw_later(struct area area);

/* The same if the picture is still right, but something else has been drawn over it. */
void show_later(struct area area);

/* Do both. `draw` is called for each part. `cover` is called just before the picture is shown, to
 * draw something over it, and `uncover` has to undo that. */
void draw_now(void (*draw)(struct area area), void (*cover)(void), void (*uncover)(void));

/* Get the pixels of a part of the picture, which can be up to the edges of the screen or beyond, or
 * put them back there. */
void picture_save(struct area area, uint32_t *pixels);
void picture_restore(struct area area, const uint32_t *pixels);

/* What follows only has an effect within `area`, and coordinates are relative to x and y. */
void draw_within(struct area area, int x, int y);

/* Make that area smaller, in these coordinates, or get it. */
void draw_only(struct area area);
struct area drawn_area(void);

void fill(int x, int y, int width, int height, uint32_t colour);
void fill_dotted(int x, int y, int width, int height, uint32_t colour, uint32_t other);
void draw_outline(int x, int y, int width, int height, uint32_t colour);

/* The edges of a box, one pixel wide, which make it look as if it stood out, or the opposite. */
void draw_raised(int x, int y, int width, int height);
void draw_sunken(int x, int y, int width, int height);

/* A picture made of characters, with `rows` strings: 'X' is black, '.' white, '#' has the given
 * colour, and anything else leaves what is there. */
void draw_pattern(int x, int y, const char *const pattern[], int rows, uint32_t colour);

/* A square image with red, green, blue and opacity of every pixel, one byte each. Without `enabled`
 * it looks pale. */
void draw_image(const uint8_t *image, int size, int x, int y, bool enabled);

/* --- fonts.c, and text in draw.c ------------------------------------------- */

#define TEXT_HEIGHT 15 /* of the fonts below */

struct font {
    int ascent;
    struct glyph {
        uint8_t width;
        uint16_t rows[TEXT_HEIGHT];
    } glyphs[192];
};

extern const struct font font_regular, font_bold;

/* Text is UTF-8, and `length` is in bytes. */
int text_width(const struct font *font, const char *text, size_t length);
void draw_text(const struct font *font, int x, int y, const char *text, size_t length,
               uint32_t colour);

/* Shorten a text with "..." until it is at most `width` pixels wide. */
void shorten_text(const struct font *font, const char *text, int width, char *result, size_t size);

/* How many bytes of a text to put on a line of this width, preferably without breaking a word. */
size_t line_length(const struct font *font, const char *text, int width);

/* A character of the font for terminals, which is FONT_WIDTH by FONT_HEIGHT pixels large. */
void draw_character(int x, int y, char c, uint32_t colour, uint32_t background);

/* --- icons.c --------------------------------------------------------------- */

enum icon_name {
    ICON_TERMINAL,
    ICON_FILES,
    ICON_SHUT_DOWN,
    ICON_RESTART,
    ICON_BACK,
    ICON_UP,
    ICON_HOME,
    ICON_NEW_FOLDER,
    ICON_CUT,
    ICON_COPY,
    ICON_PASTE,
    ICON_DELETE,
    ICON_RENAME,
    ICON_OPEN,
    ICON_FOLDER,
    ICON_DISK,
    ICON_PROGRAM,
    ICON_SCRIPT,
    ICON_TEXT,
    ICON_WARNING,
    ICON_ERROR,
    ICON_LOGO,
    ICON_COUNT,
};

enum icon_size {
    ICON_SMALL,  /* 16 pixels, for menus */
    ICON_MEDIUM, /* 24, for buttons */
    ICON_LARGE,  /* 32, for files and messages */
    ICON_HUGE,   /* 48, for the dock */
    ICON_SIZES,
};

/* Load them from files. Those that are missing are just not drawn. */
void icons_load(void);

void draw_icon(enum icon_name name, enum icon_size size, int x, int y, bool enabled);

/* --- Input ----------------------------------------------------------------- */

enum key_code {
    KEY_ENTER = '\n',
    KEY_ESCAPE = '\e',
    KEY_BACKSPACE = '\b',
    KEY_OTHER = 256, /* one without a function here */
    KEY_UP,
    KEY_DOWN,
    KEY_LEFT,
    KEY_RIGHT,
    KEY_HOME,
    KEY_END,
    KEY_PAGE_UP,
    KEY_PAGE_DOWN,
    KEY_DELETE,
};

struct key {
    int code; /* one of these, or a character */
    const char *text; /* what a terminal gets */
    size_t length;
};

#define CTRL(letter) ((letter) & 0x1F)

struct pointer {
    enum {
        POINTER_MOVED,
        POINTER_PRESSED,
        POINTER_RELEASED,
        POINTER_WHEEL,
        POINTER_LEFT, /* it is somewhere else now */
    } action;
    int x, y;
    unsigned button; /* the one that has been pressed or released */
    unsigned held;   /* all that are held down */
    bool twice;      /* the second time that it has been pressed in a row */
    int wheel;
};

/* --- windows.c ------------------------------------------------------------- */

struct window;

/* What makes a kind of window. All coordinates are relative to its content, which is what is inside
 * the frame. Everything but `draw` and `closed` can be left out. */
struct window_type {
    void (*draw)(struct window *window, int width, int height);
    void (*key)(struct window *window, const struct key *key);
    /* Once a button has been pressed in a window, it gets everything until the release. */
    void (*pointer)(struct window *window, const struct pointer *pointer);
    /* The size has been changed. Windows without this have a fixed size. */
    void (*resized)(struct window *window, int width, int height);
    void (*activated)(struct window *window, bool active);
    /* The window is not there any more, so its memory can be freed. */
    void (*closed)(struct window *window);

    int min_width, min_height; /* of the content, with which it is exactly right */
    int max_width, max_height; /* or 0 if there is no limit */
    int step_x, step_y;        /* and what has to be added to that at once, if not 0 */
};

/* The structures for the kinds of windows start with this one. */
struct window {
    const struct window_type *type;
    struct window *below;
    struct area frame;
    char title[64];
    struct window *owner; /* that cannot be used before this window has been closed */
};

/* Show a new window on top of all others. It goes to the middle of its owner, if it has one. If the
 * size can be changed, it is at most that of the screen, so `resized` can be called right away. */
void window_open(struct window *window, const struct window_type *type, int width, int height,
                 const char *title, struct window *owner);

/* Close a window, and those that it owns. */
void window_close(struct window *window);

void window_set_title(struct window *window, const char *title);

/* Where the content is on the screen. */
struct area window_content(const struct window *window);
bool window_is_active(const struct window *window);

/* The content has changed, or a part of it. */
void window_changed(struct window *window);
void window_area_changed(struct window *window, struct area area);

void windows_draw(struct area area);
void windows_key(const struct key *key);

/* Returns false if there is no window at this place. */
bool windows_pointer(const struct pointer *pointer);

/* The sides of a window that can be moved from a place, or are just being moved: a sum of 1 for
 * the left one, 2 for the right one, 4 for the top and 8 for the bottom. */
unsigned windows_sides_at(int x, int y);

/* --- menu.c ---------------------------------------------------------------- */

struct menu_item {
    const char *text;
    enum icon_name icon; /* ICON_COUNT for none */
    void (*action)(struct window *window);
    bool disabled;
    bool separated; /* with a line above it */
};

#define MAX_MENU_ITEMS 12

/* Show a menu at a position on the screen. `window` is just passed on to the actions. */
void menu_open(int x, int y, const struct menu_item items[], int count, struct window *window);

/* The same below a button, or above it if there is no room. The button closes the menu again. */
void menu_open_at(struct area button, const struct menu_item items[], int count,
                  struct window *window);

/* Whether the menu that is open now has been opened by that. */
bool menu_belongs_to(struct area button);

void menu_close(void);
bool menu_is_open(void);

void menu_draw(struct area area);
void menu_key(const struct key *key);

/* Returns false if this is a click beside the menu, which has closed it. */
bool menu_pointer(const struct pointer *pointer);

/* --- dock.c ---------------------------------------------------------------- */

#define DOCK_HEIGHT 64 /* and that of the clock */

/* The face of a tile of that size, at the origin, standing out or pressed in. */
void draw_tile(int width, int height, bool down);

/* Where it is on the screen. Windows can be there too, but below it. */
struct area dock_area(void);
void dock_draw(struct area area);

/* Returns false if the pointer is somewhere else. */
bool dock_pointer(const struct pointer *pointer);

/* Whether one of its buttons is held down. Then it has to get everything until the release. */
bool dock_is_used(void);

/* --- clock.c --------------------------------------------------------------- */

/* Where it is on the screen. Like the dock, it is above all windows. */
struct area clock_area(void);
void clock_draw(struct area area);

/* Look at the time, and draw the clock again if that has changed. */
void clock_update(void);

/* --- actions.c ------------------------------------------------------------- */

/* For menus and the dock. None of these needs the window. */
void action_files(struct window *window);
void action_terminal(struct window *window);
void action_shut_down(struct window *window);
void action_restart(struct window *window);

/* --- widgets.c ------------------------------------------------------------- */

#define SCROLLBAR_WIDTH 16

/* A vertical scroll bar. All are in the same unit, such as lines. */
struct scrollbar {
    int total, visible, position;
    bool dragging;
    int drag_y, drag_position; /* where that started */
};

void scrollbar_draw(const struct scrollbar *bar, struct area area);

/* Keep the position within the limits. */
void scrollbar_move(struct scrollbar *bar, int position);

/* Handle the pointer. Returns whether it was meant for the scroll bar. */
bool scrollbar_pointer(struct scrollbar *bar, struct area area, const struct pointer *pointer);

/* A line of text that can be edited. */
struct text_field {
    char text[NAME_MAX + 1];
    int length, cursor;
    bool selected; /* all of it, so what is typed takes its place */
};

/* The text is selected at first. */
void field_set(struct text_field *field, const char *text);
void field_draw(const struct text_field *field, struct area area);
void field_key(struct text_field *field, const struct key *key);
void field_pointer(struct text_field *field, struct area area, const struct pointer *pointer);

/* A button with a text. */
void button_draw(struct area area, const char *text, bool is_default, bool pressed);

/* --- dialog.c -------------------------------------------------------------- */

/* Ask the user something. If the button `accept` is used, and not "Cancel", the function is called
 * with the owner and, if there was an `input` to start with, what that has become. */
void dialog_ask(struct window *owner, const char *title, const char *message, const char *input,
                const char *accept, void (*accepted)(struct window *owner, const char *input));

/* Tell the user that something went wrong. The owner can be NULL. */
void dialog_error(struct window *owner, const char *message);

/* --- tasks.c --------------------------------------------------------------- */

/* Run a program without a window. When it is done, the function is called with what it has written
 * as errors, which is empty if all went well. The window is NULL if it has been closed since.
 * Returns 0 or an error. */
int task_start(char *const arguments[], struct window *window,
               void (*finished)(struct window *window, const char *errors));

/* Look for those that are done. Returns whether there still are any. */
bool tasks_update(void);

/* A window is about to be closed. */
void tasks_forget(const struct window *window);

/* --- terminal.c ------------------------------------------------------------ */

/* Open a terminal with a shell in a directory, or with a program, whose window then stays there
 * until the user has seen what it has printed. */
void terminal_open_shell(const char *directory);
void terminal_open_program(const char *directory, const char *path);

/* A terminal has something new. */
void terminal_changed(int fd);

/* Show that. This does not happen too often, so a program that prints a lot does not have to wait.
 * Returns how many milliseconds later to call this again, or -1 if there is nothing to do. */
int terminals_update(uint64_t now);

/* --- files.c --------------------------------------------------------------- */

void files_open(const char *path);

/* Look for changes made by others in the directories that are shown. */
void files_update(void);

/* --- viewer.c -------------------------------------------------------------- */

/* Show a text file. Problems are reported to the owner. */
void viewer_open(struct window *owner, const char *path);
