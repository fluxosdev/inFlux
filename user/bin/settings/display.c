#include "settings.h"

/*
 * The page for the screen: its resolution, how everything is drawn, and the wallpaper or colour of
 * the desktop. After a change of the resolution there is a question whether to keep it.
 *
 * If inFlux cannot change the resolution with this graphics card, but has been installed, the boot
 * loader does it after a restart; see display.h.
 */

#define ROW_HEIGHT    18
#define ROW_COUNT     5 /* of the list */
#define MAX_MODES     128
#define CONTROL_X     110
#define LIST_WIDTH    206
#define NOTE_LINES    2
#define SCALE_WIDTH   90
#define SCALE_HEIGHT  22
#define SWATCH_WIDTH  24
#define SWATCH_HEIGHT 20
#define SWATCH_STEP   30
#define APPLY_BUTTON   0
#define CHOOSE_BUTTON  1
#define TIME_TO_KEEP  15 /* seconds */

static const char *const scale_names[MAX_DISPLAY_SCALE] = { "Normal", "Double", "Triple" };

static const char *const tint_names[TINT_COUNT] = { "Grey", "Warm", "Cool" };

/* For the background and what is selected. */
static const uint32_t colours[] = {
    USUAL_BACKGROUND, 0x336699, 0x333366, 0x663355, 0x993333,
    0xAA7733,         0x446633, 0x667788, 0x808080, 0x000000,
};

#define COLOUR_COUNT ((int)(sizeof(colours) / sizeof(colours[0])))

static struct {
    struct display_status status;
    bool is_installed;
    bool can_change; /* now, or with the boot loader */
    struct display_preferences preferences;
    bool needs_restart; /* the boot loader has been told to use something else */

    /* The first one is 0, for what the computer chooses. */
    struct display_mode modes[1 + MAX_MODES];
    int count, selected;
    struct scrollbar bar; /* in rows */
    struct display_mode wanted; /* what the user is asked about */
} screen;

/* --- Places ---------------------------------------------------------------- */

static struct area list_area(void)
{
    return (struct area){ CONTROL_X, MIN_HEADER_HEIGHT + MARGIN, LIST_WIDTH - SCROLLBAR_WIDTH,
                          ROW_COUNT * ROW_HEIGHT + 2 };
}

static struct area bar_area(void)
{
    struct area list = list_area();
    return (struct area){ list.x + list.width, list.y, SCROLLBAR_WIDTH, list.height };
}

static int note_y(void)
{
    struct area list = list_area();
    return list.y + list.height + 6;
}

/* These have the numbers from 1. */
static struct area scale_area(int scale)
{
    return (struct area){ CONTROL_X + (scale - 1) * SCALE_WIDTH,
                          note_y() + NOTE_LINES * TEXT_HEIGHT + MARGIN + 4, SCALE_WIDTH,
                          SCALE_HEIGHT };
}

static struct area antialiasing_area(void)
{
    return (struct area){ CONTROL_X, scale_area(1).y + SCALE_HEIGHT + MARGIN,
                          PAGE_WIDTH - CONTROL_X - MARGIN, SCALE_HEIGHT };
}

static struct area tint_area(int tint)
{
    return (struct area){ CONTROL_X + tint * SCALE_WIDTH,
                          antialiasing_area().y + SCALE_HEIGHT + MARGIN, SCALE_WIDTH,
                          SCALE_HEIGHT };
}

static struct area selection_area(int index)
{
    return (struct area){ CONTROL_X + index * SWATCH_STEP,
                          tint_area(0).y + SCALE_HEIGHT + MARGIN, SWATCH_WIDTH, SWATCH_HEIGHT };
}

static struct area swatch_area(int index)
{
    return (struct area){ CONTROL_X + index * SWATCH_STEP,
                          selection_area(0).y + SWATCH_HEIGHT + MARGIN, SWATCH_WIDTH,
                          SWATCH_HEIGHT };
}

static struct area wallpaper_area(void)
{
    return (struct area){ CONTROL_X, swatch_area(0).y + SWATCH_HEIGHT + MARGIN,
                          PAGE_WIDTH - CONTROL_X - 2 * MARGIN - BUTTON_WIDTH, BUTTON_HEIGHT };
}

