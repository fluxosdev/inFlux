#pragma once

#include <display.h>

/*
 * The library for programs with windows, which is in user/gui. The desktop is a program that has
 * the screen, and other programs connect to it. Each draws the content of its windows itself and
 * sends the desktop what has changed, and gets the keys and what the mouse does there. The desktop
 * does the rest, such as the frames.
 *
 * The desktop uses the same library to draw, and for its own windows, but has other implementations
 * of the functions of client.c.
 */

/* --- draw.c ---------------------------------------------------------------- */

#define COLOUR_FACE      colour_face /* windows, buttons and menus */
#define COLOUR_LIGHT     0xFFFFFF /* their edges that face the light, at the top left */
#define COLOUR_SHADE     colour_shade /* the other edges */
#define COLOUR_OUTLINE   0x000000
#define COLOUR_TEXT      0x000000
#define COLOUR_PAPER     0xFFFFFF /* where there are contents */
#define COLOUR_SELECTION colour_selection /* behind COLOUR_SELECTED */
#define COLOUR_SELECTED  0xFFFFFF

/* The user can choose these, see set_gui_style(). */
extern uint32_t colour_face, colour_shade, colour_selection;

struct area {
    int x, y, width, height;
};

bool area_contains(struct area area, int x, int y);
struct area area_intersect(struct area a, struct area b);

/* Areas that have changed. If there are too many, some are joined, with what is between them. */
#define MAX_AREAS 24

struct area_list {
    struct area areas[MAX_AREAS];
    int count;
};

/* The area must not be empty. */
void areas_add(struct area_list *list, struct area area);

/* Choose what everything below draws on: colours like 0xRRGGBB, row by row. With a scale, there are
 * that many times more pixels in both directions, but all coordinates and sizes stay the same. Only
 * text and stretched pictures get more details then. */
void draw_on(uint32_t *pixels, int width, int height);
void draw_on_scaled(uint32_t *pixels, int width, int height, int scale);

/* The same for pixels that are only a part of something larger, whose coordinates draw_within() takes
 * then. */
void draw_on_part(uint32_t *pixels, struct area part, int scale);

/* What follows only has an effect within `area`, and coordinates are relative to x and y. */
void draw_within(struct area area, int x, int y);

/* Move the origin of the coordinates, in them as they are before. */
void draw_moved(int x, int y);

/* Make that area smaller, in these coordinates, or get it, or go back to one that it was before. */
void draw_only(struct area area);
struct area drawn_area(void);
void set_drawn_area(struct area area);

void fill(int x, int y, int width, int height, uint32_t colour);
void fill_dotted(int x, int y, int width, int height, uint32_t colour, uint32_t other);
void draw_outline(int x, int y, int width, int height, uint32_t colour);

/* The edges of a box, one pixel wide, which make it look as if it stood out, or the opposite. */
void draw_raised(int x, int y, int width, int height);
void draw_sunken(int x, int y, int width, int height);

/* The colours of a part of a row, which has to be in the area that can be drawn on. They can be read
 * and changed until row_end(), and there has to be one before the next row_start(). */
uint32_t *row_start(int x, int y, int width);
void row_end(void);

/* What these use: the first of the pixels for a position, how many there are in each direction, and
 * how many it is to the next row. */
uint32_t *drawn_pixels(int x, int y);
int drawn_scale(void);
int drawn_stride(void);

/* A picture made of characters, with `rows` strings: 'X' is black, '.' white, '#' has the given
 * colour, and anything else leaves what is there. */
void draw_pattern(int x, int y, const char *const pattern[], int rows, uint32_t colour);

/* A square image with red, green, blue and opacity of every pixel, one byte each. Without `enabled`
 * it looks pale. */
void draw_image(const uint8_t *image, int size, int x, int y, bool enabled);

/* A picture in one colour. Each row starts with a new byte, whose highest bit is the leftmost
 * pixel. Each pixel is drawn `scale` times as wide and high. */
void draw_bitmap(int x, int y, const uint8_t *bits, int width, int height, int scale,
                 uint32_t colour);

/* Fill an area with a colour like 0xAARRGGBB, where AA is the opacity. */
void fill_blended(int x, int y, int width, int height, uint32_t colour);

/* A picture of any size that is stretched to fill an area. Its colours are 0xAARRGGBB, where the
 * last three are already multiplied by the opacity. With `is_opaque`, that is always the full one. */
void draw_picture(const uint32_t *pixels, int width, int height, struct area area, bool is_opaque);

