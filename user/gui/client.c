#include <desktop_protocol.h>
#include <gui.h>

/* The windows of a program that is not the desktop itself: how it talks to that. */

#define UPDATE_INTERVAL 1000 /* milliseconds */
#define TASKS_INTERVAL  50   /* the same while there are tasks */
#define MAX_MESSAGES    100  /* to handle before drawing */

static const char *program_name;
static int desktop = -1; /* the file to talk to it */
static int desktop_id;   /* the process */
static struct window *windows; /* the newest one first */

/* The last menu, which may still be open. */
static struct window *menu_window; /* or NULL */
static struct menu_item menu_items[MAX_MENU_ITEMS];
static int menu_count;

/* --- Messages -------------------------------------------------------------- */

/* What has arrived while we were waiting for an answer. */
struct queued {
    struct message message;
    struct queued *next;
};

static struct queued *queue;

/* Without the desktop there is nothing left to do, and nowhere to say so. */
static _Noreturn void lose_desktop(void)
{
    fdprintf(STDERR, "%s: the desktop has gone\n", program_name);
    exit(1);
}

static void send(struct message *message, const void *data, size_t length)
{
    static char buffer[MAX_TRANSFER] __attribute__((aligned(16)));
    memcpy(buffer, message, sizeof(*message));
    memcpy(buffer + sizeof(*message), data, length);
    size_t size = sizeof(*message) + length;
    if (write(desktop, buffer, size) != (int64_t)size)
        lose_desktop();
}

static void send_simple(enum message_type type, const struct window *window)
{
    struct message message = { .type = type, .window = window ? window->id : 0 };
    send(&message, NULL, 0);
}

static void send_text(enum message_type type, const struct window *window, const char *text)
{
    struct message message = { .type = type, .window = window ? window->id : 0 };
    send(&message, text, strlen(text));
}

/* Wait for the next message. */
static void receive(struct message *message)
{
    if (read(desktop, message, sizeof(*message)) != sizeof(*message))
        lose_desktop();
}

static bool has_message(void)
{
    uint64_t ready;
    return queue || wait_files(&desktop, 1, &ready, 0) != 0;
}

static void next_message(struct message *message)
{
    if (!queue) {
        receive(message);
        return;
    }
    struct queued *first = queue;
    *message = first->message;
    queue = first->next;
    free(first);
}

/* --- Windows --------------------------------------------------------------- */

static struct window *find_window(int id)
{
    struct window *window = windows;
    while (window && window->id != id)
        window = window->below;
    return window;
}

/* The window that has to be closed before one can be used, or NULL. */
static struct window *find_owned(const struct window *owner)
{
    struct window *window = windows;
    while (window && window->owner != owner)
        window = window->below;
    return window;
}

void window_open(struct window *window, const struct window_type *type, int width, int height,
                 const char *title, struct window *owner)
{
    static int last_id;
    *window = (struct window){
        .type = type,
        .below = windows,
        .frame = { 0, 0, width, height },
        .owner = owner,
        .id = ++last_id,
    };
    snprintf(window->title, sizeof(window->title), "%s", title);
    windows = window;

    struct message message = { .type = MESSAGE_OPEN, .window = window->id };
    message.open.owner = owner ? owner->id : 0;
    message.open.width = width;
    message.open.height = height;
    message.open.is_resizable = type->resized != NULL;
    message.open.min_width = type->min_width;
    message.open.min_height = type->min_height;
    message.open.max_width = type->max_width;
    message.open.max_height = type->max_height;
    message.open.step_x = type->step_x;
    message.open.step_y = type->step_y;
    send(&message, window->title, strlen(window->title));
    window_changed(window);
}

void window_close(struct window *window)
{
    for (struct window *owned; (owned = find_owned(window));)
        window_close(owned);
    tasks_forget(window);
    if (menu_window == window)
        menu_window = NULL;
    struct window **link = &windows;
    while (*link != window)
        link = &(*link)->below;
    *link = window->below;
    send_simple(MESSAGE_CLOSE, window);
    window->type->closed(window);
}

void window_raise(struct window *window)
{
    send_simple(MESSAGE_RAISE, window);
}

void window_set_title(struct window *window, const char *title)
{
    if (strncmp(window->title, title, sizeof(window->title) - 1) == 0)
        return;
    snprintf(window->title, sizeof(window->title), "%s", title);
    send_text(MESSAGE_TITLE, window, window->title);
}

bool window_is_active(const struct window *window)
{
    return window->is_active;
}

void window_area_changed(struct window *window, struct area area)
{
    area = area_intersect(area, window->frame);
    if (area.width > 0)
        areas_add(&window->changed, area);
}

void window_changed(struct window *window)
{
    window_area_changed(window, window->frame);
}

void window_set_modified(struct window *window, bool modified)
{
    struct message message = { .type = MESSAGE_MODIFIED, .window = window->id };
    message.yes = modified;
    send(&message, NULL, 0);
}