static struct area button_area(int button)
{
    return (struct area){ PAGE_WIDTH - MARGIN - BUTTON_WIDTH,
                          button == APPLY_BUTTON ? list_area().y : wallpaper_area().y,
                          BUTTON_WIDTH, BUTTON_HEIGHT };
}

static int page_height(void)
{
    return wallpaper_area().y + BUTTON_HEIGHT + MARGIN;
}

/* --- The settings ---------------------------------------------------------- */

/* The resolution that has been chosen, even if it takes a restart. */
static struct display_mode chosen_mode(void)
{
    return is_mode(screen.preferences.trial) ? screen.preferences.trial : screen.preferences.mode;
}

static void select_row(int index)
{
    screen.selected = index < 0 ? 0 : index >= screen.count ? screen.count - 1 : index;
    if (screen.selected < screen.bar.position)
        scrollbar_move(&screen.bar, screen.selected);
    else if (screen.selected >= screen.bar.position + ROW_COUNT)
        scrollbar_move(&screen.bar, screen.selected - ROW_COUNT + 1);
    page_changed();
}

static void select_chosen(void)
{
    int index = 0;
    for (int i = 1; i < screen.count; i++) {
        if (is_same_mode(screen.modes[i], chosen_mode()))
            index = i;
    }
    select_row(index);
}

static bool is_changed(void)
{
    return !is_same_mode(screen.modes[screen.selected], chosen_mode());
}

static void refresh(void)
{
    static struct display_status status; /* without random data between the fields */
    if (display_status(&status) || memcmp(&status, &screen.status, sizeof(status)) == 0)
        return;
    memcpy(&screen.status, &status, sizeof(status));
    page_changed();
}

static void save(void)
{
    int error = save_display_preferences(&screen.preferences);
    if (error)
        complain_about("The settings cannot be saved", error);
}

/* Have the desktop use some settings. If that works, they are the ones from now on. */
static bool use(const struct display_preferences *preferences)
{
    struct display_preferences sent = *preferences;
    if (!screen.status.can_change)
        sent.mode = (struct display_mode){ 0, 0 }; /* the desktop cannot do anything about it */
    int error = desktop_configure(&sent);
    if (error) {
        complain_about("The display cannot be changed", error);
        return false;
    }
    refresh();
    page_changed();
    return true;
}

static void keep(struct window *window, bool yes)
{
    (void)window;
    if (yes) {
        screen.preferences.mode = screen.wanted;
        save();
    } else {
        use(&screen.preferences);
    }
    select_chosen();
}

/* Change the resolution now. */
static void change_mode(struct display_mode mode)
{
    struct display_preferences preferences = screen.preferences;
    struct display_mode before = screen.status.now;
    preferences.mode = screen.wanted = mode;
    if (!use(&preferences)) {
        select_chosen();
        return;
    }
    if (is_same_mode(screen.status.now, before))
        keep(NULL, true); /* it is just called something else */
    else
        dialog_ask_to_keep(settings_window(), "Display", "Do you want to keep this resolution? If "
                           "there is no answer, the old one comes back.", TIME_TO_KEEP, keep);
}

/* Have the boot loader change the resolution. This is a trial, unless the resolution has already
 * worked, or the computer chooses it. */
static void change_boot_mode(struct display_mode mode)
{
    struct display_preferences before = screen.preferences;
    bool is_trial = is_mode(mode) && !is_same_mode(mode, before.mode) &&
                    !is_same_mode(mode, screen.status.first);
    if (is_trial) {
        screen.preferences.trial = mode;
    } else {
        screen.preferences.trial = (struct display_mode){ 0, 0 };
        screen.preferences.mode = mode;
    }
    /* This comes first, so that there is no way for it to stay without a question. */
    int error = save_display_preferences(&screen.preferences);
    if (!error)
        error = set_boot_mode(mode);
    if (error) {
        screen.preferences = before;
        save_display_preferences(&before);
        complain_about("The resolution cannot be changed", error);
    } else {
        screen.needs_restart = !is_same_mode(mode, screen.status.first);
    }
    select_chosen();
}

