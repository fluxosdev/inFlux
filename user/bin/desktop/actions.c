#include <sound.h>

#include "desktop.h"

/* What the menus and the dock have in common. */

static void start(struct window *window, const char *program)
{
    char *const arguments[] = { (char *)program, NULL };
    launch(window, arguments);
}

void action_files(struct window *window)
{
    start(window, "files");
}

void action_terminal(struct window *window)
{
    char *const arguments[] = { "terminal", "-d", (char *)home_directory(), NULL };
    launch(window, arguments);
}

void action_browser(struct window *window)
{
    start(window, "browser");
}

void action_editor(struct window *window)
{
    start(window, "editor");
}

void action_paint(struct window *window)
{
    start(window, "paint");
}

void action_audio_player(struct window *window)
{
    start(window, "audioplayer");
}

void action_disks(struct window *window)
{
    start(window, "disks");
}

void action_settings(struct window *window)
{
    start(window, "settings");
}

void action_processes(struct window *window)
{
    start(window, "taskmanager");
}

void action_about(struct window *window)
{
    start(window, "about");
}

void action_gears(struct window *window)
{
    start(window, "gears");
}

void action_minesweeper(struct window *window)
{
    start(window, "minesweeper");
}

void action_install(struct window *window)
{
    start(window, "installer");
}

void play_startup_sound(void)
{
    struct sound_preferences preferences;
    load_sound_preferences(&preferences);
    if (!preferences.has_startup_sound)
        return;
    /* Without a sound card this ends with a message that nobody sees. */
    char *const arguments[] = { "play", "/usr/share/sounds/startup.wav", NULL };
    launch(NULL, arguments);
}

bool finish_trial(void)
{
    struct display_preferences preferences;
    load_display_preferences(&preferences);
    if (!is_mode(preferences.trial))
        return false;
    char *const arguments[] = { "settings", "--finish-trial", NULL };
    launch(NULL, arguments);
    return true;
}

static void use_power(enum power_action action)
{
    char message[128];
    int error = power(action); /* this only returns if it fails */
    snprintf(message, sizeof(message), "The computer cannot be %s: %s.",
             action == POWER_OFF ? "switched off" : "restarted", error_text(error));
    dialog_error(NULL, message);
}

static void shut_down(struct window *window, const char *input)
{
    (void)window, (void)input;
    use_power(POWER_OFF);
}

static void restart(struct window *window, const char *input)
{
    (void)window, (void)input;
    use_power(POWER_RESTART);
}

void action_shut_down(struct window *window)
{
    if (programs_are_modified())
        dialog_ask(NULL, "Shut Down", "There are changes that have not been saved. "
                   "Shut down anyway?", NULL, "Shut Down", shut_down);
    else
        shut_down(window, NULL);
}

void action_restart(struct window *window)
{
    if (programs_are_modified())
        dialog_ask(NULL, "Restart", "There are changes that have not been saved. "
                   "Restart anyway?", NULL, "Restart", restart);
    else
        restart(window, NULL);
}
