#include <gui.h>
#include <sound.h>

/*
 * A window for the settings of the sound: sound
 *
 * It shows the sound card with its outputs, and the volume. Changes can be heard at once, and are
 * kept for the next start in a file; see user/lib/sound.c. There is only one such window.
 */

#define MARGIN        10
#define WIDTH         380
#define LINE_HEIGHT   18
#define SLIDER_X      70
#define PERCENT_WIDTH 48
#define SWITCH_HEIGHT 24
#define BUTTON_WIDTH  84
#define BUTTON_HEIGHT 26
#define KEY_STEP      5 /* percent, for keys and the wheel */

/* From the top. */
enum { SWITCH_MUTE, SWITCH_STARTUP, SWITCH_COUNT };

static const char *const switch_names[SWITCH_COUNT] = {
    [SWITCH_MUTE] = "Mute",
    [SWITCH_STARTUP] = "Play a sound when the desktop starts",
};

static struct {
    struct window window;
    bool is_open;
    bool has_card;
    bool is_kept; /* inFlux runs from a disk, and not from the CD, so files are still there later */
    struct sound_info card;
    struct sound_preferences preferences;
    bool is_changed; /* the preferences have not been saved yet */
    struct slider slider;
    bool is_testing;
    bool is_used, is_pressed; /* the button */
} sound;

/* --- Places ---------------------------------------------------------------- */

static struct area card_area(void)
{
    int lines = 1 + (sound.has_card ? sound.card.output_count : 0);
    int height = lines * LINE_HEIGHT + 2 * MARGIN;
    return (struct area){ 0, 0, WIDTH, height < 52 ? 52 : height };
}

static struct area slider_area(void)
{
    return (struct area){ SLIDER_X, card_area().height + MARGIN + 4,
                          WIDTH - SLIDER_X - PERCENT_WIDTH - MARGIN, SLIDER_HEIGHT };
}

static struct area switch_area(int index)
{
    return (struct area){ MARGIN,
                          slider_area().y + SLIDER_HEIGHT + MARGIN + 4 + index * SWITCH_HEIGHT,
                          WIDTH - 2 * MARGIN, SWITCH_HEIGHT };
}

static struct area button_area(void)
{
    struct area last = switch_area(SWITCH_COUNT - 1);
    return (struct area){ WIDTH - MARGIN - BUTTON_WIDTH, last.y + last.height + MARGIN,
                          BUTTON_WIDTH, BUTTON_HEIGHT };
}

static int content_height(void)
{
    struct area button = button_area();
    return button.y + button.height + MARGIN;
}

/* --- The settings ---------------------------------------------------------- */

static void complain_about(const char *what, int error)
{
    char message[128];
    snprintf(message, sizeof(message), "%s: %s.", what, error_text(error));
    dialog_error(sound.is_open ? &sound.window : NULL, message);
}

static void save(void)
{
    if (!sound.is_changed)
        return;
    sound.is_changed = false; /* also if it fails, as the user should not be told all the time */
    int error = save_sound_preferences(&sound.preferences);
    if (error)
        complain_about("The settings cannot be saved", error);
}

/* Look at the card again, as something can have been plugged in. */
static void refresh(void)
{
    static struct sound_info card;
    if (!sound.has_card || sound_info(&card) || memcmp(&card, &sound.card, sizeof(card)) == 0)
        return;
    memcpy(&sound.card, &card, sizeof(card));
    sound.preferences.settings = card.settings;
    if (!sound.slider.dragging)
        sound.slider.value = card.settings.volume;
    window_changed(&sound.window);
}

static void update(void)
{
    if (!sound.is_open)
        return;
    refresh();
    if (!sound.slider.dragging)
        save();
}

static void apply(int volume, bool is_muted)
{
    struct sound_settings settings = { .volume = volume, .is_muted = is_muted };
    int error = configure_sound(&settings);
    if (error) {
        complain_about("The volume cannot be changed", error);
        return;
    }
    sound.is_changed = true;
    refresh();
}

/* Whoever moves the slider wants to hear something. */
static void set_volume(int volume)
{
    volume = volume < 0 ? 0 : volume > SOUND_MAX_VOLUME ? SOUND_MAX_VOLUME : volume;
    const struct sound_settings *settings = &sound.card.settings;
    if (volume != settings->volume || settings->is_muted)
        apply(volume, false);
}

static bool is_on(int index)
{
    return index == SWITCH_MUTE ? sound.card.settings.is_muted
                                : sound.preferences.has_startup_sound;
}

