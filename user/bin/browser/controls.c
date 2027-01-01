#include "browser.h"

/* Fields, buttons and lists to choose from in forms. They look like those of other programs. */

#define FIELD_HEIGHT 22
#define BOX_SIZE     13 /* of check boxes */
#define TEXT_MARGIN  5
#define LINE_HEIGHT  TEXT_HEIGHT

static int most(int a, int b)
{
    return a > b ? a : b;
}

static struct text attribute_text(const struct node *node, const char *name)
{
    const char *value = node_attribute(node, name);
    return (struct text){ value ? value : "", value ? strlen(value) : 0 };
}

/* --- Finding them ------------------------------------------------------------- */

static enum control_type input_type(const struct node *node)
{
    static const struct {
        const char *name;
        enum control_type type;
    } types[] = {
        { "password", CONTROL_PASSWORD }, { "checkbox", CONTROL_CHECK_BOX },
        { "radio", CONTROL_RADIO }, { "submit", CONTROL_BUTTON }, { "reset", CONTROL_BUTTON },
        { "button", CONTROL_BUTTON }, { "image", CONTROL_BUTTON }, { "file", CONTROL_BUTTON },
        { "hidden", CONTROL_HIDDEN },
    };
    struct text type = attribute_text(node, "type");
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
        if (text_is(type, types[i].name))
            return types[i].type;
    }
    return CONTROL_FIELD;
}

struct node *select_option(struct node *select, int index)
{
    for (struct node *node = select->first; node; node = node_next(node, select)) {
        if (node->name && node->tag == TAG_OPTION && index-- == 0)
            return node;
    }
    return NULL;
}

/* What it is at first, and after a reset. */
static void set_initial(struct node *node)
{
    struct control *control = node->control;
    control->is_changed = false;
    const char *value = node_attribute(node, "value");
    control->is_checked = (control->type == CONTROL_CHECK_BOX || control->type == CONTROL_RADIO) &&
                          node_attribute(node, "checked");
    if (control->field) {
        field_set(control->field, value ? value : "");
        control->field->selected = false;
    }
    if (control->type == CONTROL_TEXT_AREA) {
        size_t length = 0;
        for (const struct node *child = node->first; child; child = child->next) {
            size_t count = child->name ? 0 : child->length;
            if (count > MAX_TEXT_AREA - 1 - length)
                count = MAX_TEXT_AREA - 1 - length;
            memcpy(control->text + length, child->text, count);
            length += count;
        }
        control->text[length] = '\0';
        control->length = (int)length;
        control->cursor = control->scroll = 0;
    }
    if (control->type == CONTROL_SELECT) {
        control->chosen = select_option(node, 0);
        for (struct node *option = node->first; option; option = node_next(option, node)) {
            if (option->name && option->tag == TAG_OPTION && node_attribute(option, "selected"))
                control->chosen = option;
        }
    }
}

static void update_type(struct page *page, struct node *node)
{
    struct control *control = node->control;
    if (node->tag == TAG_INPUT)
        control->type = input_type(node);
    control->is_disabled = node_attribute(node, "disabled") ||
                           (node->tag == TAG_INPUT &&
                            text_is(attribute_text(node, "type"), "file"));
    if ((control->type == CONTROL_FIELD || control->type == CONTROL_PASSWORD) && !control->field)
        control->field = arena_get(&page->arena, sizeof(*control->field));
}

static void start_control(struct page *page, struct node *node)
{
    if (!node->name || (node->tag != TAG_INPUT && node->tag != TAG_BUTTON &&
                        node->tag != TAG_SELECT && node->tag != TAG_TEXTAREA))
        return;
    struct control *control = arena_get(&page->arena, sizeof(*control));
    control->type = node->tag == TAG_BUTTON ? CONTROL_BUTTON
                  : node->tag == TAG_SELECT ? CONTROL_SELECT : CONTROL_TEXT_AREA;
    if (control->type == CONTROL_TEXT_AREA)
        control->text = arena_get(&page->arena, MAX_TEXT_AREA);
    node->control = control;
    update_type(page, node);
    set_initial(node);
}

