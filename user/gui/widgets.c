#include <gui.h>

/* --- Scroll bars ----------------------------------------------------------- */

#define ARROW_HEIGHT     16
#define MIN_THUMB_HEIGHT 12

/* The part that shows the position, relative to the bar. It has a height of 0 if all is visible. */
static struct area thumb_of(const struct scrollbar *bar, struct area area)
{
    struct area thumb = { 0, ARROW_HEIGHT, area.width, 0 };
    int track = area.height - 2 * ARROW_HEIGHT, hidden = bar->total - bar->visible;
    if (hidden <= 0 || track < MIN_THUMB_HEIGHT)
        return thumb;
    thumb.height = (int)((int64_t)track * bar->visible / bar->total);
    if (thumb.height < MIN_THUMB_HEIGHT)
        thumb.height = MIN_THUMB_HEIGHT;
    thumb.y += (int)((int64_t)(track - thumb.height) * bar->position / hidden);
    return thumb;
}

static void draw_box(int x, int y, int width, int height)
{
    fill(x, y, width, height, COLOUR_FACE);
    draw_outline(x, y, width, height, COLOUR_OUTLINE);
    draw_raised(x + 1, y + 1, width - 2, height - 2);
}

void scrollbar_draw(const struct scrollbar *bar, struct area area)
{
    static const char *const up[] = { "   #   ", "  ###  ", " ##### ", "#######" };
    static const char *const down[] = { "#######", " ##### ", "  ###  ", "   #   " };
    int bottom = area.y + area.height - ARROW_HEIGHT;
    uint32_t colour = bar->total > bar->visible ? COLOUR_TEXT : COLOUR_SHADE;
    fill_dotted(area.x, area.y, area.width, area.height, COLOUR_LIGHT, COLOUR_FACE);
    draw_box(area.x, area.y, area.width, ARROW_HEIGHT);
    draw_box(area.x, bottom, area.width, ARROW_HEIGHT);
    draw_pattern(area.x + 5, area.y + 6, up, 4, colour);
    draw_pattern(area.x + 5, bottom + 6, down, 4, colour);
    struct area thumb = thumb_of(bar, area);
    if (thumb.height > 0)
        draw_box(area.x, area.y + thumb.y, area.width, thumb.height);
}

void scrollbar_move(struct scrollbar *bar, int position)
{
    int last = bar->total - bar->visible;
    bar->position = position > last ? last : position;
    if (bar->position < 0)
        bar->position = 0;
}

bool scrollbar_pointer(struct scrollbar *bar, struct area area, const struct pointer *pointer)
{
    if (pointer->action == POINTER_WHEEL) {
        scrollbar_move(bar, bar->position + 3 * pointer->wheel);
        return true;
    }
    struct area thumb = thumb_of(bar, area);
    if (bar->dragging) {
        int range = area.height - 2 * ARROW_HEIGHT - thumb.height;
        int distance = pointer->y - bar->drag_y;
        if (range > 0)
            scrollbar_move(bar, bar->drag_position + (int)((int64_t)distance *
                                                           (bar->total - bar->visible) / range));
        if (pointer->action == POINTER_RELEASED)
            bar->dragging = false;
        return true;
    }
    if (pointer->action != POINTER_PRESSED || pointer->button != BUTTON_LEFT ||
        !area_contains(area, pointer->x, pointer->y))
        return false;

    int y = pointer->y - area.y;
    if (y < ARROW_HEIGHT) {
        scrollbar_move(bar, bar->position - 1);
    } else if (y >= area.height - ARROW_HEIGHT) {
        scrollbar_move(bar, bar->position + 1);
    } else if (y < thumb.y) {
        scrollbar_move(bar, bar->position - bar->visible);
    } else if (y >= thumb.y + thumb.height) {
        scrollbar_move(bar, bar->position + bar->visible);
    } else {
        bar->dragging = true;
        bar->drag_y = pointer->y;
        bar->drag_position = bar->position;
    }
    return true;
}

/* --- Text fields ----------------------------------------------------------- */

#define FIELD_MARGIN 5

void field_set(struct text_field *field, const char *text)
{
    snprintf(field->text, sizeof(field->text), "%s", text);
    field->length = field->cursor = (int)strlen(field->text);
    field->selected = true;
}

