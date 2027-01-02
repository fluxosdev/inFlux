#pragma once

#include <influx.h>

/*
 * The settings of the screen that the user has chosen. They are kept in a file, and the desktop uses
 * them when it starts; see also desktop_configure() in gui.h. What the screen can do is in influx.h.
 */

#define MAX_DISPLAY_SCALE 3
#define MAX_DISPLAY_SIZE  16384 /* the width and height */
#define USUAL_BACKGROUND  0x005555
#define USUAL_SELECTION   0x005555
#define WALLPAPERS        "/usr/share/wallpapers"
#define USUAL_WALLPAPER   WALLPAPERS "/bamboo.jpg"

/* The colour of windows, buttons and menus. */
enum tint {
    TINT_GREY,
    TINT_WARM,
    TINT_COOL,
    TINT_COUNT,
};

struct display_preferences {
    struct display_mode mode; /* or 0 to keep what the computer starts with */
    int scale;                /* everything is drawn this many times as large */
    uint32_t background;      /* the colour of the desktop, where there is no wallpaper */
    uint32_t selection;       /* the colour behind what is selected, where the text is white */
    struct display_mode trial; /* see below; 0 if there is none */
    bool has_wallpaper;
    char wallpaper[PATH_MAX]; /* the file, also if it is not shown */
    uint8_t antialiasing;      /* 1 to smooth edges in the composed picture */
    uint8_t tint;              /* an enum tint */
};

/* What is missing in the file, or makes no sense, gets its usual value. */
void load_display_preferences(struct display_preferences *preferences);
int save_display_preferences(const struct display_preferences *preferences);

/* The largest scale, up to the one that is wanted, with which windows still have enough room. */
int usable_scale(struct display_mode mode, int wanted);

static inline bool is_same_mode(struct display_mode a, struct display_mode b)
{
    return a.width == b.width && a.height == b.height;
}

static inline bool is_mode(struct display_mode mode)
{
    return mode.width > 0 && mode.height > 0;
}

/*
 * With most graphics cards, inFlux cannot change the resolution itself. But the boot loader can do
 * it, if inFlux has been installed on a disk, where its settings can be changed.
 *
 * As the picture could be gone then, this starts as a trial. When the desktop starts the next time,
 * it takes back the change before anything else, and then asks whether to keep the resolution. So if
 * nothing can be seen, it is enough to restart the computer once more.
 */

/* Get the resolution that the boot loader has been told to use, which is 0 if it chooses one
 * itself, or change that. Return 0 or an error, which is -EINVAL if it has no usable settings. */
int get_boot_mode(struct display_mode *mode);
int set_boot_mode(struct display_mode mode);