/* Colours that are there already, for `height` rows of `width` pixels, at the origin. */
void draw_pixels(const uint32_t *pixels, int width, int height);

/* The same for pixels that have been drawn with a scale. It can be another one than now. */
void draw_scaled_pixels(const uint32_t *pixels, int width, int height, int scale);

/* --- fonts.c, and text in draw.c ------------------------------------------- */

#define TEXT_HEIGHT 15 /* of the fonts below */

/* Every character is there twice. Its rows start one pixel to the left of its position, and the
 * leftmost of their 16 pixels is the highest bit, or the highest four, which are how much of the
 * pixel is covered. The widths can differ by a pixel or two. */
struct font {
    int ascent;
    struct crisp_glyph {
        uint8_t width;
        uint16_t rows[TEXT_HEIGHT];
    } crisp[192];
    struct smooth_glyph {
        uint8_t width;
        uint64_t rows[TEXT_HEIGHT];
    } smooth[192];
};

extern const struct font font_regular, font_bold;

/* Choose which of them to use, for which scale to measure text, the tint of the grey colours, and
 * the colour of what is selected. The desktop does this, also for the programs. */
struct gui_style {
    int scale, is_smooth;
    int tint; /* an enum tint */
    uint32_t selection;
};

void set_gui_style(struct gui_style style);
struct gui_style gui_style(void);

/* --- letters.c ------------------------------------------------------------- */

#define LETTER_COUNT 192

/* A character of these fonts in a larger size. */
struct letter {
    uint32_t pixels; /* where they are in the file */
    int8_t x;        /* where they start, from the current position */
    uint8_t top;     /* the same from the top of the line */
    uint8_t width, height;
    uint8_t advance; /* how far it is to the next one */
    uint8_t unused[3];
};

/* Returns NULL if there is none for this scale. */
const struct letter *find_letter(const struct font *font, int scale, bool is_smooth, int glyph,
                                 const uint8_t **pixels);

/* --- Text in draw.c -------------------------------------------------------- */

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
    ICON_EDIT,
    ICON_OPEN,
    ICON_NEW,
    ICON_SAVE,
    ICON_SAVE_AS,
    ICON_UNDO,
    ICON_REDO,
    ICON_FIND,
    ICON_FOLDER,
    ICON_DISK,
    ICON_MONITOR,
    ICON_NETWORK,
    ICON_SOUND,
    ICON_DISPLAY,
    ICON_SETTINGS,
    ICON_GEARS,
    ICON_REMOVABLE,
    ICON_DISC,
    ICON_PROGRAM,
    ICON_SCRIPT,
    ICON_TEXT,
    ICON_WARNING,
    ICON_ERROR,
    ICON_LOGO,
    ICON_BROWSER,
    ICON_FORWARD,
    ICON_STOP,
    ICON_INSTALL,
    ICON_BOOKMARK,
    ICON_NO_BOOKMARK,
    ICON_BOOKMARKS,
    ICON_PAINT,
    ICON_MINESWEEPER,
    ICON_COUNT,
};

enum icon_size {
    ICON_SMALL,  /* 16 pixels, for menus */
    ICON_MEDIUM, /* 24, for buttons */
    ICON_LARGE,  /* 32, for files and messages */
    ICON_HUGE,   /* 48, for the dock */
    ICON_SIZES,
};

/* It is read from a file when it is needed for the first time. One that is missing is not drawn. */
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
    bool shift, ctrl; /* only known for keys without a character, such as the arrows */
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

/* --- client.c -------------------------------------------------------------- */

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
    /* Without this, all of it is drawn again then. */
    void (*activated)(struct window *window, bool active);
    /* The user wants to close the window. If this returns false, it stays there. */
    bool (*closing)(struct window *window);
    /* The window is not there any more, so its memory can be freed. */
    void (*closed)(struct window *window);

    /* These two are not for windows of the desktop itself. Another program has asked for this part
     * of the window with show_window_part(). */
    void (*asked)(struct window *window, int part);
    /* Called once a second. */
    void (*tick)(struct window *window);

    /* This one is only for the desktop: draw the content so small that it fits into this area.
     * Windows without it cannot be minimized. */
    void (*draw_small)(struct window *window, struct area area);

    int min_width, min_height; /* of the content, with which it is exactly right */
    int max_width, max_height; /* or 0 if there is no limit */
    int step_x, step_y;        /* and what has to be added to that at once, if not 0 */
};

/* Something that the desktop has the graphics card put on the screen, if there is one. */
struct screen_layer {
    unsigned generation; /* 0 if there is no texture on the card */
    int texture;
    int width, height;
    struct area_list changed; /* what looks different there, relative to the layer */
    bool is_transparent;      /* where nothing is drawn */
};

