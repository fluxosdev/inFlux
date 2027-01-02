#include "desktop.h"

#include <desktop_protocol.h>

/*
 * The programs that have windows, see desktop_protocol.h. Their windows are like any other here,
 * except that the content is a copy of what the program has drawn, and that everything that happens
 * there is passed on. Nothing that a program does or fails to do must stop the desktop, so what it
 * sends is checked, and what it does not want to read is dropped.
 */

#define MAX_MESSAGES 32   /* to handle for one program before the others get their turn */
#define MAX_SIZE     8192 /* the width and height of a window */

struct program {
    struct program *next;
    int fd;
    struct gui_style told_style;
    struct remote *windows;
};

/* A window of a program. */
struct remote {
    struct window window;
    struct window_type type;
    struct program *program;
    struct remote *next; /* of the same program */
    int id;

    uint32_t *pixels;  /* what the program has drawn, or NULL */
    int width, height; /* of that, which is not always the size of the window yet */
    int scale;         /* it has been drawn with that, which may have changed since */
    struct area_list changed; /* what has arrived so far, until it is complete */

    uint32_t *small; /* the same for the dock, or NULL if that has to be made first */
    int small_width, small_height; /* in pixels */

    /* What the program has been told. It does not get another size before it has drawn the last
     * one, so that it does not fall behind while the user changes it. */
    int told_width, told_height; /* 0 at first */
    bool has_drawn;
    bool told_active;

    bool is_modified;
    char identity[IDENTITY_SIZE];
};

static struct program *programs;

/* --- To the program -------------------------------------------------------- */

/* Returns false if there is no room, as the program has not read anything for a long time. */
static bool send(const struct program *program, const struct message *message)
{
    return write(program->fd, message, sizeof(*message)) == sizeof(*message);
}

static bool send_to(const struct remote *remote, struct message *message)
{
    message->window = remote->id;
    return send(remote->program, message);
}

/* Tell the program what it has to know about a window. */
static void update(struct remote *remote)
{
    struct area content = window_content(&remote->window);
    bool is_active = window_is_active(&remote->window);
    if ((content.width != remote->told_width || content.height != remote->told_height) &&
        (remote->told_width == 0 || remote->has_drawn)) {
        struct message message = { .type = MESSAGE_SIZE };
        message.size.width = content.width;
        message.size.height = content.height;
        if (send_to(remote, &message)) {
            remote->told_width = content.width;
            remote->told_height = content.height;
            remote->has_drawn = false;
        }
    }
    if (is_active != remote->told_active) {
        struct message message = { .type = MESSAGE_ACTIVE, .yes = is_active };
        if (send_to(remote, &message))
            remote->told_active = is_active;
    }
}

void programs_update(void)
{
    for (struct program *program = programs; program; program = program->next) {
        struct message message = { .type = MESSAGE_STYLE, .style = gui_style() };
        if (memcmp(&program->told_style, &message.style, sizeof(message.style)) != 0 &&
            send(program, &message))
            program->told_style = message.style;
        for (struct remote *remote = program->windows; remote; remote = remote->next)
            update(remote);
    }
}

/* --- Windows --------------------------------------------------------------- */

static void draw(struct window *window, int width, int height)
{
    const struct remote *remote = (const struct remote *)window;
    if (remote->pixels)
        draw_scaled_pixels(remote->pixels, remote->width, remote->height, remote->scale);
    /* What the program has not drawn yet. */
    fill(remote->width, 0, width - remote->width, height, COLOUR_FACE);
    fill(0, remote->height, width, height - remote->height, COLOUR_FACE);
}

static void forget_small(struct remote *remote)
{
    free(remote->small);
    remote->small = NULL;
}

/* Make the picture for the dock. Each of its pixels is the average of those that it stands for. */
static void make_small(struct remote *remote, int width, int height)
{
    int full_width = remote->width * remote->scale, full_height = remote->height * remote->scale;
    forget_small(remote);
    remote->small = malloc((size_t)width * (size_t)height * sizeof(*remote->small));
    if (!remote->small)
        return;
    remote->small_width = width;
    remote->small_height = height;
    for (int y = 0; y < height; y++) {
        int top = y * full_height / height, bottom = (y + 1) * full_height / height;
        bottom = bottom > top ? bottom : top + 1;
        for (int x = 0; x < width; x++) {
            int left = x * full_width / width, right = (x + 1) * full_width / width;
            right = right > left ? right : left + 1;
            uint64_t red = 0, green = 0, blue = 0;
            for (int row = top; row < bottom; row++) {
                const uint32_t *pixels = remote->pixels + (size_t)row * (size_t)full_width;
                for (int column = left; column < right; column++) {
                    red += pixels[column] >> 16 & 0xFF;
                    green += pixels[column] >> 8 & 0xFF;
                    blue += pixels[column] & 0xFF;
                }
            }
            uint64_t count = (uint64_t)(bottom - top) * (uint64_t)(right - left);
            remote->small[y * width + x] = (uint32_t)(red / count << 16 | green / count << 8 |
                                                      blue / count);
        }
    }
}