void controls_start(struct page *page)
{
    for (struct node *node = page->root; node; node = node_next(node, page->root))
        start_control(page, node);
}

void control_update(struct page *page, struct node *node)
{
    struct control *control = node->control;
    if (!control) {
        start_control(page, node);
        return;
    }
    update_type(page, node);
    bool has_choice = control->type == CONTROL_SELECT && control->chosen &&
                      node_above(control->chosen, TAG_SELECT) == node;
    if (!control->is_changed || (control->type == CONTROL_SELECT && !has_choice)) {
        bool is_changed = control->is_changed;
        set_initial(node);
        control->is_changed = is_changed;
    }
}

struct text control_text(struct page *page, const struct node *node)
{
    const struct control *control = node->control;
    if (control->type == CONTROL_TEXT_AREA)
        return (struct text){ control->text, (size_t)control->length };
    if (control->type != CONTROL_SELECT && control->type != CONTROL_HIDDEN &&
        control->type != CONTROL_BUTTON && control->field)
        return (struct text){ control->field->text, (size_t)control->field->length };
    if (control->type == CONTROL_SELECT) {
        if (!control->chosen)
            return (struct text){ "", 0 };
        if (!node_attribute(control->chosen, "value")) {
            const char *text = node_text(&page->layout, control->chosen);
            return (struct text){ text, strlen(text) };
        }
        return attribute_text(control->chosen, "value");
    }
    bool is_switch = control->type == CONTROL_CHECK_BOX || control->type == CONTROL_RADIO;
    if (is_switch && !node_attribute(node, "value"))
        return (struct text){ "on", 2 };
    return attribute_text(node, "value");
}

void control_set_text(struct page *page, struct node *node, const char *text)
{
    struct control *control = node->control;
    if (control->type == CONTROL_TEXT_AREA) {
        control->length = control->cursor = control->scroll = 0;
        control->text[0] = '\0';
        control_insert(node, text, strlen(text));
    } else if (control->type == CONTROL_SELECT) {
        struct text wanted = { text, strlen(text) };
        struct node *option;
        for (int i = 0; (option = select_option(node, i)); i++) {
            control->chosen = option;
            struct text value = control_text(page, node);
            if (value.length == wanted.length &&
                memcmp(value.start, wanted.start, wanted.length) == 0)
                break;
        }
        control->chosen = option; /* or NULL, so nothing is chosen */
    } else if (control->type == CONTROL_FIELD || control->type == CONTROL_PASSWORD) {
        field_set(control->field, text);
        control->field->selected = false;
    } else {
        node_set_attribute(page, node, "value", text);
        return;
    }
    control->is_changed = true;
}

struct node *control_form(struct page *page, struct node *node)
{
    const char *id = node_attribute(node, "form");
    if (!id)
        return node_above(node, TAG_FORM);
    for (struct node *form = page->root; form; form = node_next(form, page->root)) {
        if (form->name && form->tag == TAG_FORM && form->id && strcmp(form->id->text, id) == 0)
            return form;
    }
    return NULL;
}

void controls_reset(struct page *page, struct node *form)
{
    for (struct node *node = page->root; node; node = node_next(node, page->root)) {
        if (node->control && control_form(page, node) == form)
            set_initial(node);
    }
}

struct node *control_of_label(struct page *page, struct node *label)
{
    const char *id = node_attribute(label, "for");
    struct node *top = id ? page->root : label;
    for (struct node *node = top->first; node; node = node_next(node, top)) {
        if (node->control && (!id || (node->id && strcmp(node->id->text, id) == 0)))
            return node;
    }
    return NULL;
}

bool control_takes_text(const struct node *node)
{
    const struct control *control = node ? node->control : NULL;
    return control && !control->is_disabled &&
           (control->type == CONTROL_FIELD || control->type == CONTROL_PASSWORD ||
            control->type == CONTROL_TEXT_AREA);
}