static void use_switch(int index)
{
    if (index == SWITCH_MUTE) {
        apply(sound.card.settings.volume, !sound.card.settings.is_muted);
    } else {
        sound.preferences.has_startup_sound = !sound.preferences.has_startup_sound;
        sound.is_changed = true;
        window_changed(&sound.window);
    }
    save();
}

static void tested(struct window *window, const char *errors)
{
    sound.is_testing = false;
    if (!window)
        return;
    window_changed(window);
    if (errors[0])
        dialog_error(window, errors);
}

static void test(void)
{
    if (!sound.has_card || sound.is_testing)
        return;
    char *const arguments[] = { "play", "/usr/share/sounds/startup.wav", NULL };
    int error = task_start(arguments, &sound.window, tested);
    sound.is_testing = !error;
    window_changed(&sound.window);
    if (error)
        complain_about("The sound cannot be played", error);
}

/* --- Drawing --------------------------------------------------------------- */

static void draw_line(const struct font *font, int x, int y, const char *text, uint32_t colour)
{
    draw_text(font, x, y, text, strlen(text), colour);
}

static void draw_output(int index, int x, int y)
{
    static const char *const kinds[] = {
        [SOUND_LINE_OUT] = "Line out",
        [SOUND_SPEAKER] = "Speaker",
        [SOUND_HEADPHONES] = "Headphones",
    };
    static const char *const states[] = {
        [SOUND_OUTPUT_UNKNOWN] = "",
        [SOUND_OUTPUT_EMPTY] = ": nothing plugged in",
        [SOUND_OUTPUT_READY] = ": plugged in",
        [SOUND_OUTPUT_OFF] = ": off, because of the headphones",
    };
    /* There can be several of the same kind, for example for more than two speakers. */
    int number = 0, count = 0;
    for (int i = 0; i < sound.card.output_count; i++) {
        bool is_same = sound.card.outputs[i].kind == sound.card.outputs[index].kind;
        count += is_same;
        number += is_same && i <= index;
    }
    char text[64], suffix[16] = "";
    enum sound_output_kind kind = sound.card.outputs[index].kind;
    enum sound_output_state state = sound.card.outputs[index].state;
    if (count > 1)
        snprintf(suffix, sizeof(suffix), " %d", number);
    bool is_built_in = kind == SOUND_SPEAKER && state == SOUND_OUTPUT_READY;
    snprintf(text, sizeof(text), "%s%s%s", kinds[kind], suffix,
             is_built_in ? ": built in" : states[state]);
    draw_line(&font_regular, x, y, text,
              state == SOUND_OUTPUT_EMPTY || state == SOUND_OUTPUT_OFF ? COLOUR_SHADE
                                                                       : COLOUR_TEXT);
}

static void draw_card(void)
{
    struct area area = card_area();
    int x = 56, y = MARGIN;
    fill(area.x, area.y, area.width, area.height, COLOUR_PAPER);
    draw_sunken(area.x, area.y, area.width, area.height);
    draw_icon(ICON_SOUND, ICON_LARGE, 12, 10, sound.has_card);
    if (!sound.has_card) {
        draw_line(&font_regular, x, (area.height - TEXT_HEIGHT) / 2, "There is no sound card.",
                  COLOUR_TEXT);
        return;
    }
    const char *maker = sound.card.maker[0] ? sound.card.maker : "Sound chip";
    char number[16];
    snprintf(number, sizeof(number), "%04x:%04x", sound.card.chip >> 16,
             sound.card.chip & 0xFFFF);
    draw_line(&font_bold, x, y, maker, COLOUR_TEXT);
    draw_line(&font_regular, x + text_width(&font_bold, maker, strlen(maker)) + 10, y, number,
              COLOUR_TEXT);
    for (int i = 0; i < sound.card.output_count; i++)
        draw_output(i, x, y + (i + 1) * LINE_HEIGHT);
}

