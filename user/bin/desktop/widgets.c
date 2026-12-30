#include "desktop.h"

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

void field_draw(const struct text_field *field, struct area area)
{
    fill(area.x, area.y, area.width, area.height, COLOUR_PAPER);
    int x = area.x + FIELD_MARGIN - hidden_width(field, area), y = area.y + 4;
    if (field->selected)
        fill(x, y - 1, text_width(&font_regular, field->text, (size_t)field->length), TEXT_HEIGHT,
             COLOUR_SELECTION);
    draw_text(&font_regular, x, y, field->text, (size_t)field->length,
              field->selected ? COLOUR_SELECTED : COLOUR_TEXT);
    fill(x + text_width(&font_regular, field->text, (size_t)field->cursor), y - 1, 1,
         TEXT_HEIGHT, COLOUR_TEXT);
    /* These come last, to hide what goes beyond them. */
    draw_sunken(area.x, area.y, area.width, area.height);
    draw_outline(area.x + 1, area.y + 1, area.width - 2, area.height - 2, COLOUR_OUTLINE);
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
    if (!is_character || field->length == NAME_MAX)
        return;
    memmove(field->text + field->cursor + 1, field->text + field->cursor,
            (size_t)(field->length - field->cursor) + 1);
    field->text[field->cursor++] = (char)key->code;
    field->length++;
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

void button_draw(struct area area, const char *text, bool is_default, bool pressed)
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
    draw_text(&font_regular,
              area.x + (area.width - text_width(&font_regular, text, length)) / 2 + pressed,
              area.y + (area.height - TEXT_HEIGHT) / 2 + pressed, text, length, COLOUR_TEXT);
}
