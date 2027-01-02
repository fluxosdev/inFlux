#pragma once

#include <gui.h>

/*
 * The desktop: it has the screen, with the frames of the windows, a dock, a clock and menus. What
 * is in the windows comes from other programs, see programs.c. It keeps a picture of the whole
 * screen in memory. What has changed is drawn again there, from the bottom to the top, and then
 * copied to the screen. A graphics card can do that instead, see layers.c.
 */

/* --- screen.c -------------------------------------------------------------- */

/* In the units of everything that is drawn, which can be more than one pixel large. */
extern int screen_width, screen_height;

/* The colour behind the windows, where there is no wallpaper. */
extern uint32_t background;

/* The file for events; see display_event(). */
extern int display;

/* Take the screen, and use the settings that are kept in a file. Returns 0 or an error. */
int screen_init(void);

/* Use other settings, and draw everything again. Nothing is different if this returns an error. */
int screen_configure(const struct display_preferences *preferences);

/* Say where the pointer is in pixels, and get that in the units from above. */
void screen_set_pointer(int x, int y);
void screen_get_pointer(int *x, int *y);

/* Let the functions of the library draw on the screen, as they usually do here. */
void draw_on_screen(void);

/* Say that a part of the screen has to be drawn again. If something looks different there, and not
 * just has another place, this is not enough; see layer_changed(). */
void draw_later(struct area area);

/* The same if the picture is still right, but something is drawn over it there, or was. */
void cover_later(struct area area);

/* How to draw everything. */
struct painter {
    void (*draw)(struct area area); /* called for each part */
    /* Called just before the picture is shown, to draw something over it, and to undo that. */
    void (*cover)(void);
    void (*uncover)(void);
    /* This does the same as all of these with a graphics card: it calls layer_show() for everything,
     * from the bottom to the top. */
    void (*show_layers)(void);
};

void draw_now(const struct painter *painter);

/* Get the pixels of a part of the picture, which can be up to the edges of the screen or beyond, or
 * put them back there. */
void picture_save(struct area area, uint32_t *pixels);
void picture_restore(struct area area, uint32_t *pixels);

/* --- layers.c -------------------------------------------------------------- */

/* Whether a graphics card draws the screen. If not, there is nothing to do for the functions for
 * single layers, except that layer_changed() also is a draw_later(). */
bool layers_are_used(void);

/* Get ready to draw with this resolution and scale, if there is a card for that, and draw all layers
 * again. The pixels are those of the picture, which the processor does not need then. Returns whether
 * there is one. */
bool layers_configure(const struct display_mode *mode, uint32_t *picture, int scale);

/* The card does not work, so do without it from now on. */
void layers_stop(void);

/* A part of a layer looks different now. Both areas are on the screen. */
void layer_changed(struct screen_layer *layer, struct area place, struct area area);

/* It is not on the screen any more. */
void layer_free(struct screen_layer *layer);

/* Put layers together in these parts of the screen, and then show some parts of it. That includes
 * those that were drawn, and maybe more, as with `is_smooth` a pixel also depends on those around it.
 * Returns false if the card does not work. */
void layers_begin(const struct area_list *areas);
bool layers_end(const struct display_area areas[], int count, bool is_smooth);

/* Between these: put a layer on top of the others. `draw` is called for what has changed, to draw
 * that on the screen, but only goes to the layer. */
void layer_show(struct screen_layer *layer, struct area place,
                void (*draw)(const void *what, struct area area), const void *what);

/* --- wallpaper.c ----------------------------------------------------------- */

/* Start to load this file in the size of the screen, unless it is there already. With NULL, there is
 * no wallpaper. The caller has to draw everything again. */
void wallpaper_configure(const char *path);

/* The file from which the wallpaper is just coming, or -1, and read what there is. */
int wallpaper_file(void);
void wallpaper_read(void);

/* Draw what is behind all windows: the wallpaper or the colour. */
void wallpaper_draw(struct area area);
void wallpaper_show(void); /* with layer_show(), like those below */

/* --- picture.c ------------------------------------------------------------- */