/* How many pixels of the text are hidden on the left, so that the cursor can be seen. */
static int hidden_width(const struct text_field *field, struct area area)
{
    int before = text_width(&font_regular, field->text, (size_t)field->cursor);
    int visible = area.width - 2 * FIELD_MARGIN;
    return before < visible ? 0 : before - visible + 1;
}

void field_draw(const struct text_field *field, struct area area, bool active)
{
    bool selected = field->selected && active;
    struct area drawn = drawn_area();
    fill(area.x, area.y, area.width, area.height, COLOUR_PAPER);
    draw_sunken(area.x, area.y, area.width, area.height);
    draw_outline(area.x + 1, area.y + 1, area.width - 2, area.height - 2, COLOUR_OUTLINE);
    draw_only((struct area){ area.x + 2, area.y + 2, area.width - 4, area.height - 4 });
    int x = area.x + FIELD_MARGIN - hidden_width(field, area), y = area.y + 4;
    if (selected)
        fill(x, y - 1, text_width(&font_regular, field->text, (size_t)field->length), TEXT_HEIGHT,
             COLOUR_SELECTION);
    draw_text(&font_regular, x, y, field->text, (size_t)field->length,
              selected ? COLOUR_SELECTED : COLOUR_TEXT);
    if (active)
        fill(x + text_width(&font_regular, field->text, (size_t)field->cursor), y - 1, 1,
             TEXT_HEIGHT, COLOUR_TEXT);
    set_drawn_area(drawn);
}

/* The start of the character before or after a position, as one can have several bytes. */
static int previous(const struct text_field *field, int position)
{
    do {
        position--;
    } while (position > 0 && (field->text[position] & 0xC0) == 0x80);
    return position < 0 ? 0 : position;
}

static int next(const struct text_field *field, int position)
{
    do {
        position++;
    } while (position < field->length && (field->text[position] & 0xC0) == 0x80);
    return position > field->length ? field->length : position;
}

static void cut(struct text_field *field, int from, int to)
{
    memmove(field->text + from, field->text + to, (size_t)(field->length - to) + 1);
    field->length -= to - from;
    field->cursor = from;
}

void field_insert(struct text_field *field, const char *text, size_t length)
{
    if (field->selected)
        cut(field, 0, field->length);
    field->selected = false;
    size_t room = (size_t)(NAME_MAX - field->length);
    if (length > room) {
        length = room;
        while (length > 0 && (text[length] & 0xC0) == 0x80) /* not a part of a character */
            length--;
    }
    memmove(field->text + field->cursor + length, field->text + field->cursor,
            (size_t)(field->length - field->cursor) + 1);
    memcpy(field->text + field->cursor, text, length);
    field->cursor += (int)length;
    field->length += (int)length;
}

void field_key(struct text_field *field, const struct key *key)
{
    bool is_character = key->code >= ' ' && key->code <= '~';
    bool was_selected = field->selected;
    field->selected = key->code == CTRL('A');
    if (was_selected &&
        (is_character || key->code == KEY_BACKSPACE || key->code == KEY_DELETE)) {
        cut(field, 0, field->length);
        if (!is_character)
            return;
    }
    switch (key->code) {
    case KEY_LEFT:
        field->cursor = previous(field, field->cursor);
        return;
    case KEY_RIGHT:
        field->cursor = next(field, field->cursor);
        return;
    case KEY_HOME:
        field->cursor = 0;
        return;
    case KEY_END:
        field->cursor = field->length;
        return;
    case KEY_BACKSPACE:
        cut(field, previous(field, field->cursor), field->cursor);
        return;
    case KEY_DELETE:
        cut(field, field->cursor, next(field, field->cursor));
        return;
    case CTRL('U'):
        cut(field, 0, field->length);
        return;
    }
    if (is_character)
        field_insert(field, &(char){ (char)key->code }, 1);
}

