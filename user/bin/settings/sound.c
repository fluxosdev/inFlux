#include "settings.h"

#include <sound.h>

/*
 * The page for the sound. It shows the sound card with its outputs, and the volume. Changes can be
 * heard at once, and are kept for the next start in a file; see user/lib/sound.c.
 */

#define SLIDER_X      70
#define PERCENT_WIDTH 48
#define SWITCH_HEIGHT 24
#define KEY_STEP      5 /* percent, for keys and the wheel */

/* From the top. */
enum { SWITCH_MUTE, SWITCH_STARTUP, SWITCH_COUNT };

static const char *const switch_names[SWITCH_COUNT] = {
    [SWITCH_MUTE] = "Mute",
    [SWITCH_STARTUP] = "Play a sound when the desktop starts",
};

static struct {
    bool has_card;
    bool is_kept; /* after a restart */
    struct sound_info card;
    struct sound_preferences preferences;
    bool is_changed; /* the preferences have not been saved yet */
    struct slider slider;
    bool is_testing;
} sound;

/* --- Places ---------------------------------------------------------------- */

static struct area card_area(void)
{
    int lines = 1 + (sound.has_card ? sound.card.output_count : 0);
    int height = lines * LINE_HEIGHT + 2 * MARGIN;
    return (struct area){ 0, 0, PAGE_WIDTH,
                          height < MIN_HEADER_HEIGHT ? MIN_HEADER_HEIGHT : height };
}

static struct area slider_area(void)
{
    return (struct area){ SLIDER_X, card_area().height + MARGIN + 4,
                          PAGE_WIDTH - SLIDER_X - PERCENT_WIDTH - MARGIN, SLIDER_HEIGHT };
}

static struct area switch_area(int index)
{
    return (struct area){ MARGIN,
                          slider_area().y + SLIDER_HEIGHT + MARGIN + 4 + index * SWITCH_HEIGHT,
                          PAGE_WIDTH - 2 * MARGIN, SWITCH_HEIGHT };
}

static struct area button_area(int button)
{
    (void)button;
    struct area last = switch_area(SWITCH_COUNT - 1);
    return (struct area){ PAGE_WIDTH - MARGIN - BUTTON_WIDTH, last.y + last.height + MARGIN,
                          BUTTON_WIDTH, BUTTON_HEIGHT };
}

static int page_height(void)
{
    struct area button = button_area(0);
    return button.y + button.height + MARGIN;
}

/* --- The settings ---------------------------------------------------------- */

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
    page_changed();
}

static void update(void)
{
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
        page_changed();
    }
    save();
}

static void tested(struct window *window, const char *errors)
{
    sound.is_testing = false;
    if (!window)
        return;
    page_changed();
    if (errors[0])
        dialog_error(window, errors);
}

static void test(int button)
{
    (void)button;
    if (!sound.has_card || sound.is_testing)
        return;
    char *const arguments[] = { "play", "/usr/share/sounds/startup.wav", NULL };
    int error = task_start(arguments, settings_window(), tested);
    sound.is_testing = !error;
    page_changed();
    if (error)
        complain_about("The sound cannot be played", error);
}

static struct buttons buttons = {
    .count = 1,
    .area = button_area,
    .clicked = test,
    .used = -1,
    .pressed = -1,
};

/* --- Drawing --------------------------------------------------------------- */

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
    draw_line(&font_regular, x, y, text, PAGE_WIDTH - x - MARGIN,
              state == SOUND_OUTPUT_EMPTY || state == SOUND_OUTPUT_OFF ? COLOUR_SHADE
                                                                       : COLOUR_TEXT);
}

static void draw_card(void)
{
    struct area area = card_area();
    int x = HEADER_TEXT_X, y = MARGIN, width = PAGE_WIDTH - x - MARGIN;
    draw_header(area.height, ICON_SOUND, sound.has_card);
    if (!sound.has_card) {
        draw_line(&font_regular, x, (area.height - TEXT_HEIGHT) / 2, "There is no sound card.",
                  width, COLOUR_TEXT);
        return;
    }
    const char *maker = sound.card.maker[0] ? sound.card.maker : "Sound chip";
    char number[16];
    snprintf(number, sizeof(number), "%04x:%04x", sound.card.chip >> 16,
             sound.card.chip & 0xFFFF);
    int maker_width = text_width(&font_bold, maker, strlen(maker)) + 10;
    draw_line(&font_bold, x, y, maker, width, COLOUR_TEXT);
    draw_line(&font_regular, x + maker_width, y, number, width - maker_width, COLOUR_TEXT);
    for (int i = 0; i < sound.card.output_count; i++)
        draw_output(i, x, y + (i + 1) * LINE_HEIGHT);
}

static void draw(void)
{
    draw_card();

    struct area slider = slider_area(), button = button_area(0);
    int text_y = slider.y + (slider.height - TEXT_HEIGHT) / 2;
    draw_line(&font_regular, MARGIN, text_y, "Volume:", SLIDER_X - MARGIN,
              sound.has_card ? COLOUR_TEXT : COLOUR_SHADE);
    slider_draw(&sound.slider, slider, sound.has_card);
    if (sound.has_card) {
        char percent[16];
        snprintf(percent, sizeof(percent), "%d %%", sound.slider.value);
        draw_line(&font_regular,
                  PAGE_WIDTH - MARGIN - text_width(&font_regular, percent, strlen(percent)),
                  text_y, percent, PERCENT_WIDTH,
                  sound.card.settings.is_muted ? COLOUR_SHADE : COLOUR_TEXT);
    }
    for (int i = 0; i < SWITCH_COUNT; i++) {
        struct area area = switch_area(i);
        checkbox_draw(area.x, area.y, switch_names[i], is_on(i), sound.has_card);
    }
    if (sound.has_card && !sound.is_kept)
        draw_note(button.y - 2, "inFlux is not installed, so a restart brings back the usual "
                  "settings.", button.x - 2 * MARGIN, 2);
    button_draw(button, "Test", true, buttons.pressed == 0 && !sound.is_testing,
                sound.has_card && !sound.is_testing);
}

/* --- Input ----------------------------------------------------------------- */

static void handle_key(const struct key *key)
{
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
        test(0);
        break;
    }
}

static void handle_pointer(const struct pointer *pointer)
{
    if (!sound.has_card || (!sound.slider.dragging && buttons_pointer(&buttons, pointer)))
        return;
    if (slider_pointer(&sound.slider, slider_area(), pointer)) {
        set_volume(sound.slider.value);
        page_changed();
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

/* --- The page -------------------------------------------------------------- */

static void start(void)
{
    load_sound_preferences(&sound.preferences);
    sound.has_card = sound_info(&sound.card) == 0;
    sound.is_kept = is_installed();
    if (sound.has_card)
        sound.preferences.settings = sound.card.settings;
    sound.slider = (struct slider){ .max = SOUND_MAX_VOLUME,
                                    .value = sound.preferences.settings.volume };
}

const struct page sound_page = {
    .name = "sound",
    .title = "Sound",
    .icon = ICON_SOUND,
    .start = start,
    .height = page_height,
    .update = update,
    .draw = draw,
    .key = handle_key,
    .pointer = handle_pointer,
    .leave = save,
};