static void apply(void)
{
    if (!screen.can_change || !is_changed())
        return;
    struct display_mode mode = screen.modes[screen.selected];
    if (screen.status.can_change)
        change_mode(mode);
    else
        change_boot_mode(mode);
}

static bool is_possible(int scale)
{
    return usable_scale(screen.status.now, scale) == scale;
}

static void set_scale(int scale)
{
    struct display_preferences preferences = screen.preferences;
    preferences.scale = scale;
    if (!is_possible(scale) || !use(&preferences))
        return;
    screen.preferences.scale = scale;
    save();
}

static void toggle_antialiasing(void)
{
    struct display_preferences preferences = screen.preferences;
    preferences.antialiasing = !preferences.antialiasing;
    if (!use(&preferences))
        return;
    screen.preferences.antialiasing = preferences.antialiasing;
    save();
}

static void set_tint(int tint)
{
    struct display_preferences preferences = screen.preferences;
    preferences.tint = (uint8_t)tint;
    if (!use(&preferences))
        return;
    screen.preferences.tint = preferences.tint;
    save();
}

static void set_selection(uint32_t colour)
{
    struct display_preferences preferences = screen.preferences;
    preferences.selection = colour;
    if (!use(&preferences))
        return;
    screen.preferences.selection = colour;
    save();
}

static void set_background(uint32_t colour, bool has_wallpaper)
{
    struct display_preferences preferences = screen.preferences;
    preferences.background = colour;
    preferences.has_wallpaper = has_wallpaper;
    if (!use(&preferences))
        return;
    screen.preferences.background = colour;
    screen.preferences.has_wallpaper = has_wallpaper;
    save();
}

static void use_wallpaper(const char *path)
{
    struct display_preferences preferences = screen.preferences;
    preferences.has_wallpaper = true;
    snprintf(preferences.wallpaper, sizeof(preferences.wallpaper), "%s", path);
    if (!use(&preferences))
        return;
    screen.preferences = preferences;
    save();
}

static void click(int button)
{
    if (button == APPLY_BUTTON)
        apply();
    else
        choose_wallpaper(screen.preferences.wallpaper, screen.status.now, use_wallpaper);
}

static struct buttons buttons = {
    .count = 2,
    .area = button_area,
    .clicked = click,
    .used = -1,
    .pressed = -1,
};

/* --- After a restart ------------------------------------------------------- */

static void keep_trial(struct window *window, bool yes)
{
    (void)window;
    if (!yes)
        return;
    struct display_preferences *preferences = &screen.preferences;
    preferences->mode = screen.wanted;
    int error = set_boot_mode(preferences->mode);
    if (!error)
        error = save_display_preferences(preferences);
    if (error)
        complain_about("The resolution cannot be kept", error);
}

void finish_trial(void)
{
    struct display_preferences *preferences = &screen.preferences;
    load_display_preferences(preferences);
    screen.wanted = preferences->trial;
    if (!is_mode(screen.wanted))
        return;
    preferences->trial = (struct display_mode){ 0, 0 };
    int error = set_boot_mode(preferences->mode);
    if (!error)
        error = save_display_preferences(preferences);
    if (error) {
        complain_about("The old resolution cannot be set again", error);
        return;
    }
    char message[256];
    struct display_mode wanted = screen.wanted;
    if (display_status(&screen.status) || !is_same_mode(screen.status.first, wanted)) {
        snprintf(message, sizeof(message), "The computer cannot start with a resolution of %d x %d. "
                 "With the next restart, it is as it was before.", wanted.width, wanted.height);
        dialog_error(NULL, message);
        return;
    }
    snprintf(message, sizeof(message), "Do you want to keep the resolution of %d x %d? If not, the "
             "old one comes back with the next restart.", wanted.width, wanted.height);
    dialog_ask_to_keep(NULL, "Display", message, 0, keep_trial);
}

/* --- Drawing --------------------------------------------------------------- */

