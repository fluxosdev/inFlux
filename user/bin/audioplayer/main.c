#include <gui.h>

#include "player.h"

/* Audio Player: open a WAV file from the window, File Manager or the command line. */

#define WIDTH     400
#define HEIGHT    156
#define MARGIN    10
#define PROGRESS_Y 77
#define BUTTON_WIDTH 84

enum player_state { STOPPED, STARTING, PLAYING, PAUSING, PAUSED, RESUMING, FINISHED, FAILED };
enum { OPEN_FILE, TOGGLE_PLAYBACK, STOP_PLAYBACK, BUTTON_COUNT };

static struct application application;
static struct {
    struct window window;
    char path[PATH_MAX];
    enum player_state state;
    uint64_t position, duration, started; /* milliseconds */
    int worker, command;
    int held, pressed;
} player = { .held = -1, .pressed = -1 };

static bool is_running(void)
{
    return player.state == PLAYING || player.state == PAUSING;
}

static void redraw_position(void)
{
    window_area_changed(&player.window, (struct area){ 0, PROGRESS_Y, WIDTH, 38 });
}

static void set_state(enum player_state state)
{
    player.state = state;
    application.frame = is_running() ? redraw_position : NULL;
    window_changed(&player.window);
}

static void close_worker(void)
{
    close(player.command);
    close(application.files[0]);
    application.file_count = 0;
    player.worker = 0;
}

/* Stop immediately, and wait for the card to be released before opening another file. */
static void stop_worker(void)
{
    int pid = player.worker;
    if (!pid)
        return;
    if (try_wait(pid, NULL) == 0) {
        kill_process(pid);
        wait(pid, NULL);
    }
    close_worker();
}

static void playback_failed(const char *problem)
{
    set_state(FAILED);
    dialog_error(&player.window, problem);
}

static void receive_reply(void)
{
    /* A window event may have closed or replaced the pipe since the wait in gui_run. */
    uint64_t ready;
    if (!application.file_count ||
        wait_files(application.files, application.file_count, &ready, 0) <= 0)
        return;
    struct playback_reply reply;
    if (read(application.files[0], &reply, sizeof(reply)) != (int64_t)sizeof(reply)) {
        close_worker();
        playback_failed("Playback ended unexpectedly.");
        return;
    }

    switch (reply.event) {
    case PLAYBACK_STARTED:
        player.duration = reply.duration;
        player.position = reply.position;
        player.started = uptime();
        set_state(PLAYING);
        break;
    case PLAYBACK_PAUSED:
        player.position = reply.position;
        set_state(PAUSED);
        break;
    case PLAYBACK_FINISHED:
        close_worker();
        player.position = player.duration;
        set_state(FINISHED);
        break;
    case PLAYBACK_ERROR:
        close_worker();
        playback_failed(reply.problem);
        break;
    }
}

static void start_playback(void)
{
    stop_worker();
    player.position = player.duration = 0;
    int commands[2], replies[2];
    int error = pipe(commands);
    if (error) {
        playback_failed(error_text(error));
        return;
    }
    error = pipe(replies);
    if (error) {
        close(commands[0]);
        close(commands[1]);
        playback_failed(error_text(error));
        return;
    }

    char *const arguments[] = { PLAYER_PROGRAM, PLAYER_WORKER, player.path, NULL };
    int pid = spawn("/bin/" PLAYER_PROGRAM, arguments,
                    (const int[]){ commands[0], replies[1], STDERR });
    close(commands[0]);
    close(replies[1]);
    if (pid < 0) {
        close(commands[1]);
        close(replies[0]);
        playback_failed(error_text(pid));
        return;
    }

    player.worker = pid;
    player.command = commands[1];
    application.files[0] = replies[0];
    application.file_count = 1;
    set_state(STARTING);
}

static void open_track(const char *directory, const char *input)
{
    if (!input[0])
        return;
    char path[PATH_MAX];
    int length = input[0] == '/' ? snprintf(path, sizeof(path), "%s", input)
                                 : snprintf(path, sizeof(path), "%s%s%s", directory,
                                            strcmp(directory, "/") == 0 ? "" : "/", input);
    if (length >= PATH_MAX) {
        dialog_error(&player.window, error_text(-ENAMETOOLONG));
        return;
    }
    strcpy(player.path, path);
    start_playback();
}

static void open_path(struct window *window, const char *input)
{
    (void)window;
    open_track(home_directory(), input);
}

static bool can_toggle(void)
{
    return player.path[0] && player.state != STARTING &&
           player.state != PAUSING && player.state != RESUMING;
}

static void use_button(int button)
{
    switch (button) {
    case OPEN_FILE:
        dialog_ask(&player.window, "Open Audio", "Path of the WAV file to open", "",
                   "Open", open_path);
        break;
    case TOGGLE_PLAYBACK:
        if (!can_toggle())
            break;
        if (!player.worker) {
            start_playback();
        } else if (!write_all(player.command, "p", 1)) {
            set_state(player.state == PLAYING ? PAUSING : RESUMING);
        }
        break;
    case STOP_PLAYBACK:
        if (player.worker) {
            stop_worker();
            player.position = 0;
            set_state(STOPPED);
        }
        break;
    }
}