void field_pointer(struct text_field *field, struct area area, const struct pointer *pointer)
{
    if (pointer->action != POINTER_PRESSED || !area_contains(area, pointer->x, pointer->y))
        return;
    int x = pointer->x - area.x - FIELD_MARGIN + hidden_width(field, area);
    int position = 0;
    while (position < field->length) {
        int after = next(field, position);
        int left = text_width(&font_regular, field->text, (size_t)position);
        int right = text_width(&font_regular, field->text, (size_t)after);
        if (x < (left + right) / 2)
            break;
        position = after;
    }
    field->cursor = position;
    field->selected = pointer->twice;
}

/* --- Buttons --------------------------------------------------------------- */

void button_draw(struct area area, const char *text, bool is_default, bool pressed,
                 bool enabled)
{
    int x = area.x, y = area.y, width = area.width, height = area.height;
    if (is_default) { /* the one for the Enter key has a thicker outline */
        draw_outline(x, y, width, height, COLOUR_OUTLINE);
        x++, y++, width -= 2, height -= 2;
    }
    fill(x, y, width, height, COLOUR_FACE);
    draw_outline(x, y, width, height, COLOUR_OUTLINE);
    if (pressed)
        draw_sunken(x + 1, y + 1, width - 2, height - 2);
    else
        draw_raised(x + 1, y + 1, width - 2, height - 2);
    size_t length = strlen(text);
    x = area.x + (area.width - text_width(&font_regular, text, length)) / 2 + pressed;
    y = area.y + (area.height - TEXT_HEIGHT) / 2 + pressed;
    if (!enabled)
        draw_text(&font_regular, x + 1, y + 1, text, length, COLOUR_LIGHT);
    draw_text(&font_regular, x, y, text, length, enabled ? COLOUR_TEXT : COLOUR_SHADE);
}

void option_draw(int x, int y, const char *text, bool chosen, bool enabled)
{
    static const char *const circle[] = {
        "    ####    ",
        "  ##XXXX##  ",
        " #XX....XX. ",
        " #X......X. ",
        "#X........X.",
        "#X........X.",
        "#X........X.",
        "#X........X.",
        " #X......X. ",
        " #XX....XX. ",
        "  ..XXXX..  ",
        "    ....    ",
    };
    draw_pattern(x, y + 2, circle, 12, COLOUR_SHADE);
    if (chosen)
        fill(x + 4, y + 6, 4, 4, COLOUR_TEXT);
    draw_text(&font_regular, x + 20, y, text, strlen(text), enabled ? COLOUR_TEXT : COLOUR_SHADE);
}

void checkbox_draw(int x, int y, const char *text, bool checked, bool enabled)
{
    static const char *const mark[] = {
        "       #", "      ##", "#    ###", "##  ### ", "######  ", " ####   ", "  ##    ",
    };
    fill(x, y + 1, 14, 14, enabled ? COLOUR_PAPER : COLOUR_FACE);
    draw_sunken(x, y + 1, 14, 14);
    draw_outline(x + 1, y + 2, 12, 12, enabled ? COLOUR_OUTLINE : COLOUR_SHADE);
    if (checked)
        draw_pattern(x + 3, y + 5, mark, 7, enabled ? COLOUR_TEXT : COLOUR_SHADE);
    draw_text(&font_regular, x + 20, y, text, strlen(text), enabled ? COLOUR_TEXT : COLOUR_SHADE);
}

/* --- Sliders --------------------------------------------------------------- */

#define HANDLE_WIDTH  11
#define GROOVE_HEIGHT 4

/* Where the handle is, relative to the area. */
static int handle_x(const struct slider *slider, struct area area)
{
    int range = area.width - HANDLE_WIDTH;
    return (slider->value * range + slider->max / 2) / slider->max;
}

void slider_draw(const struct slider *slider, struct area area, bool enabled)
{
    int x = area.x + handle_x(slider, area), y = area.y + (area.height - GROOVE_HEIGHT) / 2;
    fill(area.x, y, area.width, GROOVE_HEIGHT, COLOUR_PAPER);
    if (enabled)
        fill(area.x, y, x - area.x, GROOVE_HEIGHT, COLOUR_SELECTION);
    draw_sunken(area.x, y, area.width, GROOVE_HEIGHT);
    draw_box(x, area.y, HANDLE_WIDTH, area.height);
    fill(x + HANDLE_WIDTH / 2, area.y + 6, 1, area.height - 12,
         enabled ? COLOUR_TEXT : COLOUR_SHADE);
}