/* The main function of the process that loads pictures, see picture_load(). It gets the size that is
 * wanted. */
int picture_send(const char *path, const char *across, const char *down);

/* --- main.c ---------------------------------------------------------------- */

/* Use other settings for the screen. Returns 0 or an error. */
int configure(const struct display_preferences *preferences);

/* --- windows.c ------------------------------------------------------------- */

/* Many functions of this are in gui.h. */

/* Where the content is on the screen. */
struct area window_content(const struct window *window);

void windows_draw(struct area area);
void windows_show(void);

/* Those that are minimized, in the order in which they have been. Each is followed by the one that is
 * `below`. */
struct window *windows_minimized(void);

/* Move the windows, and make them smaller if possible, until they are on the screen again. */
void windows_fit(void);

void windows_key(const struct key *key);

/* Returns false if there is no window at this place. */
bool windows_pointer(const struct pointer *pointer);

/* The sides of a window that can be moved from a place, or are just being moved: a sum of 1 for
 * the left one, 2 for the right one, 4 for the top and 8 for the bottom. */
unsigned windows_sides_at(int x, int y);

/* The mouse button that is held down is not about the window any more, but about a menu. Returns
 * false if that cannot be, because a frame is just being used. */
bool windows_let_go(void);

/* --- menu.c ---------------------------------------------------------------- */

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
void menu_show(void);
void menu_key(const struct key *key);

/* Returns false if this is a click beside the menu, which has closed it. */
bool menu_pointer(const struct pointer *pointer);

/* While an action is called, the number of its item. */
int menu_choice(void);

/* --- dock.c ---------------------------------------------------------------- */

#define DOCK_HEIGHT 64 /* and that of the clock */

/* The face of a tile of that size, at the origin, standing out or pressed in. */
void draw_tile(int width, int height, bool down);

/* Where it is on the screen. Windows can be there too, but below it. */
struct area dock_area(void);
void dock_draw(struct area area);
void dock_show(void);

/* A part of it looks different. */
void dock_changed(struct area area);

/* Returns false if the pointer is somewhere else. */
bool dock_pointer(const struct pointer *pointer);

/* Whether one of its buttons is held down. Then it has to get everything until the release. */
bool dock_is_used(void);

/* A window has been minimized, or the one with this number is not any more. */
void dock_window_added(void);
void dock_window_removed(int number);

/* Draw the minimized windows again that have changed. */
void dock_update(void);

/* --- clock.c --------------------------------------------------------------- */

/* Where it is on the screen. Like the dock, it is above all windows. */
struct area clock_area(void);
void clock_draw(struct area area);
void clock_show(void);

/* Look at the time, and draw the clock again if that has changed. */
void clock_update(void);

/* --- actions.c ------------------------------------------------------------- */

/* For menus and the dock. None of these needs the window. */
void action_files(struct window *window);
void action_terminal(struct window *window);
void action_browser(struct window *window);
void action_editor(struct window *window);
void action_paint(struct window *window);
void action_audio_player(struct window *window);
void action_disks(struct window *window);
void action_settings(struct window *window);
void action_processes(struct window *window);
void action_about(struct window *window);
void action_gears(struct window *window);
void action_minesweeper(struct window *window);
void action_install(struct window *window);
void action_shut_down(struct window *window);
void action_restart(struct window *window);

/* Play the sound for the start of the desktop, unless the user has switched that off. */
void play_startup_sound(void);

/* If the computer has been started with another resolution to try that, ask whether to keep it. Returns
 * whether that is so. */
bool finish_trial(void);

/* --- programs.c ------------------------------------------------------------ */

/* Look at the files of these after the first one, which is not touched. Returns how many files it
 * are with that. */
int programs_get_files(int fds[MAX_WAIT_FILES]);

/* Accept the programs that want to have windows. */
void programs_accept(void);

/* Handle what those have sent whose bit is set, in the order of the files above. */
void programs_handle(uint64_t ready);

/* Tell them what has changed about their windows, as far as they do not know yet. */
void programs_update(void);

/* Whether there is anything in their windows that has not been saved. */
bool programs_are_modified(void);