void window_set_identity(struct window *window, const char *identity)
{
    send_text(MESSAGE_IDENTITY, window, identity);
}

/* Send a message that gets an answer, and wait for that. */
static int ask(struct message *question, const void *data, size_t length)
{
    struct queued **end = &queue;
    while (*end)
        end = &(*end)->next;
    send(question, data, length);
    for (;;) {
        struct message message;
        receive(&message);
        if (message.type == MESSAGE_ANSWER)
            return message.answer;
        *end = malloc(sizeof(**end));
        if (!*end)
            continue; /* there will be more serious problems than that */
        **end = (struct queued){ .message = message };
        end = &(*end)->next;
    }
}

bool show_window_part(const char *identity, int part)
{
    struct message message = { .type = MESSAGE_SHOW, .part = part };
    return ask(&message, identity, strlen(identity));
}

bool show_window(const char *identity)
{
    return show_window_part(identity, -1);
}

int desktop_configure(const struct display_preferences *preferences)
{
    struct message message = { .type = MESSAGE_CONFIGURE };
    return ask(&message, preferences, sizeof(*preferences));
}

void window_menu(struct window *window, int x, int y, const struct menu_item items[], int count)
{
    struct message_item copies[MAX_MENU_ITEMS] = { 0 };
    if (count > MAX_MENU_ITEMS)
        count = MAX_MENU_ITEMS;
    for (int i = 0; i < count; i++) {
        snprintf(copies[i].text, sizeof(copies[i].text), "%s", items[i].text);
        copies[i].icon = (int)items[i].icon;
        copies[i].is_disabled = items[i].disabled;
        copies[i].is_separated = items[i].separated;
        menu_items[i] = items[i];
    }
    menu_window = window;
    menu_count = count;
    struct message message = { .type = MESSAGE_MENU, .window = window->id };
    message.menu.x = x;
    message.menu.y = y;
    send(&message, copies, (size_t)count * sizeof(copies[0]));
}

/* --- Drawing --------------------------------------------------------------- */

/* Draw a part of a window and send it, in as many messages as it takes. */
static void draw_area(struct window *window, struct area area, bool is_last)
{
    static uint32_t *pixels;
    static size_t room;
    int scale = gui_style().scale;
    size_t row_size = (size_t)area.width * (size_t)(scale * scale); /* in pixels */
    size_t needed = row_size * (size_t)area.height;
    int most = (int)((MAX_TRANSFER - sizeof(struct message)) / (row_size * sizeof(*pixels)));
    if (most == 0) { /* not even one row fits into a message */
        struct area left = area, right = area;
        left.width /= 2;
        right.x += left.width;
        right.width -= left.width;
        draw_area(window, left, false);
        draw_area(window, right, is_last);
        return;
    }
    if (needed > room) {
        free(pixels);
        pixels = malloc(needed * sizeof(*pixels));
        room = pixels ? needed : 0;
    }
    if (!pixels) {
        struct area upper = area, lower = area;
        upper.height /= 2;
        lower.y += upper.height;
        lower.height -= upper.height;
        if (upper.height > 0) {
            draw_area(window, upper, false);
            draw_area(window, lower, is_last);
        }
        return;
    }
    draw_on_scaled(pixels, area.width, area.height, scale);
    draw_within((struct area){ 0, 0, area.width, area.height }, -area.x, -area.y);
    window->type->draw(window, window->frame.width, window->frame.height);

    for (int row = 0; row < area.height; row += most) {
        int rows = area.height - row < most ? area.height - row : most;
        struct message message = { .type = MESSAGE_DRAW, .window = window->id };
        message.draw.area = (struct area){ area.x, area.y + row, area.width, rows };
        message.draw.width = window->frame.width;
        message.draw.height = window->frame.height;
        message.draw.scale = scale;
        message.draw.is_last = is_last && row + rows == area.height;
        send(&message, pixels + (size_t)row * row_size,
             row_size * (size_t)rows * sizeof(*pixels));
    }
}

static void draw_changes(void)
{
    for (struct window *window = windows; window; window = window->below) {
        if (!window->has_size)
            continue; /* it is not known yet how large it is going to be */
        struct area_list changed = window->changed;
        window->changed.count = 0;
        for (int i = 0; i < changed.count; i++)
            draw_area(window, changed.areas[i], i + 1 == changed.count);
    }
}

/* --- Events ---------------------------------------------------------------- */

static void handle_size(struct window *window, int width, int height)
{
    window->has_size = true;
    if (width != window->frame.width || height != window->frame.height) {
        window->frame = (struct area){ 0, 0, width, height };
        window->changed.count = 0;
        if (window->type->resized)
            window->type->resized(window, width, height);
    }
    window_changed(window);
}

/* A key can be from before a window has been opened or closed, which the user already takes into
 * account while typing. */
