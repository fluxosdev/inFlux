#include <gui.h>

/* Small windows with a message, up to three buttons, and sometimes a field to type something. */

#define MARGIN        16
#define MESSAGE_X     (MARGIN + 32 + 16)
#define MESSAGE_WIDTH 300
#define MAX_LINES     8
#define LINE_HEIGHT   16
#define BUTTON_WIDTH  84
#define BUTTON_HEIGHT 26
#define FIELD_HEIGHT  24
#define WIDTH         (MESSAGE_X + MESSAGE_WIDTH + MARGIN)

enum button { BUTTON_CANCEL, BUTTON_DECLINE, BUTTON_ACCEPT, NO_BUTTON }; /* from the right */

struct dialog {
    struct window window;
    enum icon_name icon;
    char message[400];
    const char *buttons[NO_BUTTON]; /* what is on them, or NULL for those that are not there */
    char accept[16];
    enum button enter, escape; /* what these keys do; the first one can also be NO_BUTTON */
    uint64_t end; /* when the answer is no, or 0 if there is no hurry */
    bool has_field;
    struct text_field field;
    int used, pressed; /* the button on which the mouse button went down, and whether it is there */
    void (*accepted)(struct window *owner, const char *input);
    void (*answered)(struct window *owner, bool yes); /* unless it is BUTTON_CANCEL */
};

/* Calls `draw` for every line of the message, unless it is NULL, and returns how many there are. */
static int for_each_line(const char *text,
                         void (*draw)(int number, const char *line, size_t length))
{
    int count = 0;
    while (*text && count < MAX_LINES) {
        size_t length = line_length(&font_regular, text, MESSAGE_WIDTH);
        if (draw)
            draw(count, text, length);
        text += length;
        if (*text == ' ' || *text == '\n')
            text++;
        count++;
    }
    return count;
}

static int message_height(const struct dialog *dialog)
{
    int lines = for_each_line(dialog->message, NULL) + (dialog->end ? 1 : 0);
    return lines * LINE_HEIGHT < 32 ? 32 : lines * LINE_HEIGHT;
}

static struct area field_of(const struct dialog *dialog)
{
    return (struct area){ MESSAGE_X, MARGIN + message_height(dialog), MESSAGE_WIDTH,
                          FIELD_HEIGHT };
}

static int content_height(const struct dialog *dialog)
{
    return MARGIN + message_height(dialog) + (dialog->has_field ? FIELD_HEIGHT + 4 : 0) + 14 +
           BUTTON_HEIGHT + 12;
}

static struct area button_of(const struct dialog *dialog, int button)
{
    int from_right = 1;
    for (int i = 0; i < button; i++)
        from_right += dialog->buttons[i] != NULL;
    return (struct area){ WIDTH - MARGIN - from_right * BUTTON_WIDTH - (from_right - 1) * 8,
                          content_height(dialog) - 12 - BUTTON_HEIGHT, BUTTON_WIDTH,
                          BUTTON_HEIGHT };
}

static void draw_line(int number, const char *line, size_t length)
{
    draw_text(&font_regular, MESSAGE_X, MARGIN + number * LINE_HEIGHT, line, length, COLOUR_TEXT);
}

static void draw(struct window *window, int width, int height)
{
    const struct dialog *dialog = (const struct dialog *)window;
    fill(0, 0, width, height, COLOUR_FACE);
    draw_icon(dialog->icon, ICON_LARGE, MARGIN, MARGIN - 2, true);
    int lines = for_each_line(dialog->message, draw_line);
    if (dialog->end) {
        char left[32];
        uint64_t now = uptime(), time = dialog->end > now ? dialog->end - now : 0;
        int length = snprintf(left, sizeof(left), "Seconds left: %lu", (time + 999) / 1000);
        draw_line(lines, left, (size_t)length);
    }
    if (dialog->has_field)
        field_draw(&dialog->field, field_of(dialog), true);
    for (int i = 0; i < NO_BUTTON; i++) {
        if (dialog->buttons[i])
            button_draw(button_of(dialog, i), dialog->buttons[i],
                        (enum button)i == dialog->enter, dialog->pressed == i, true);
    }
}

static void finish(struct dialog *dialog, enum button button)
{
    bool accept = button == BUTTON_ACCEPT;
    /* The function may open another dialog, so this one has to be gone by then. */
    void (*accepted)(struct window *, const char *) = accept ? dialog->accepted : NULL;
    void (*answered)(struct window *, bool) = button != BUTTON_CANCEL ? dialog->answered : NULL;
    struct window *owner = dialog->window.owner;
    struct text_field field = dialog->field;
    if (accept && dialog->has_field && field.length == 0)
        return;
    window_close(&dialog->window);
    if (accepted)
        accepted(owner, field.text);
    if (answered)
        answered(owner, accept);
}

static void handle_key(struct window *window, const struct key *key)
{
    struct dialog *dialog = (struct dialog *)window;
    if (key->code == KEY_ENTER) {
        if (dialog->enter != NO_BUTTON)
            finish(dialog, dialog->enter);
    } else if (key->code == KEY_ESCAPE) {
        finish(dialog, dialog->escape);
    } else if (dialog->has_field) {
        field_key(&dialog->field, key);
        window_area_changed(window, field_of(dialog));
    }
}

