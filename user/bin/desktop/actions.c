#include "desktop.h"

/* What the menus and the dock have in common. */

void action_files(struct window *window)
{
    (void)window;
    files_open("/");
}

void action_terminal(struct window *window)
{
    (void)window;
    terminal_open_shell("/");
}

static void use_power(enum power_action action)
{
    char message[128];
    int error = power(action); /* this only returns if it fails */
    snprintf(message, sizeof(message), "The computer cannot be %s: %s.",
             action == POWER_OFF ? "switched off" : "restarted", error_text(error));
    dialog_error(NULL, message);
}

void action_shut_down(struct window *window)
{
    (void)window;
    use_power(POWER_OFF);
}

void action_restart(struct window *window)
{
    (void)window;
    use_power(POWER_RESTART);
}