struct node *control_next(struct page *page, struct node *node)
{
    struct node *first = NULL;
    bool is_after = !node;
    for (struct node *other = page->root; other; other = node_next(other, page->root)) {
        if (other == node) {
            is_after = true;
        } else if (control_takes_text(other) && other->box) {
            if (is_after)
                return other;
            if (!first)
                first = other;
        }
    }
    return first;
}

/* --- What they look like -------------------------------------------------------- */

void option_text(const struct node *option, char *text, size_t size)
{
    const char *label = node_attribute(option, "label");
    size_t length = 0;
    if (label && label[0]) {
        snprintf(text, size, "%s", label);
        return;
    }
    for (const struct node *node = option->first; node; node = node_next(node, option)) {
        for (size_t i = 0; i < node->length && length + 1 < size; i++) {
            char c = node->text[i];
            if (!is_blank(c))
                text[length++] = c;
            else if (length > 0 && text[length - 1] != ' ')
                text[length++] = ' ';
        }
    }
    text[length] = '\0';
}

static int number_attribute(const struct node *node, const char *name, int other)
{
    const char *value = node_attribute(node, name);
    int number = value ? parse_int(value, other) : other;
    return number > 0 && number < 500 ? number : other;
}

void control_size(const struct node *node, int *width, int *height)
{
    *height = FIELD_HEIGHT;
    switch (node->control->type) {
    case CONTROL_CHECK_BOX:
    case CONTROL_RADIO:
        *width = *height = BOX_SIZE;
        break;
    case CONTROL_TEXT_AREA:
        *width = number_attribute(node, "cols", 20) * 7 + SCROLLBAR_WIDTH;
        *height = number_attribute(node, "rows", 2) * LINE_HEIGHT + 8;
        break;
    case CONTROL_SELECT: {
        int widest = 20;
        for (const struct node *option = node->first; option; option = node_next(option, node)) {
            /* The texts have to be trimmed for the width, so only a little is taken for each. */
            if (option->name || !option->parent->name || option->parent->tag != TAG_OPTION)
                continue;
            struct text text = text_trim((struct text){ option->text, option->length });
            widest = most(widest, text_width(&font_regular, text.start, text.length));
        }
        *width = (widest < 400 ? widest : 400) + 2 * TEXT_MARGIN + 20;
        break;
    }
    default:
        *width = number_attribute(node, "size", 20) * 7 + 2 * TEXT_MARGIN;
    }
}

int control_baseline(const struct node *node, int height)
{
    enum control_type type = node->control->type;
    bool has_line = type == CONTROL_FIELD || type == CONTROL_PASSWORD || type == CONTROL_SELECT;
    return has_line ? (height - TEXT_HEIGHT) / 2 + font_regular.ascent : -1;
}

static void draw_field_frame(struct area area, bool enabled)
{
    fill(area.x, area.y, area.width, area.height, enabled ? COLOUR_PAPER : COLOUR_FACE);
    draw_sunken(area.x, area.y, area.width, area.height);
    draw_outline(area.x + 1, area.y + 1, area.width - 2, area.height - 2, COLOUR_OUTLINE);
}

/* The part of a field for its text, which is in the middle if there is more room than needed. */
static struct area text_area(struct area area)
{
    int height = area.height < FIELD_HEIGHT ? area.height : FIELD_HEIGHT;
    return (struct area){ area.x, area.y + (area.height - height) / 2, area.width, height };
}

/* What is shown of a password: as many dots. */
static void hide(struct text_field *field)
{
    int characters = 0, cursor = 0;
    for (int i = 0; i < field->length; i++) {
        if ((field->text[i] & 0xC0) == 0x80)
            continue;
        cursor += i < field->cursor;
        field->text[characters++] = '*';
    }
    field->text[characters] = '\0';
    field->length = characters;
    field->cursor = cursor;
}

static int hidden_width(const struct text_field *field, int width)
{
    int before = text_width(&font_regular, field->text, (size_t)field->cursor);
    return before < width ? 0 : before - width + 1;
}