/* In the middle of the area, with a black line around it. */
static void draw_small(struct window *window, struct area area)
{
    struct remote *remote = (struct remote *)window;
    int width = area.width - 2, height = area.height - 2, scale = drawn_scale();
    if (!remote->pixels || width < 1 || height < 1)
        return;
    if (width * remote->height > height * remote->width)
        width = height * remote->width / remote->height;
    else
        height = width * remote->height / remote->width;
    width = width > 0 ? width : 1;
    height = height > 0 ? height : 1;
    if (!remote->small || remote->small_width != width * scale ||
        remote->small_height != height * scale)
        make_small(remote, width * scale, height * scale);
    if (!remote->small)
        return;
    int x = area.x + (area.width - width) / 2, y = area.y + (area.height - height) / 2;
    draw_outline(x - 1, y - 1, width + 2, height + 2, COLOUR_OUTLINE);
    draw_moved(x, y);
    draw_scaled_pixels(remote->small, width, height, scale);
    draw_moved(-x, -y);
}

static void handle_key(struct window *window, const struct key *key)
{
    struct remote *remote = (struct remote *)window;
    struct message message = { .type = MESSAGE_KEY };
    message.key.code = key->code;
    message.key.shift = key->shift;
    message.key.ctrl = key->ctrl;
    message.key.length = (int)key->length;
    memcpy(message.key.text, key->text, key->length);
    update(remote);
    send_to(remote, &message);
}

static void handle_pointer(struct window *window, const struct pointer *pointer)
{
    struct remote *remote = (struct remote *)window;
    struct message message = { .type = MESSAGE_POINTER, .pointer = *pointer };
    update(remote);
    send_to(remote, &message);
}

/* The program gets to know this from update(). */
static void resized(struct window *window, int width, int height)
{
    (void)window, (void)width, (void)height;
}

/* And this. What the desktop draws is the same until the program sends something else. */
static void activated(struct window *window, bool is_active)
{
    (void)window, (void)is_active;
}

static bool closing(struct window *window)
{
    struct message message = { .type = MESSAGE_CLOSING };
    send_to((struct remote *)window, &message);
    return false; /* the program does that */
}

static void closed(struct window *window)
{
    struct remote *remote = (struct remote *)window;
    struct remote **link = &remote->program->windows;
    while (*link != remote)
        link = &(*link)->next;
    *link = remote->next;
    free(remote->pixels);
    free(remote->small);
    free(remote);
}

/* --- From the program ------------------------------------------------------ */

/* These get the data after the message, which is terminated, and its length. They return false if
 * the program does not keep to the rules. */

static struct remote *find_window(const struct program *program, int id)
{
    struct remote *remote = program->windows;
    while (remote && remote->id != id)
        remote = remote->next;
    return remote;
}

static bool is_size(int size, int minimum)
{
    return size >= minimum && size <= MAX_SIZE;
}

static bool open_window(struct program *program, const struct message *message, const char *title)
{
    int width = message->open.width, height = message->open.height;
    int min_width = message->open.min_width, min_height = message->open.min_height;
    int max_width = message->open.max_width, max_height = message->open.max_height;
    struct remote *owner = find_window(program, message->open.owner);
    if (message->window <= 0 || find_window(program, message->window) ||
        (message->open.owner != 0 && !owner) || !is_size(width, 1) || !is_size(height, 1))
        return false;
    if (message->open.is_resizable &&
        (!is_size(min_width, 1) || !is_size(min_height, 1) || !is_size(max_width, 0) ||
         !is_size(max_height, 0) || !is_size(message->open.step_x, 0) ||
         !is_size(message->open.step_y, 0) || (max_width && max_width < min_width) ||
         (max_height && max_height < min_height)))
        return false;

    struct remote *remote = malloc(sizeof(*remote));
    if (!remote)
        return false; /* it would wait for a window that never comes */
    memset(remote, 0, sizeof(*remote));
    remote->type = (struct window_type){
        .draw = draw,
        .key = handle_key,
        .pointer = handle_pointer,
        .resized = message->open.is_resizable ? resized : NULL,
        .activated = activated,
        .closing = closing,
        .closed = closed,
        .draw_small = owner ? NULL : draw_small,
        .min_width = min_width,
        .min_height = min_height,
        .max_width = max_width,
        .max_height = max_height,
        .step_x = message->open.step_x,
        .step_y = message->open.step_y,
    };
    remote->program = program;
    remote->id = message->window;
    remote->next = program->windows;
    program->windows = remote;
    window_open(&remote->window, &remote->type, width, height, title,
                owner ? &owner->window : NULL);
    return true;
}