static void handle_key(struct window *window, const struct message *message)
{
    struct key key = {
        .code = message->key.code,
        .text = message->key.text,
        .length = (size_t)message->key.length,
        .shift = message->key.shift,
        .ctrl = message->key.ctrl,
    };
    if (!window)
        window = windows;
    for (struct window *owned; window && (owned = find_owned(window));)
        window = owned;
    if (window && window->type->key)
        window->type->key(window, &key);
}

static void handle_choice(struct window *window, int choice)
{
    if (window != menu_window || choice < 0 || choice >= menu_count || find_owned(window))
        return;
    menu_window = NULL;
    menu_items[choice].action(window);
}

static void handle_message(const struct message *message)
{
    struct window *window = find_window(message->window);
    if (message->type == MESSAGE_KEY) {
        handle_key(window, message);
        return;
    }
    if (message->type == MESSAGE_CLIPBOARD) {
        clipboard_changed();
        for (window = windows; window; window = window->below)
            window_changed(window); /* it may show whether there is something to paste */
        return;
    }
    if (message->type == MESSAGE_STYLE) {
        set_gui_style(message->style);
        for (window = windows; window; window = window->below)
            window_changed(window);
        return;
    }
    if (!window)
        return; /* it has just been closed */
    switch (message->type) {
    case MESSAGE_SIZE:
        handle_size(window, message->size.width, message->size.height);
        break;
    case MESSAGE_ACTIVE:
        window->is_active = message->yes;
        if (window->type->activated)
            window->type->activated(window, window->is_active);
        else
            window_changed(window);
        break;
    case MESSAGE_POINTER:
        if (find_owned(window) && message->pointer.action != POINTER_RELEASED &&
            message->pointer.action != POINTER_LEFT)
            break; /* there is a question to be answered first */
        if (window->type->pointer)
            window->type->pointer(window, &message->pointer);
        break;
    case MESSAGE_CLOSING:
        if (!find_owned(window) && (!window->type->closing || window->type->closing(window)))
            window_close(window);
        break;
    case MESSAGE_CHOICE:
        handle_choice(window, message->choice);
        break;
    case MESSAGE_ASKED:
        if (window->type->asked && !find_owned(window))
            window->type->asked(window, message->part);
        break;
    default:
        break;
    }
}

/* --- Everything ------------------------------------------------------------ */

void clipboard_announce(void)
{
    send_simple(MESSAGE_CLIPBOARD, NULL);
    for (struct window *window = windows; window; window = window->below)
        window_changed(window);
}

int desktop_process(void)
{
    return desktop_id;
}

void gui_start(const char *program)
{
    program_name = program;
    desktop = desktop_connect();
    if (desktop < 0) {
        if (desktop == -ENODEV)
            fdprintf(STDERR, "%s: this only works in the desktop\n", program);
        else
            complain(program, "the desktop", desktop);
        exit(1);
    }
    struct message message;
    receive(&message);
    desktop_id = message.hello.process;
    set_gui_style(message.hello.style);
}

/* A window can close itself meanwhile, or open another one. */
static void tick_windows(void)
{
    for (struct window *window = windows, *below; window; window = below) {
        below = window->below;
        if (window->type->tick)
            window->type->tick(window);
    }
}

/* Do this until all windows are closed or, if `owner` is not NULL, until nothing belongs to it. */
static void run(const struct application *application, struct window *owner)
{
    uint64_t next_update = uptime() + UPDATE_INTERVAL, next_frame = 0;
    for (;;) {
        uint64_t now = uptime();
        if (now >= next_update) {
            if (application->update && windows)
                application->update();
            tick_windows();
            next_update = now + UPDATE_INTERVAL;
        }
        if (application->frame && windows && now >= next_frame) {
            /* Keep to the rhythm, but do not try to catch up. */
            next_frame += (uint64_t)application->frame_interval;
            if (next_frame <= now)
                next_frame = now + (uint64_t)application->frame_interval;
            application->frame();
        }
        bool has_tasks = tasks_update();
        if ((!windows && !has_tasks) || (owner && !find_owned(owner)))
            return;
        draw_changes();

        int files[1 + MAX_APPLICATION_FILES] = { desktop };
        memcpy(files + 1, application->files, sizeof(application->files));
        uint64_t ready;
        int64_t timeout = has_tasks ? TASKS_INTERVAL
                        : now < next_update ? (int64_t)(next_update - now) : 0;
        if (application->frame) {
            now = uptime();
            int64_t left = now < next_frame ? (int64_t)(next_frame - now) : 0;
            timeout = left < timeout ? left : timeout;
        }
        if (queue)
            timeout = 0;
        if (wait_files(files, 1 + application->file_count, &ready, timeout) < 0)
            lose_desktop();
        for (int i = 0; i < MAX_MESSAGES && has_message(); i++) {
            struct message message;
            next_message(&message);
            handle_message(&message);
        }
        if (ready >> 1 && windows)
            application->ready();
    }
}

void gui_run(const struct application *application)
{
    run(application, NULL);
}

void gui_wait_for_dialog(struct window *owner)
{
    static const struct application nothing;
    run(&nothing, owner);
}