static void draw_field(const struct node *node, struct area area, bool has_focus)
{
    const struct control *control = node->control;
    struct text_field field = *control->field;
    struct text hint = attribute_text(node, "placeholder");
    struct area before = drawn_area(), inside = text_area(area);
    if (control->type == CONTROL_PASSWORD)
        hide(&field);
    draw_field_frame(area, !control->is_disabled);
    draw_only((struct area){ area.x + 2, area.y + 2, area.width - 4, area.height - 4 });
    int y = inside.y + (inside.height - TEXT_HEIGHT) / 2;
    int x = area.x + TEXT_MARGIN -
            (has_focus ? hidden_width(&field, area.width - 2 * TEXT_MARGIN) : 0);
    size_t length = (size_t)field.length;
    if (field.selected && has_focus)
        fill(x, y, text_width(&font_regular, field.text, length), TEXT_HEIGHT, COLOUR_SELECTION);
    if (length > 0)
        draw_text(&font_regular, x, y, field.text, length,
                  field.selected && has_focus ? COLOUR_SELECTED : COLOUR_TEXT);
    else
        draw_text(&font_regular, x, y, hint.start, hint.length, COLOUR_SHADE);
    if (has_focus)
        fill(x + text_width(&font_regular, field.text, (size_t)field.cursor), y, 1, TEXT_HEIGHT,
             COLOUR_TEXT);
    set_drawn_area(before);
}

/* Go through the lines of a text area. Returns whether there is one more at `*start`. */
static bool next_line(const struct control *control, int width, int *start, int *length)
{
    if (*start > control->length)
        return false;
    const char *text = control->text + *start;
    *length = (int)line_length(&font_regular, text, width);
    if (!text[0])
        *length = 0;
    return true;
}

/* Where the line after this one starts. */
static int after_line(const struct control *control, int start, int length)
{
    int next = start + length;
    if (next >= control->length)
        return control->text[next] == '\n' ? next + 1 : control->length + 1;
    return control->text[next] == '\n' || control->text[next] == ' ' ? next + 1 : next;
}

static int area_lines(struct area area)
{
    return most((area.height - 8) / LINE_HEIGHT, 1);
}

static void draw_text_area(const struct node *node, struct area area, bool has_focus)
{
    const struct control *control = node->control;
    int start = 0, length, line = 0, y = area.y + 4, width = area.width - 2 * TEXT_MARGIN;
    struct area before = drawn_area();
    struct text hint = attribute_text(node, "placeholder");
    draw_field_frame(area, !control->is_disabled);
    draw_only((struct area){ area.x + 2, area.y + 2, area.width - 4, area.height - 4 });
    if (control->length == 0)
        draw_text(&font_regular, area.x + TEXT_MARGIN, y, hint.start, hint.length, COLOUR_SHADE);
    for (; next_line(control, width, &start, &length); line++) {
        int next = after_line(control, start, length);
        if (line >= control->scroll) {
            const char *text = control->text + start;
            draw_text(&font_regular, area.x + TEXT_MARGIN, y, text, (size_t)length, COLOUR_TEXT);
            if (has_focus && control->cursor >= start && control->cursor < next)
                fill(area.x + TEXT_MARGIN + text_width(&font_regular, text,
                                                       (size_t)(control->cursor - start)),
                     y, 1, TEXT_HEIGHT, COLOUR_TEXT);
            y += LINE_HEIGHT;
        }
        if (y >= area.y + area.height)
            break;
        start = next;
    }
    set_drawn_area(before);
}