/* Make room for a content of another size or scale. What is there already stays until it is replaced. */
static bool set_size(struct remote *remote, int width, int height, int scale)
{
    size_t count = (size_t)width * (size_t)height * (size_t)(scale * scale);
    uint32_t *pixels = malloc(count * sizeof(*pixels));
    if (!pixels)
        return false;
    draw_on_scaled(pixels, width, height, scale);
    fill(0, 0, width, height, COLOUR_FACE);
    if (remote->pixels)
        draw_scaled_pixels(remote->pixels, remote->width, remote->height, remote->scale);
    draw_on_screen();
    free(remote->pixels);
    remote->pixels = pixels;
    remote->width = width;
    remote->height = height;
    remote->scale = scale;
    forget_small(remote);
    areas_add(&remote->changed, (struct area){ 0, 0, width, height });
    return true;
}

static bool draw_content(struct remote *remote, const struct message *message, const char *data,
                         size_t length)
{
    struct area area = message->draw.area;
    int width = message->draw.width, height = message->draw.height, scale = message->draw.scale;
    if (!is_size(width, 1) || !is_size(height, 1) || area.x < 0 || area.y < 0 ||
        !is_size(area.width, 1) || !is_size(area.height, 1) || area.x > width - area.width ||
        area.y > height - area.height || scale < 1 || scale > MAX_DISPLAY_SCALE ||
        length != (size_t)area.width * (size_t)area.height * (size_t)(scale * scale) *
                  sizeof(uint32_t))
        return false;
    if ((width != remote->width || height != remote->height || scale != remote->scale) &&
        !set_size(remote, width, height, scale))
        return true; /* the old content stays there */

    size_t row = (size_t)(area.width * scale) * sizeof(uint32_t);
    for (int y = 0; y < area.height * scale; y++)
        memcpy(remote->pixels + (size_t)(area.y * scale + y) * (size_t)(width * scale) +
                   area.x * scale,
               data + (size_t)y * row, row);
    areas_add(&remote->changed, area);
    if (!message->draw.is_last)
        return true;
    forget_small(remote);
    for (int i = 0; i < remote->changed.count; i++)
        window_area_changed(&remote->window, remote->changed.areas[i]);
    remote->changed.count = 0;
    if (width == remote->told_width && height == remote->told_height)
        remote->has_drawn = true;
    return true;
}

static void choose(struct window *window)
{
    struct message message = { .type = MESSAGE_CHOICE, .choice = menu_choice() };
    send_to((struct remote *)window, &message);
}

static bool open_menu(struct remote *remote, const struct message *message, const char *data,
                      size_t length)
{
    static struct message_item texts[MAX_MENU_ITEMS]; /* the menu refers to them */
    struct menu_item items[MAX_MENU_ITEMS];
    int count = (int)(length / sizeof(texts[0]));
    if (count < 1 || count > MAX_MENU_ITEMS || length % sizeof(texts[0]) != 0)
        return false;
    if (!window_is_active(&remote->window) || dock_is_used() || !windows_let_go())
        return true; /* the user has gone on to something else */
    menu_close();
    memcpy(texts, data, length);
    for (int i = 0; i < count; i++) {
        texts[i].text[sizeof(texts[i].text) - 1] = '\0';
        items[i] = (struct menu_item){
            .text = texts[i].text,
            .icon = texts[i].icon >= 0 && texts[i].icon < ICON_COUNT ? (enum icon_name)texts[i].icon
                                                                     : ICON_COUNT,
            .action = choose,
            .disabled = texts[i].is_disabled,
            .separated = texts[i].is_separated,
        };
    }
    struct area content = window_content(&remote->window);
    int x = message->menu.x, y = message->menu.y;
    if (!area_contains((struct area){ 0, 0, content.width, content.height }, x, y))
        x = y = 0;
    menu_open(content.x + x, content.y + y, items, count, &remote->window);
    return true;
}

static struct remote *find_identity(const char *identity)
{
    for (struct program *program = programs; program; program = program->next) {
        for (struct remote *remote = program->windows; remote; remote = remote->next) {
            if (remote->identity[0] && strcmp(remote->identity, identity) == 0)
                return remote;
        }
    }
    return NULL;
}