/* The structures for the kinds of windows start with this one. */
struct window {
    const struct window_type *type;
    struct window *below;
    struct area frame; /* on the screen, but only the desktop knows where that is */
    char title[64];
    struct window *owner; /* that cannot be used before this window has been closed */

    /* For client.c. */
    int id;
    bool has_size; /* the desktop has told us */
    bool is_active;
    struct area_list changed;

    /* For the desktop. */
    bool is_minimized; /* it is in the dock */
    bool is_outdated;  /* and looks different there by now */
    bool is_maximized; /* it covers all above the dock */
    struct area restored; /* its frame from before that */
    struct screen_layer layer;   /* all of it, with the frame */
};

/* Show a new window on top of all others. It goes to the middle of its owner, if it has one. If the
 * size can be changed, it is at most that of the screen, so `resized` can be called soon. */
void window_open(struct window *window, const struct window_type *type, int width, int height,
                 const char *title, struct window *owner);

/* Bring a window to the top. */
void window_raise(struct window *window);

/* Close a window, and those that it owns. */
void window_close(struct window *window);

void window_set_title(struct window *window, const char *title);

bool window_is_active(const struct window *window);

/* The content has changed, or a part of it. */
void window_changed(struct window *window);
void window_area_changed(struct window *window, struct area area);

struct menu_item {
    const char *text;
    enum icon_name icon; /* ICON_COUNT for none */
    void (*action)(struct window *window);
    bool disabled;
    bool separated; /* with a line above it */
};

#define MAX_MENU_ITEMS 16

/* Show a menu at a position in a window, which is passed on to the actions. */
void window_menu(struct window *window, int x, int y, const struct menu_item items[], int count);

/* Tell the desktop that the window has something that has not been saved, so that the user is asked
 * before the computer is switched off. */
void window_set_modified(struct window *window, bool modified);

/* Say what a window is about, so that others can find it: a text of up to IDENTITY_SIZE - 1
 * characters that starts with the name of the program. */
#define IDENTITY_SIZE 48

void window_set_identity(struct window *window, const char *identity);

/* Bring a window to the top that some program has given this identity. Returns whether there is
 * one. */
bool show_window(const char *identity);

/* The same for a window that consists of several parts, one of which is to be shown. What the numbers
 * mean is up to that program. */
bool show_window_part(const char *identity, int part);

/* Have the desktop use these settings from now on. It does not store them. Nothing has changed if
 * this returns an error, which is from display_resize(), or -ENOMEM. */
int desktop_configure(const struct display_preferences *preferences);

#define MAX_APPLICATION_FILES 4

/* What a program does besides handling its windows. Everything can be left out. It can be changed
 * while it is used. */
struct application {
    void (*update)(void); /* once a second, to look for changes that nobody tells us about */
    /* Called when more can be read from at least one of these files. */
    void (*ready)(void);
    int files[MAX_APPLICATION_FILES];
    int file_count;
    /* For pictures that move: called every `frame_interval` milliseconds, or less often if there is
     * too much to do. */
    void (*frame)(void);
    int frame_interval;
};

/* Connect to the desktop, which has to come first. If there is none, the program ends with an error
 * message, and so it does if the desktop goes away. */
void gui_start(const char *program);

/* Let the user use the windows, until all are closed and all tasks are done. */
void gui_run(const struct application *application);

/* Do the same from within one of the functions that it calls, until all dialogs of a window are closed.
 * Meanwhile, the functions of the application are not called, but those of its windows are. */
void gui_wait_for_dialog(struct window *owner);

/* The process that is the desktop. */
int desktop_process(void);

/* --- clipboard.c ----------------------------------------------------------- */

/* What has been copied or cut. It is the same for all programs. */
enum clipboard {
    CLIPBOARD_TEXT,
    CLIPBOARD_FILE,
    CLIPBOARD_KINDS,
};

/* Returns 0 or an error. */
int clipboard_set(enum clipboard kind, const char *data, size_t length);

/* Returns NULL if there is nothing. The data ends with an additional zero. It stays there until the
 * program waits for the next event. */
const char *clipboard_get(enum clipboard kind, size_t *length);

/* For client.c: it has changed, so it has to be read again. */
void clipboard_changed(void);