static void draw_select(const struct node *node, struct area area)
{
    static const char *const arrow[] = { "#######", " ##### ", "  ###  ", "   #   " };
    const struct control *control = node->control;
    char text[256] = "", shown[256];
    int width = area.width - 20;
    draw_field_frame(area, !control->is_disabled);
    if (control->chosen)
        option_text(control->chosen, text, sizeof(text));
    shorten_text(&font_regular, text, width - 2 * TEXT_MARGIN, shown, sizeof(shown));
    draw_text(&font_regular, area.x + TEXT_MARGIN, area.y + (area.height - TEXT_HEIGHT) / 2, shown,
              strlen(shown), control->is_disabled ? COLOUR_SHADE : COLOUR_TEXT);
    struct area button = { area.x + area.width - 20, area.y + 2, 18, area.height - 4 };
    fill(button.x, button.y, button.width, button.height, COLOUR_FACE);
    draw_raised(button.x, button.y, button.width, button.height);
    draw_pattern(button.x + 5, button.y + button.height / 2 - 2, arrow, 4, COLOUR_TEXT);
}

static void draw_check_box(const struct control *control, struct area area)
{
    static const char *const mark[] = {
        "       #", "      ##", "#    ## ", "##  ##  ", " ####   ", "  ##    ",
    };
    int x = area.x + (area.width - BOX_SIZE) / 2, y = area.y + (area.height - BOX_SIZE) / 2;
    draw_field_frame((struct area){ x, y, BOX_SIZE, BOX_SIZE }, !control->is_disabled);
    if (control->is_checked)
        draw_pattern(x + 3, y + 4, mark, 6, control->is_disabled ? COLOUR_SHADE : COLOUR_TEXT);
}

void control_draw(const struct node *node, struct area area, bool has_focus)
{
    const struct control *control = node->control;
    switch (control->type) {
    case CONTROL_FIELD:
    case CONTROL_PASSWORD:
        draw_field(node, area, has_focus);
        break;
    case CONTROL_TEXT_AREA:
        draw_text_area(node, area, has_focus);
        break;
    case CONTROL_SELECT:
        draw_select(node, area);
        break;
    case CONTROL_CHECK_BOX:
        draw_check_box(control, area);
        break;
    case CONTROL_RADIO:
        option_draw(area.x + (area.width - 12) / 2, area.y + (area.height - 12) / 2 - 2, "",
                    control->is_checked, !control->is_disabled);
        break;
    default:
        break;
    }
}

/* --- Changing them ----------------------------------------------------------------- */

void control_insert(struct node *node, const char *text, size_t length)
{
    struct control *control = node->control;
    control->is_changed = true;
    if (control->field) {
        size_t line = 0; /* there is only one in a field */
        while (line < length && text[line] != '\n')
            line++;
        field_insert(control->field, text, line);
        return;
    }
    size_t room = (size_t)(MAX_TEXT_AREA - 1 - control->length);
    if (length > room) {
        length = room;
        while (length > 0 && (text[length] & 0xC0) == 0x80)
            length--;
    }
    memmove(control->text + control->cursor + length, control->text + control->cursor,
            (size_t)(control->length - control->cursor) + 1);
    memcpy(control->text + control->cursor, text, length);
    control->cursor += (int)length;
    control->length += (int)length;
}

/* The position of the character before or after, as one can have several bytes. */
static int step(const struct control *control, int position, int direction)
{
    do {
        position += direction;
    } while (position > 0 && position < control->length &&
             (control->text[position] & 0xC0) == 0x80);
    return position < 0 ? 0 : position > control->length ? control->length : position;
}

static void remove_text(struct control *control, int from, int to)
{
    memmove(control->text + from, control->text + to, (size_t)(control->length - to) + 1);
    control->length -= to - from;
    control->cursor = from;
}

/* The line that the cursor is on, or the start of another one. */
static int find_line(const struct control *control, int width, int wanted, int *line_start)
{
    int start = 0, length, line = 0;
    while (next_line(control, width, &start, &length)) {
        int next = after_line(control, start, length);
        *line_start = start;
        if (wanted >= 0 ? line == wanted : control->cursor < next)
            return line;
        start = next;
        line++;
    }
    return line > 0 ? line - 1 : 0;
}