static void answer(const struct program *program, int answer)
{
    send(program, &(struct message){ .type = MESSAGE_ANSWER, .answer = answer });
}

static void show(const struct program *program, const char *identity, int part)
{
    struct remote *found = find_identity(identity);
    if (found) {
        window_raise(&found->window);
        if (part >= 0)
            send_to(found, &(struct message){ .type = MESSAGE_ASKED, .part = part });
    }
    answer(program, found != NULL);
}

static void announce_clipboard(const struct program *source)
{
    const struct message message = { .type = MESSAGE_CLIPBOARD };
    for (struct program *program = programs; program; program = program->next) {
        if (program != source)
            send(program, &message);
    }
}

static bool use_preferences(const struct program *program, const char *data, size_t length)
{
    static struct display_preferences preferences;
    if (length != sizeof(preferences))
        return false;
    memcpy(&preferences, data, sizeof(preferences));
    preferences.wallpaper[sizeof(preferences.wallpaper) - 1] = '\0';
    answer(program, configure(&preferences));
    return true;
}

static bool handle_message(struct program *program, const struct message *message,
                           const char *data, size_t length)
{
    struct remote *remote = find_window(program, message->window);
    switch (message->type) {
    case MESSAGE_OPEN:
        return open_window(program, message, data);
    case MESSAGE_SHOW:
        show(program, data, message->part);
        return true;
    case MESSAGE_CONFIGURE:
        return use_preferences(program, data, length);
    case MESSAGE_CLIPBOARD:
        announce_clipboard(program);
        return true;
    default:
        break;
    }
    if (!remote)
        return false;
    switch (message->type) {
    case MESSAGE_CLOSE:
        window_close(&remote->window);
        return true;
    case MESSAGE_RAISE:
        window_raise(&remote->window);
        return true;
    case MESSAGE_TITLE:
        window_set_title(&remote->window, data);
        return true;
    case MESSAGE_IDENTITY:
        snprintf(remote->identity, sizeof(remote->identity), "%s", data);
        return true;
    case MESSAGE_MODIFIED:
        remote->is_modified = message->yes;
        return true;
    case MESSAGE_DRAW:
        return draw_content(remote, message, data, length);
    case MESSAGE_MENU:
        return open_menu(remote, message, data, length);
    default:
        return false;
    }
}

/* --- Programs -------------------------------------------------------------- */

/* Read some messages. Returns false if the program is gone, or should be. */
static bool handle_program(struct program *program)
{
    static char buffer[MAX_TRANSFER + 1] __attribute__((aligned(16)));
    for (int i = 0; i < MAX_MESSAGES; i++) {
        struct message message;
        int64_t size = read(program->fd, buffer, MAX_TRANSFER);
        if (size == -EAGAIN)
            break;
        if (size < (int64_t)sizeof(message))
            return false;
        buffer[size] = '\0';
        memcpy(&message, buffer, sizeof(message));
        if (!handle_message(program, &message, buffer + sizeof(message),
                            (size_t)size - sizeof(message)))
            return false;
    }
    return true;
}

static void remove_program(struct program *program)
{
    while (program->windows)
        window_close(&program->windows->window);
    struct program **link = &programs;
    while (*link != program)
        link = &(*link)->next;
    *link = program->next;
    close(program->fd);
    free(program);
}

int programs_get_files(int fds[MAX_WAIT_FILES])
{
    int count = 1;
    for (struct program *program = programs; program && count < MAX_WAIT_FILES;
         program = program->next)
        fds[count++] = program->fd;
    return count;
}

void programs_handle(uint64_t ready)
{
    int number = 1;
    for (struct program *program = programs, *next; program && number < MAX_WAIT_FILES;
         program = next, number++) {
        next = program->next;
        if (ready >> number & 1 && !handle_program(program))
            remove_program(program);
    }
}

void programs_accept(void)
{
    int fd;
    while ((fd = desktop_accept(display)) != -EAGAIN) {
        struct program *program = fd >= 0 ? malloc(sizeof(*program)) : NULL;
        if (!program) {
            if (fd >= 0)
                close(fd);
            continue; /* there are too many; the program notices */
        }
        *program = (struct program){ .next = programs, .fd = fd, .told_style = gui_style() };
        programs = program;
        struct message message = { .type = MESSAGE_HELLO };
        message.hello.process = getpid();
        message.hello.style = program->told_style;
        send(program, &message);
    }
}

bool programs_are_modified(void)
{
    for (struct program *program = programs; program; program = program->next) {
        for (struct remote *remote = program->windows; remote; remote = remote->next) {
            if (remote->is_modified)
                return true;
        }
    }
    return false;
}