bool slider_pointer(struct slider *slider, struct area area, const struct pointer *pointer)
{
    int x = pointer->x - area.x;
    if (!slider->dragging) {
        if (pointer->action != POINTER_PRESSED || pointer->button != BUTTON_LEFT ||
            !area_contains(area, pointer->x, pointer->y))
            return false;
        slider->dragging = true;
        slider->drag_x = x - handle_x(slider, area);
        if (slider->drag_x < 0 || slider->drag_x >= HANDLE_WIDTH) /* the handle jumps there */
            slider->drag_x = HANDLE_WIDTH / 2;
    }
    if (pointer->action != POINTER_WHEEL && pointer->action != POINTER_LEFT) {
        int range = area.width - HANDLE_WIDTH;
        x -= slider->drag_x;
        x = x < 0 ? 0 : x > range ? range : x;
        slider->value = (x * slider->max + range / 2) / range;
    }
    if (pointer->action == POINTER_RELEASED && pointer->button == BUTTON_LEFT)
        slider->dragging = false;
    return true;
}

/* --- Tool bars ------------------------------------------------------------- */

#define TOOL_SIZE 30
#define TOOL_GAP  10 /* between groups */

void toolbar_init(struct toolbar *bar, const struct tool tools[], int count)
{
    *bar = (struct toolbar){ tools, count, -1, -1, -1 };
}

static bool is_enabled(const struct toolbar *bar, int index, const struct window *window)
{
    return !bar->tools[index].is_enabled || bar->tools[index].is_enabled(window);
}

static struct area tool_area(const struct toolbar *bar, int index)
{
    struct area area = { 4, 3, TOOL_SIZE, TOOL_SIZE };
    for (int i = 1; i <= index; i++)
        area.x += TOOL_SIZE + (bar->tools[i].starts_group ? TOOL_GAP : 0);
    return area;
}

static int tool_at(const struct toolbar *bar, int x, int y)
{
    for (int i = 0; i < bar->count; i++) {
        if (area_contains(tool_area(bar, i), x, y))
            return i;
    }
    return -1;
}

void toolbar_draw(const struct toolbar *bar, const struct window *window)
{
    for (int i = 0; i < bar->count; i++) {
        struct area area = tool_area(bar, i);
        bool enabled = is_enabled(bar, i, window), pressed = enabled && i == bar->pressed;
        if (pressed)
            draw_sunken(area.x, area.y, area.width, area.height);
        else if (enabled && i == bar->hovered)
            draw_raised(area.x, area.y, area.width, area.height);
        draw_icon(bar->tools[i].icon, ICON_MEDIUM, area.x + 3 + pressed, area.y + 3 + pressed,
                  enabled);
        if (bar->tools[i].starts_group)
            draw_sunken(area.x - TOOL_GAP / 2 - 1, area.y + 2, 2, area.height - 4);
    }
}

const char *toolbar_help(const struct toolbar *bar)
{
    return bar->hovered >= 0 ? bar->tools[bar->hovered].help : NULL;
}

bool toolbar_pointer(struct toolbar *bar, struct window *window, const struct pointer *pointer,
                     struct area help)
{
    int index = pointer->action == POINTER_LEFT ? -1 : tool_at(bar, pointer->x, pointer->y);
    bool is_left = pointer->button == BUTTON_LEFT;
    if (pointer->action == POINTER_PRESSED && is_left)
        bar->used = index;
    int pressed = pointer->held & BUTTON_LEFT && index == bar->used ? index : -1;
    if (index != bar->hovered || pressed != bar->pressed) {
        window_area_changed(window, (struct area){ 0, 0, window->frame.width, TOOLBAR_HEIGHT });
        window_area_changed(window, help);
    }
    bar->hovered = index;
    bar->pressed = pressed;
    if (pointer->action == POINTER_RELEASED && is_left && bar->used >= 0) {
        int used = bar->used;
        bar->used = -1;
        if (used == index && is_enabled(bar, index, window))
            bar->tools[index].action(window);
        return true;
    }
    return index >= 0 || bar->used >= 0;
}