static bool edit_text_area(struct node *node, const struct key *key)
{
    struct control *control = node->control;
    int width = (node->box ? node->box->width : 100) - 2 * TEXT_MARGIN;
    int start = 0, target = 0, line = find_line(control, width, -1, &start);
    switch (key->code) {
    case KEY_LEFT:
        control->cursor = step(control, control->cursor, -1);
        break;
    case KEY_RIGHT:
        control->cursor = step(control, control->cursor, 1);
        break;
    case KEY_HOME:
        control->cursor = start;
        break;
    case KEY_END:
        control->cursor = start + (int)line_length(&font_regular, control->text + start, width);
        if (control->cursor > control->length)
            control->cursor = control->length;
        break;
    case KEY_UP:
    case KEY_DOWN: {
        int column = control->cursor - start;
        if (line == 0 && key->code == KEY_UP)
            break;
        find_line(control, width, key->code == KEY_UP ? line - 1 : line + 1, &target);
        int length = control->text[target]
                         ? (int)line_length(&font_regular, control->text + target, width) : 0;
        control->cursor = target + (column < length ? column : length);
        while (control->cursor > 0 && (control->text[control->cursor] & 0xC0) == 0x80)
            control->cursor--;
        break;
    }
    case KEY_BACKSPACE:
        remove_text(control, step(control, control->cursor, -1), control->cursor);
        break;
    case KEY_DELETE: {
        int cursor = control->cursor;
        remove_text(control, cursor, step(control, cursor, 1));
        break;
    }
    case KEY_ENTER:
        control_insert(node, "\n", 1);
        break;
    default:
        if (key->code < ' ' || key->code > '~')
            return false;
        control_insert(node, &(char){ (char)key->code }, 1);
    }
    line = find_line(control, width, -1, &start);
    int visible = node->box ? area_lines((struct area){ 0, 0, 0, node->box->height }) : 1;
    if (line < control->scroll)
        control->scroll = line;
    else if (line >= control->scroll + visible)
        control->scroll = line - visible + 1;
    return true;
}

bool control_key(struct node *node, const struct key *key)
{
    if (!control_takes_text(node))
        return false;
    node->control->is_changed = true;
    if (node->control->type == CONTROL_TEXT_AREA)
        return edit_text_area(node, key);
    field_key(node->control->field, key);
    return true;
}

static void click_text_area(struct control *control, struct area area,
                            const struct pointer *pointer)
{
    int width = area.width - 2 * TEXT_MARGIN, start = 0;
    int row = control->scroll + most(pointer->y - area.y - 4, 0) / LINE_HEIGHT;
    find_line(control, width, row, &start);
    int length = control->text[start]
                     ? (int)line_length(&font_regular, control->text + start, width) : 0;
    int position = start;
    while (position < start + length) {
        int next = step(control, position, 1);
        int left = text_width(&font_regular, control->text + start, (size_t)(position - start));
        int right = text_width(&font_regular, control->text + start, (size_t)(next - start));
        if (pointer->x - area.x - TEXT_MARGIN < (left + right) / 2)
            break;
        position = next;
    }
    control->cursor = position;
}

void control_choose(struct page *page, struct node *node)
{
    const char *name = node_attribute(node, "name");
    const struct node *form = control_form(page, node);
    for (struct node *other = page->root; other && name; other = node_next(other, page->root)) {
        const char *other_name = other->control && other->control->type == CONTROL_RADIO
                                     ? node_attribute(other, "name") : NULL;
        if (other_name && strcmp(name, other_name) == 0 && control_form(page, other) == form) {
            other->control->is_checked = false;
            other->control->is_changed = true;
        }
    }
    node->control->is_checked = node->control->is_changed = true;
}