static void draw_status(void)
{
    const struct display_status *status = &screen.status;
    char text[96];
    int x = HEADER_TEXT_X, width = PAGE_WIDTH - x - MARGIN;
    draw_header(MIN_HEADER_HEIGHT, ICON_DISPLAY, true);
    draw_line(&font_bold, x, MARGIN, status->monitor[0] ? status->monitor : "Screen", width,
              COLOUR_TEXT);
    snprintf(text, sizeof(text), "%d x %d pixels", status->now.width, status->now.height);
    draw_line(&font_regular, x, MARGIN + LINE_HEIGHT, text, width, COLOUR_TEXT);
}

static void draw_row(int index, int y, int width)
{
    const struct display_mode *mode = &screen.modes[index];
    bool is_selected = index == screen.selected;
    char text[64];
    if (is_mode(*mode))
        snprintf(text, sizeof(text), "%d x %d%s", mode->width, mode->height,
                 is_same_mode(*mode, screen.status.best) ? " (recommended)" : "");
    else
        snprintf(text, sizeof(text), "Automatic");
    if (is_selected)
        fill(1, y, width - 2, ROW_HEIGHT, screen.can_change ? COLOUR_SELECTION : COLOUR_SHADE);
    draw_line(&font_regular, 6, y + 1, text, width - 10,
              is_selected ? COLOUR_SELECTED : screen.can_change ? COLOUR_TEXT : COLOUR_SHADE);
}

static void draw_list(void)
{
    struct area list = list_area(), before = drawn_area();
    scrollbar_draw(&screen.bar, bar_area());
    fill(list.x, list.y, list.width, list.height, COLOUR_PAPER);
    draw_sunken(list.x, list.y, list.width, list.height);
    draw_only((struct area){ list.x + 1, list.y + 1, list.width - 2, list.height - 2 });
    draw_moved(list.x, list.y);
    for (int i = 0; i < ROW_COUNT && screen.bar.position + i < screen.count; i++)
        draw_row(screen.bar.position + i, 1 + i * ROW_HEIGHT, list.width);
    draw_moved(-list.x, -list.y);
    set_drawn_area(before);
}

/* What the user has to know about changing the resolution. */
static const char *note(void)
{
    if (screen.needs_restart)
        return "The chosen resolution will be used after a restart of the computer.";
    if (screen.status.can_change)
        return screen.is_installed ? "" : "inFlux is not installed, so a restart brings back the "
                                          "usual settings.";
    if (screen.can_change)
        return "With this graphics card, another resolution takes a restart of the computer.";
    if (!screen.is_installed)
        return "The resolution can only be changed once inFlux is installed on a disk, and a "
               "restart brings back the other settings.";
    return "The resolution cannot be changed, as the settings of the boot loader are missing.";
}

static void draw_label(int y, const char *text)
{
    draw_line(&font_regular, MARGIN, y, text, CONTROL_X - MARGIN, COLOUR_TEXT);
}

static void draw_swatch(struct area area, uint32_t colour, bool is_chosen)
{
    fill(area.x, area.y, area.width, area.height, colour);
    draw_sunken(area.x, area.y, area.width, area.height);
    if (is_chosen)
        draw_outline(area.x - 3, area.y - 3, area.width + 6, area.height + 6, COLOUR_OUTLINE);
}

static void draw(void)
{
    bool can_apply = screen.can_change && is_changed();
    draw_status();
    draw_label(list_area().y + 2, "Resolution:");
    draw_list();
    button_draw(button_area(APPLY_BUTTON), "Apply", true,
                can_apply && buttons.pressed == APPLY_BUTTON, can_apply);
    draw_note(note_y(), note(), PAGE_WIDTH - 2 * MARGIN, NOTE_LINES);

    draw_label(scale_area(1).y, "Size:");
    int scale = usable_scale(screen.status.now, screen.preferences.scale);
    for (int i = 1; i <= MAX_DISPLAY_SCALE; i++)
        option_draw(scale_area(i).x, scale_area(i).y, scale_names[i - 1], i == scale,
                    is_possible(i));
    struct area antialiasing = antialiasing_area();
    checkbox_draw(antialiasing.x, antialiasing.y, "Anti-aliasing",
                  screen.preferences.antialiasing, true);

    draw_label(tint_area(0).y, "Tint:");
    for (int i = 0; i < TINT_COUNT; i++)
        option_draw(tint_area(i).x, tint_area(i).y, tint_names[i], i == screen.preferences.tint,
                    true);

    draw_label(selection_area(0).y + 2, "Selection:");
    draw_label(swatch_area(0).y + 2, "Background:");
    for (int i = 0; i < COLOUR_COUNT; i++) {
        draw_swatch(selection_area(i), colours[i], colours[i] == screen.preferences.selection);
        draw_swatch(swatch_area(i), colours[i], !screen.preferences.has_wallpaper &&
                                                colours[i] == screen.preferences.background);
    }
    checkbox_draw(wallpaper_area().x, wallpaper_area().y + 5, "Show the wallpaper",
                  screen.preferences.has_wallpaper, true);
    button_draw(button_area(CHOOSE_BUTTON), "Choose...", false,
                buttons.pressed == CHOOSE_BUTTON, true);
}