static void handle_pointer(struct window *window, const struct pointer *pointer)
{
    struct dialog *dialog = (struct dialog *)window;
    if (dialog->has_field) {
        field_pointer(&dialog->field, field_of(dialog), pointer);
        if (pointer->action == POINTER_PRESSED)
            window_area_changed(window, field_of(dialog));
    }

    int button = NO_BUTTON;
    for (int i = 0; i < NO_BUTTON; i++) {
        if (dialog->buttons[i] && area_contains(button_of(dialog, i), pointer->x, pointer->y))
            button = i;
    }
    if (pointer->action == POINTER_PRESSED && pointer->button == BUTTON_LEFT)
        dialog->used = button;
    int pressed = pointer->held & BUTTON_LEFT && button == dialog->used ? button : NO_BUTTON;
    if (pressed != dialog->pressed)
        window_changed(window);
    dialog->pressed = pressed;
    if (pointer->action == POINTER_RELEASED && pointer->button == BUTTON_LEFT) {
        int used = dialog->used;
        dialog->used = NO_BUTTON;
        if (used != NO_BUTTON && used == button)
            finish(dialog, (enum button)button);
    }
}

static bool closing(struct window *window)
{
    struct dialog *dialog = (struct dialog *)window;
    finish(dialog, dialog->escape);
    return false; /* that has already happened */
}

static void closed(struct window *window)
{
    free(window);
}

static void tick(struct window *window)
{
    struct dialog *dialog = (struct dialog *)window;
    if (!dialog->end)
        return;
    if (uptime() >= dialog->end)
        finish(dialog, BUTTON_DECLINE);
    else
        window_changed(window);
}

static const struct window_type type = {
    .draw = draw,
    .key = handle_key,
    .pointer = handle_pointer,
    .closing = closing,
    .closed = closed,
    .tick = tick,
};

static struct dialog *create(enum icon_name icon, const char *message, const char *accept)
{
    struct dialog *dialog = malloc(sizeof(*dialog));
    if (!dialog)
        return NULL;
    memset(dialog, 0, sizeof(*dialog));
    dialog->icon = icon;
    dialog->used = dialog->pressed = NO_BUTTON;
    snprintf(dialog->message, sizeof(dialog->message), "%s", message);
    snprintf(dialog->accept, sizeof(dialog->accept), "%s", accept);
    dialog->buttons[BUTTON_ACCEPT] = dialog->accept;
    dialog->enter = BUTTON_ACCEPT;
    dialog->escape = BUTTON_CANCEL;
    return dialog;
}

void dialog_ask(struct window *owner, const char *title, const char *message, const char *input,
                const char *accept, void (*accepted)(struct window *owner, const char *input))
{
    struct dialog *dialog = create(input ? ICON_EDIT : ICON_WARNING, message, accept);
    if (!dialog)
        return;
    dialog->buttons[BUTTON_CANCEL] = "Cancel";
    dialog->accepted = accepted;
    dialog->has_field = input;
    if (input)
        field_set(&dialog->field, input);
    window_open(&dialog->window, &type, WIDTH, content_height(dialog), title, owner);
}

void dialog_ask_to_save(struct window *owner, const char *message,
                        void (*answered)(struct window *owner, bool save))
{
    struct dialog *dialog = create(ICON_WARNING, message, "Save");
    if (!dialog)
        return;
    dialog->buttons[BUTTON_CANCEL] = "Cancel";
    dialog->buttons[BUTTON_DECLINE] = "Don't Save";
    dialog->answered = answered;
    window_open(&dialog->window, &type, WIDTH, content_height(dialog), "Save Changes", owner);
}

void dialog_ask_to_keep(struct window *owner, const char *title, const char *message, int seconds,
                        void (*answered)(struct window *owner, bool keep))
{
    struct dialog *dialog = create(ICON_WARNING, message, "Keep");
    if (!dialog) {
        answered(owner, false);
        return;
    }
    dialog->buttons[BUTTON_DECLINE] = "Go Back";
    dialog->enter = NO_BUTTON;
    dialog->escape = BUTTON_DECLINE;
    dialog->end = seconds > 0 ? uptime() + (uint64_t)seconds * 1000 : 0;
    dialog->answered = answered;
    window_open(&dialog->window, &type, WIDTH, content_height(dialog), title, owner);
}

static void tell(struct window *owner, enum icon_name icon, const char *title, const char *message)
{
    struct dialog *dialog = create(icon, message, "OK");
    if (dialog)
        window_open(&dialog->window, &type, WIDTH, content_height(dialog), title, owner);
}

void dialog_tell(struct window *owner, const char *title, const char *message)
{
    tell(owner, ICON_WARNING, title, message);
}

void dialog_error(struct window *owner, const char *message)
{
    tell(owner, ICON_ERROR, "Error", message);
}