bool control_click(struct page *page, struct node *node, struct area area,
                   const struct pointer *pointer)
{
    struct control *control = node->control;
    if (control->is_disabled)
        return false;
    switch (control->type) {
    case CONTROL_FIELD:
    case CONTROL_PASSWORD: {
        struct text_field shown = *control->field;
        if (control->type == CONTROL_PASSWORD)
            hide(&shown);
        field_pointer(&shown, area, pointer);
        if (control->type == CONTROL_FIELD) {
            *control->field = shown;
            return true;
        }
        control->field->cursor = 0; /* go to the character with the same number */
        for (int left = shown.cursor; left > 0; left--)
            field_key(control->field, &(struct key){ .code = KEY_RIGHT });
        control->field->selected = shown.selected;
        return true;
    }
    case CONTROL_TEXT_AREA:
        click_text_area(control, area, pointer);
        return true;
    case CONTROL_CHECK_BOX:
        control->is_checked = !control->is_checked;
        control->is_changed = true;
        return true;
    case CONTROL_RADIO:
        control_choose(page, node);
        return true;
    default:
        return false;
    }
}

/* --- Sending a form ------------------------------------------------------------------ */

static void put_character(struct output *output, char c)
{
    put(output, &c, 1);
}

/* Letters and digits stay as they are, others become codes. */
static void put_encoded(struct output *output, struct text text)
{
    static const char digits[] = "0123456789ABCDEF";
    for (size_t i = 0; i < text.length; i++) {
        char c = text.start[i];
        if (is_letter(c) || is_digit(c) || c == '-' || c == '_' || c == '.' || c == '*') {
            put_character(output, c);
        } else if (c == ' ') {
            put_character(output, '+');
        } else {
            if (c == '\n') { /* the end of a line is two characters here */
                put_character(output, '%');
                put_character(output, '0');
                put_character(output, 'D');
            }
            put_character(output, '%');
            put_character(output, digits[(uint8_t)c >> 4]);
            put_character(output, digits[c & 15]);
        }
    }
}

static void put_pair(struct output *output, const char *name, struct text value)
{
    if (output->length > 0)
        put_character(output, '&');
    put_encoded(output, (struct text){ name, strlen(name) });
    put_character(output, '=');
    put_encoded(output, value);
}

/* What a control adds to the form. Returns false if that is nothing. */
static bool control_value(struct page *page, const struct node *node, const struct node *button,
                          struct text *value)
{
    const struct control *control = node->control;
    *value = control_text(page, node);
    switch (control->type) {
    case CONTROL_CHECK_BOX:
    case CONTROL_RADIO:
        return control->is_checked;
    case CONTROL_SELECT:
        return control->chosen;
    case CONTROL_BUTTON:
        return node == button;
    default:
        return true;
    }
}

const char *form_submit(struct page *page, struct node *form, struct node *button,
                        struct submission *submission)
{
    const char *action = button ? node_attribute(button, "formaction") : NULL;
    if (!action)
        action = node_attribute(form, "action");
    struct text method = attribute_text(form, "method");
    if (button && node_attribute(button, "formmethod"))
        method = attribute_text(button, "formmethod");
    *submission = (struct submission){ 0 };
    if (!url_resolve(action && action[0] ? page->base : page->address, action ? action : "",
                     submission->address))
        return "The form has no valid address.";

    struct output output = { 0 };
    for (struct node *node = page->root; node; node = node_next(node, page->root)) {
        struct text value;
        const char *name = node->control && !node->control->is_disabled
                               ? node_attribute(node, "name") : NULL;
        if (name && name[0] && control_form(page, node) == form &&
            control_value(page, node, button, &value))
            put_pair(&output, name, value);
    }
    if (output.is_partial) {
        free(output.text);
        return "There is not enough memory to send the form.";
    }
    if (text_is(method, "post")) {
        submission->form = output.text ? output.text : malloc(1);
        submission->form_length = output.length;
        return submission->form ? NULL : "There is not enough memory to send the form.";
    }
    /* What has been filled in takes the place of the part after the question mark. */
    size_t length = 0;
    while (submission->address[length] && submission->address[length] != '?' &&
           submission->address[length] != '#')
        length++;
    bool fits = length + output.length + 2 <= sizeof(submission->address);
    if (fits) {
        submission->address[length] = '?';
        if (output.length > 0)
            memcpy(submission->address + length + 1, output.text, output.length);
        submission->address[length + 1 + output.length] = '\0';
    }
    free(output.text);
    return fits ? NULL : "There is too much in the form for its address.";
}