/* --- Input ----------------------------------------------------------------- */

static void handle_key(const struct key *key)
{
    if (!screen.can_change)
        return;
    switch (key->code) {
    case KEY_UP:
        select_row(screen.selected - 1);
        break;
    case KEY_DOWN:
        select_row(screen.selected + 1);
        break;
    case KEY_HOME:
        select_row(0);
        break;
    case KEY_END:
        select_row(screen.count - 1);
        break;
    case KEY_ESCAPE:
        select_chosen();
        break;
    case KEY_ENTER:
        apply();
        break;
    }
}

static void handle_pointer(const struct pointer *pointer)
{
    if (!screen.bar.dragging && buttons_pointer(&buttons, pointer))
        return;
    int before = screen.bar.position;
    if (scrollbar_pointer(&screen.bar, bar_area(), pointer)) {
        if (screen.bar.position != before)
            page_changed();
        return;
    }
    struct area list = list_area();
    bool is_in_list = area_contains(list, pointer->x, pointer->y);
    if (pointer->action != POINTER_PRESSED || pointer->button != BUTTON_LEFT)
        return;
    int row = screen.bar.position + (pointer->y - list.y - 1) / ROW_HEIGHT;
    if (is_in_list && screen.can_change && row < screen.count) {
        select_row(row);
        if (pointer->twice)
            apply();
        return;
    }
    for (int i = 1; i <= MAX_DISPLAY_SCALE; i++) {
        if (area_contains(scale_area(i), pointer->x, pointer->y))
            set_scale(i);
    }
    if (area_contains(antialiasing_area(), pointer->x, pointer->y))
        toggle_antialiasing();
    for (int i = 0; i < TINT_COUNT; i++) {
        if (area_contains(tint_area(i), pointer->x, pointer->y))
            set_tint(i);
    }
    for (int i = 0; i < COLOUR_COUNT; i++) {
        if (area_contains(selection_area(i), pointer->x, pointer->y))
            set_selection(colours[i]);
        if (area_contains(swatch_area(i), pointer->x, pointer->y))
            set_background(colours[i], false); /* it could not be seen behind the wallpaper */
    }
    if (area_contains(wallpaper_area(), pointer->x, pointer->y))
        set_background(screen.preferences.background, !screen.preferences.has_wallpaper);
}

/* --- The page -------------------------------------------------------------- */

static void start(void)
{
    struct display_mode boot_mode;
    load_display_preferences(&screen.preferences);
    screen.is_installed = is_installed();
    display_status(&screen.status);
    screen.can_change = screen.status.can_change;
    if (!screen.can_change && screen.is_installed && get_boot_mode(&boot_mode) == 0) {
        screen.can_change = true;
        if (is_mode(screen.preferences.trial))
            screen.needs_restart = true;
        else
            screen.preferences.mode = boot_mode; /* somebody may have changed it there */
    }
    screen.count = 1;
    while (screen.count <= MAX_MODES &&
           display_mode((unsigned)screen.count - 1, &screen.modes[screen.count]) == 1)
        screen.count++;
    screen.bar = (struct scrollbar){ .total = screen.count, .visible = ROW_COUNT };
    select_chosen();
}

const struct page display_page = {
    .name = "display",
    .title = "Display",
    .icon = ICON_DISPLAY,
    .start = start,
    .height = page_height,
    .update = refresh,
    .draw = draw,
    .key = handle_key,
    .pointer = handle_pointer,
};