static void draw(struct window *window, int width, int height)
{
    (void)window;
    fill(0, 0, width, height, COLOUR_FACE);
    draw_card();

    struct area slider = slider_area(), button = button_area();
    int text_y = slider.y + (slider.height - TEXT_HEIGHT) / 2;
    draw_line(&font_regular, MARGIN, text_y, "Volume:", sound.has_card ? COLOUR_TEXT
                                                                       : COLOUR_SHADE);
    slider_draw(&sound.slider, slider, sound.has_card);
    if (sound.has_card) {
        char percent[16];
        snprintf(percent, sizeof(percent), "%d %%", sound.slider.value);
        draw_line(&font_regular,
                  WIDTH - MARGIN - text_width(&font_regular, percent, strlen(percent)), text_y,
                  percent, sound.card.settings.is_muted ? COLOUR_SHADE : COLOUR_TEXT);
    }
    for (int i = 0; i < SWITCH_COUNT; i++) {
        struct area area = switch_area(i);
        checkbox_draw(area.x, area.y, switch_names[i], is_on(i), sound.has_card);
    }
    if (sound.has_card && !sound.is_kept) {
        draw_line(&font_regular, MARGIN, button.y - 2,
                  "inFlux is not installed, so a restart brings", COLOUR_TEXT);
        draw_line(&font_regular, MARGIN, button.y - 2 + TEXT_HEIGHT, "back the usual settings.",
                  COLOUR_TEXT);
    }
    button_draw(button, "Test", true, sound.is_pressed && !sound.is_testing,
                sound.has_card && !sound.is_testing);
}

/* --- Input ----------------------------------------------------------------- */

static void handle_key(struct window *window, const struct key *key)
{
    (void)window;
    if (!sound.has_card)
        return;
    int volume = sound.card.settings.volume;
    switch (key->code) {
    case KEY_LEFT:
    case KEY_DOWN:
        set_volume(volume - KEY_STEP);
        break;
    case KEY_RIGHT:
    case KEY_UP:
        set_volume(volume + KEY_STEP);
        break;
    case KEY_HOME:
        set_volume(0);
        break;
    case KEY_END:
        set_volume(SOUND_MAX_VOLUME);
        break;
    case 'm':
    case 'M':
        use_switch(SWITCH_MUTE);
        break;
    case KEY_ENTER:
        test();
        break;
    }
}

/* Let the button react to the pointer. Returns whether it is about that. */
static bool use_button(const struct pointer *pointer)
{
    bool is_there = pointer->action != POINTER_LEFT &&
                    area_contains(button_area(), pointer->x, pointer->y);
    bool is_left = pointer->button == BUTTON_LEFT;
    if (pointer->action == POINTER_PRESSED && is_left)
        sound.is_used = is_there;
    bool is_pressed = pointer->held & BUTTON_LEFT && sound.is_used && is_there;
    if (is_pressed != sound.is_pressed)
        window_changed(&sound.window);
    sound.is_pressed = is_pressed;
    if (pointer->action == POINTER_RELEASED && is_left && sound.is_used) {
        sound.is_used = false;
        if (is_there)
            test();
        return true;
    }
    return sound.is_used;
}

static void handle_pointer(struct window *window, const struct pointer *pointer)
{
    if (!sound.has_card || (!sound.slider.dragging && use_button(pointer)))
        return;
    if (slider_pointer(&sound.slider, slider_area(), pointer)) {
        set_volume(sound.slider.value);
        window_changed(window);
        if (!sound.slider.dragging)
            save();
        return;
    }
    if (pointer->action == POINTER_WHEEL)
        set_volume(sound.card.settings.volume - pointer->wheel * KEY_STEP);
    if (pointer->action != POINTER_PRESSED || pointer->button != BUTTON_LEFT)
        return;
    for (int i = 0; i < SWITCH_COUNT; i++) {
        if (area_contains(switch_area(i), pointer->x, pointer->y))
            use_switch(i);
    }
}

/* --- The window ------------------------------------------------------------ */

static void closed(struct window *window)
{
    (void)window;
    sound.is_open = false;
    save();
}

static const struct window_type type = {
    .draw = draw,
    .key = handle_key,
    .pointer = handle_pointer,
    .closed = closed,
};

static bool is_installed(void)
{
    static struct disk_info disk;
    for (unsigned i = 0; disk_info(i, &disk) == 1; i++) {
        if (strcmp(disk.path, "/") == 0)
            return true;
    }
    return false;
}

int main(int argc, char **argv)
{
    (void)argv;
    if (argc > 1) {
        fdprintf(STDERR, "usage: sound\n");
        return 2;
    }
    gui_start("sound");
    if (show_window("sound"))
        return 0;
    load_sound_preferences(&sound.preferences);
    sound.has_card = sound_info(&sound.card) == 0;
    sound.is_kept = is_installed();
    if (sound.has_card)
        sound.preferences.settings = sound.card.settings;
    sound.slider = (struct slider){ .max = SOUND_MAX_VOLUME,
                                    .value = sound.preferences.settings.volume };
    sound.is_open = true;
    window_open(&sound.window, &type, WIDTH, content_height(), "Sound", NULL);
    window_set_identity(&sound.window, "sound");
    gui_run(&(struct application){ .update = update });
    return 0;
}