/* For clipboard.c: tell the others. */
void clipboard_announce(void);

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
/* Without `active`, keys go somewhere else, so there is no cursor. */
void field_draw(const struct text_field *field, struct area area, bool active);
/* Insert a text, or as much of it as there is room for. */
void field_insert(struct text_field *field, const char *text, size_t length);
void field_key(struct text_field *field, const struct key *key);
void field_pointer(struct text_field *field, struct area area, const struct pointer *pointer);

/* A button with a text. */
void button_draw(struct area area, const char *text, bool is_default, bool pressed,
                 bool enabled);

/* One of several things to choose from, with a circle before the text. */
void option_draw(int x, int y, const char *text, bool chosen, bool enabled);

/* Something that can be switched on or off, with a box before the text. */
void checkbox_draw(int x, int y, const char *text, bool checked, bool enabled);

/* A horizontal slider for a number from 0 to `max`. */
struct slider {
    int max, value;
    bool dragging;
    int drag_x; /* where on the handle that started */
};

#define SLIDER_HEIGHT 22

/* The area has this height. */
void slider_draw(const struct slider *slider, struct area area, bool enabled);

/* Handle the pointer. Returns whether it was meant for the slider. */
bool slider_pointer(struct slider *slider, struct area area, const struct pointer *pointer);

#define TOOLBAR_HEIGHT 36

/* A row of buttons with icons at the top of a window. */
struct tool {
    enum icon_name icon;
    const char *help;
    void (*action)(struct window *window);
    bool (*is_enabled)(const struct window *window); /* or NULL if it always is */
    bool starts_group;
};

struct toolbar {
    const struct tool *tools;
    int count;
    int hovered, used, pressed; /* buttons, or -1 */
};

void toolbar_init(struct toolbar *bar, const struct tool tools[], int count);
void toolbar_draw(const struct toolbar *bar, const struct window *window);

/* Say what the button under the pointer does, or return NULL if there is none. */
const char *toolbar_help(const struct toolbar *bar);

/* Handle the pointer. `help` is where the window shows what the buttons do. Returns whether it was
 * meant for the tool bar. Then the window may have been closed by a button. */
bool toolbar_pointer(struct toolbar *bar, struct window *window, const struct pointer *pointer,
                     struct area help);

/* --- dialog.c -------------------------------------------------------------- */

/* Ask the user something. If the button `accept` is used, and not "Cancel", the function is called
 * with the owner and, if there was an `input` to start with, what that has become. */
void dialog_ask(struct window *owner, const char *title, const char *message, const char *input,
                const char *accept, void (*accepted)(struct window *owner, const char *input));

/* Ask whether to save something, before it would be lost. The function is not called if the user
 * chooses "Cancel". */
void dialog_ask_to_save(struct window *owner, const char *message,
                        void (*answered)(struct window *owner, bool save));

/* Ask whether to keep a change that may have made the screen unreadable. The answer is no if there is
 * none within some seconds, unless these are 0. The Enter key does nothing, as it may not have been
 * meant for this. */
void dialog_ask_to_keep(struct window *owner, const char *title, const char *message, int seconds,
                        void (*answered)(struct window *owner, bool keep));

/* Tell the user something, which has nothing but a button to close it. */
void dialog_tell(struct window *owner, const char *title, const char *message);

/* Tell the user that something went wrong. The owner can be NULL. */
void dialog_error(struct window *owner, const char *message);

/* --- loader.c -------------------------------------------------------------- */

/* A picture file that another process is reading, so that the window does not stand still. */
struct picture_loader {
    int file; /* to wait for, or -1 if nothing more comes */
    int process;
    int width, height;
    size_t received; /* in bytes */
    uint32_t *pixels; /* once it is done, or NULL if that did not work */
};

/* Start to load a picture. It is made to fill this size, and what does not fit is cut off. */
void picture_load(struct picture_loader *loader, const char *path, int width, int height);

/* Read what there is, without waiting. Returns whether it is done. */
bool picture_load_read(struct picture_loader *loader);

/* Do not wait for the rest, and free the pixels. */
void picture_load_stop(struct picture_loader *loader);

/* --- tasks.c --------------------------------------------------------------- */

/* Run a program that does not need a window. When it is done, the function is called with what it
 * has written as errors, which is empty if all went well. The window is NULL if it has been closed
 * since. Returns 0 or an error. */
int task_start(char *const arguments[], struct window *window,
               void (*finished)(struct window *window, const char *errors));

/* Look for those that are done. Returns whether there still are any. */
bool tasks_update(void);

/* A window is about to be closed. */
void tasks_forget(const struct window *window);

/* Start a program in a process group of its own. `arguments` starts with its name in /bin. Problems
 * are reported to the owner. */
void launch(struct window *owner, char *const arguments[]);