static struct area button_area(int button)
{
    int right = WIDTH - MARGIN - BUTTON_WIDTH;
    int x = button == OPEN_FILE ? MARGIN : button == STOP_PLAYBACK ? right : right - BUTTON_WIDTH - 6;
    return (struct area){ x, 120, BUTTON_WIDTH, 26 };
}

static void draw(struct window *window, int width, int height)
{
    (void)window;
    static const char *const states[] = {
        [STOPPED] = "Stopped",
        [STARTING] = "Opening...",
        [PLAYING] = "Playing",
        [PAUSING] = "Pausing...",
        [PAUSED] = "Paused",
        [RESUMING] = "Resuming...",
        [FINISHED] = "Finished",
        [FAILED] = "Playback failed",
    };

    fill(0, 0, width, height, COLOUR_FACE);
    int inner_width = WIDTH - 2 * MARGIN;
    fill(MARGIN, MARGIN, inner_width, 56, COLOUR_PAPER);
    draw_sunken(MARGIN, MARGIN, inner_width, 56);
    draw_icon(ICON_SOUND, ICON_LARGE, MARGIN + 10, 22, player.path[0]);
    char name[PATH_MAX];
    const char *track = player.path[0] ? base_name(player.path) : "No file open";
    shorten_text(&font_bold, track, WIDTH - 84, name, sizeof(name));
    draw_text(&font_bold, 64, 19, name, strlen(name), COLOUR_TEXT);
    if (player.path[0]) {
        const char *state = states[player.state];
        draw_text(&font_regular, 64, 40, state, strlen(state), COLOUR_TEXT);
    }

    uint64_t position = player.position + (is_running() ? uptime() - player.started : 0);
    if (position > player.duration)
        position = player.duration;
    int progress = player.duration ? (int)(position * (inner_width - 2) / player.duration) : 0;
    draw_sunken(MARGIN, PROGRESS_Y, inner_width, 12);
    fill(MARGIN + 1, PROGRESS_Y + 1, inner_width - 2, 10, COLOUR_PAPER);
    fill(MARGIN + 1, PROGRESS_Y + 1, progress, 10, COLOUR_SELECTION);
    uint64_t elapsed = position / 1000, total = player.duration / 1000;
    char time[48];
    snprintf(time, sizeof(time), "%lu:%02lu / %lu:%02lu",
             elapsed / 60, elapsed % 60, total / 60, total % 60);
    if (player.path[0])
        draw_text(&font_regular, MARGIN, 94, time, strlen(time), COLOUR_TEXT);

    const char *toggle = is_running() ? "Pause" : player.state == PAUSED ? "Resume" : "Play";
    button_draw(button_area(OPEN_FILE), "Open...", false, player.pressed == OPEN_FILE, true);
    button_draw(button_area(TOGGLE_PLAYBACK), toggle, true,
                player.pressed == TOGGLE_PLAYBACK && can_toggle(), can_toggle());
    button_draw(button_area(STOP_PLAYBACK), "Stop", false,
                player.pressed == STOP_PLAYBACK && player.worker, player.worker != 0);
}

static void handle_key(struct window *window, const struct key *key)
{
    (void)window;
    switch (key->code) {
    case CTRL('O'): use_button(OPEN_FILE); break;
    case ' ':
    case KEY_ENTER: use_button(TOGGLE_PLAYBACK); break;
    case KEY_ESCAPE: use_button(STOP_PLAYBACK); break;
    }
}

static void handle_pointer(struct window *window, const struct pointer *pointer)
{
    int button = -1;
    for (int i = 0; i < BUTTON_COUNT && pointer->action != POINTER_LEFT; i++) {
        if (area_contains(button_area(i), pointer->x, pointer->y))
            button = i;
    }
    bool left = pointer->button == BUTTON_LEFT;
    if (pointer->action == POINTER_PRESSED && left)
        player.held = button;
    int pressed = (pointer->held & BUTTON_LEFT) && button == player.held ? button : -1;
    if (pressed != player.pressed) {
        player.pressed = pressed;
        window_changed(window);
    }
    if (pointer->action == POINTER_RELEASED && left) {
        int held = player.held;
        player.held = -1;
        if (held == button)
            use_button(button);
    }
}

static void closed(struct window *window)
{
    (void)window;
    stop_worker();
}

static const struct window_type window_type = {
    .draw = draw,
    .key = handle_key,
    .pointer = handle_pointer,
    .closed = closed,
};

int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], PLAYER_WORKER) == 0)
        return play_track(argv[2]);
    if (argc > 2) {
        fdprintf(STDERR, "Usage: audioplayer [file.wav]\n");
        return 1;
    }

    char directory[PATH_MAX];
    int error = getcwd(directory, sizeof(directory));
    chdir("/");
    gui_start(PLAYER_PROGRAM);
    application = (struct application){ .ready = receive_reply, .frame_interval = 200 };
    window_open(&player.window, &window_type, WIDTH, HEIGHT, "Audio Player", NULL);
    if (argc == 2) {
        if (error < 0 && argv[1][0] != '/')
            dialog_error(&player.window, error_text(error));
        else
            open_track(directory, argv[1]);
    }
    gui_run(&application);
    return 0;
}
