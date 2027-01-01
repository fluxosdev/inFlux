#include "browser.h"

/*
 * Making boxes for the elements of a page. Mostly that is one for each, but some are missing in the
 * tree: text between blocks gets a block of its own, and cells without a table get one.
 */

static struct page *page; /* that this is about */

static struct box *new_box(enum box_type type, const struct style *style, struct node *node)
{
    bool is_text = type == BOX_TEXT || type == BOX_BREAK;
    struct box *box = arena_get(&page->layout, is_text ? TEXT_BOX_SIZE : sizeof(*box));
    box->type = type;
    box->style = style;
    box->node = node;
    if (is_text)
        return box;
    box->inner_height = box->baseline = box->first_baseline = -1;
    box->laid_width = box->laid_height = -2;
    box->row_span = box->column_span = 1;
    return box;
}

static void append(struct box *parent, struct box *box)
{
    box->parent = parent;
    box->next = NULL;
    if (parent->last)
        parent->last->next = box;
    else
        parent->first = box;
    parent->last = box;
}

/* The style of a box that no element has: only what is inherited. */
static const struct style *anonymous_style(const struct style *parent)
{
    if (parent->anonymous)
        return parent->anonymous;
    struct style *style = arena_get(&page->layout, sizeof(*style));
    style_start(style, parent);
    style->display = DISPLAY_BLOCK;
    style->decoration = parent->decoration;
    style->font = parent->font;
    ((struct style *)parent)->anonymous = style;
    return style;
}

static struct box *new_anonymous(enum box_type type, const struct box *parent)
{
    struct box *box = new_box(type, anonymous_style(parent->style), NULL);
    box->is_anonymous = true;
    return box;
}

static void add_text(struct box *parent, const struct style *style, struct node *node,
                     const char *text)
{
    struct box *box = new_box(BOX_TEXT, style, node);
    box->text = (struct text){ text, strlen(text) };
    append(parent, box);
}

/* --- What is missing --------------------------------------------------------- */

bool box_is_blank(const struct box *box)
{
    if (box->type != BOX_TEXT)
        return false;
    enum white_space space = (enum white_space)box->style->white_space;
    if (space == SPACE_PRE || space == SPACE_PRE_WRAP || space == SPACE_BREAK_SPACES)
        return false;
    for (size_t i = 0; i < box->text.length; i++) {
        if (!is_blank(box->text.start[i]))
            return false;
    }
    return true;
}

static bool is_out_of_flow(const struct box *box)
{
    return box->is_floating || box->is_absolute;
}

static bool is_block(const struct box *box)
{
    return !is_out_of_flow(box) && !box->is_inline && box->type != BOX_INLINE &&
           box->type != BOX_TEXT && box->type != BOX_BREAK;
}

static bool is_table_part(const struct box *box)
{
    return !is_out_of_flow(box) && (box->type == BOX_ROW_GROUP || box->type == BOX_ROW ||
                                    box->is_cell || box->is_caption);
}

typedef bool fits(const struct box *box);

/* Put all children that do not fit into new boxes, each for as many as there are in a row. */
static void wrap(struct box *box, fits *is_right, enum box_type type, bool is_cell,
                 void (*fix)(struct box *box))
{
    struct box *child = box->first, *around = NULL, *next;
    box->first = box->last = NULL;
    for (; child; child = next) {
        next = child->next;
        if (is_right(child) || child->is_absolute) {
            around = NULL;
            append(box, child);
            continue;
        }
        if (box_is_blank(child)) {
            if (around) /* between two words, for example */
                append(around, child);
            continue;
        }
        if (!around) {
            around = new_anonymous(type, box);
            around->is_cell = is_cell;
            append(box, around);
        }
        append(around, child);
    }
    for (child = box->first; child; child = child->next) {
        if (child->is_anonymous && child->type == type && child->is_cell == is_cell &&
            !child->has_lines)
            fix(child);
    }
}

static void fix_block(struct box *box);

static bool is_cell(const struct box *box)
{
    return box->is_cell;
}

static bool is_row(const struct box *box)
{
    return box->type == BOX_ROW;
}

static bool is_in_table(const struct box *box)
{
    return box->type == BOX_ROW || box->type == BOX_ROW_GROUP || box->is_caption;
}

static void fix_row(struct box *box)
{
    wrap(box, is_cell, BOX_BLOCK, true, fix_block);
}

static void fix_group(struct box *box)
{
    wrap(box, is_row, BOX_ROW, false, fix_row);
}

static void fix_table(struct box *box)
{
    wrap(box, is_in_table, BOX_ROW, false, fix_row);
}

static bool is_no_table_part(const struct box *box)
{
    return !is_table_part(box);
}

/* A block contains either only blocks or only parts of lines. */
static void fix_block(struct box *box)
{
    bool has_blocks = false, has_parts = false;
    for (const struct box *child = box->first; child; child = child->next)
        has_parts |= is_table_part(child);
    if (has_parts)
        wrap(box, is_no_table_part, BOX_TABLE, false, fix_table);
    for (const struct box *child = box->first; child; child = child->next)
        has_blocks |= is_block(child);
    if (!has_blocks) {
        if (box->type == BOX_BLOCK)
            box->has_lines = box->first;
        return;
    }
    if (box->type == BOX_INLINE) { /* such as a link around blocks */
        box->type = BOX_BLOCK;
        box->ignores_size = true;
    }

    struct box *child = box->first, *next;
    box->first = box->last = NULL;
    while (child) {
        if (is_block(child)) {
            next = child->next;
            append(box, child);
            child = next;
            continue;
        }
        bool has_text = false;
        const struct box *end = child;
        for (; end && !is_block(end); end = end->next)
            has_text |= !is_out_of_flow(end) && !box_is_blank(end);
        struct box *around = has_text ? new_anonymous(BOX_BLOCK, box) : NULL;
        if (around) {
            around->has_lines = true;
            append(box, around);
        }
        for (; child != end; child = next) {
            next = child->next;
            if (around)
                append(around, child);
            else if (is_out_of_flow(child))
                append(box, child);
        }
    }
}

/* In a flexible box or a grid, each child is a block, and so is text between them. */
static void fix_flex(struct box *box)
{
    struct box *child = box->first, *around = NULL, *next;
    box->first = box->last = NULL;
    for (; child; child = next) {
        next = child->next;
        if (is_block(child) || child->is_absolute) {
            around = NULL;
            append(box, child);
            continue;
        }
        if (!around && box_is_blank(child))
            continue;
        if (!around) {
            around = new_anonymous(BOX_BLOCK, box);
            around->has_lines = true;
            append(box, around);
        }
        append(around, child);
    }
}

static void fix_children(struct box *box)
{
    switch (box->type) {
    case BOX_TABLE:
        fix_table(box);
        break;
    case BOX_ROW_GROUP:
        fix_group(box);
        break;
    case BOX_ROW:
        fix_row(box);
        break;
    case BOX_FLEX:
    case BOX_GRID:
        fix_flex(box);
        break;
    default:
        fix_block(box);
    }
}

/* --- Lists ------------------------------------------------------------------- */

static const char *copy_marker(const char *text)
{
    return arena_copy(&page->layout, text, strlen(text));
}

/* Letters count like a, b, ..., z, aa, ab, ... */
static const char *letter_marker(int number, char first)
{
    char text[16];
    size_t i = sizeof(text);
    text[--i] = '\0';
    text[--i] = '.';
    for (; number > 0 && i > 0; number = (number - 1) / 26)
        text[--i] = (char)(first + (number - 1) % 26);
    return copy_marker(text + i);
}

static const char *roman_marker(int number, bool is_upper)
{
    static const struct {
        int value;
        char text[3];
    } digits[] = {
        { 1000, "m" }, { 900, "cm" }, { 500, "d" }, { 400, "cd" }, { 100, "c" }, { 90, "xc" },
        { 50, "l" }, { 40, "xl" }, { 10, "x" }, { 9, "ix" }, { 5, "v" }, { 4, "iv" }, { 1, "i" },
    };
    char text[24];
    size_t length = 0;
    for (size_t i = 0; i < sizeof(digits) / sizeof(digits[0]); i++) {
        for (; number >= digits[i].value; number -= digits[i].value) {
            for (const char *c = digits[i].text; *c; c++)
                text[length++] = is_upper ? (char)(*c - 'a' + 'A') : *c;
        }
    }
    text[length++] = '.';
    text[length] = '\0';
    return copy_marker(text);
}

static void add_marker(struct box *box, int number)
{
    const struct style *style = box->style;
    enum list_type type = (enum list_type)style->list_type;
    char text[16];
    const char *marker = "";
    if (type == LIST_NONE)
        return;
    bool is_symbol = type == LIST_DISC || type == LIST_CIRCLE || type == LIST_SQUARE;
    if ((type == LIST_LOWER_ROMAN || type == LIST_UPPER_ROMAN) && number > 0 && number < 4000)
        marker = roman_marker(number, type == LIST_UPPER_ROMAN);
    else if ((type == LIST_LOWER_ALPHA || type == LIST_LOWER_LATIN) && number > 0)
        marker = letter_marker(number, 'a');
    else if ((type == LIST_UPPER_ALPHA || type == LIST_UPPER_LATIN) && number > 0)
        marker = letter_marker(number, 'A');
    else if (!is_symbol) {
        snprintf(text, sizeof(text), type == LIST_DECIMAL_LEADING_ZERO ? "%02d." : "%d.", number);
        marker = copy_marker(text);
    }
    if (style->list_inside) {
        snprintf(text, sizeof(text), "%s ", is_symbol ? "\u2022" : marker);
        add_text(box, style, box->node, copy_marker(text));
        return;
    }
    box->marker = (struct text){ marker, strlen(marker) };
    box->marker_type = (uint8_t)(is_symbol ? type : LIST_NONE);
}

/* --- The tree ----------------------------------------------------------------- */

static struct box *box_for(const struct style *style, struct node *node)
{
    enum display display = (enum display)style->display;
    enum box_type type = BOX_BLOCK;
    switch (display) {
    case DISPLAY_INLINE:
        type = BOX_INLINE;
        break;
    case DISPLAY_TABLE:
    case DISPLAY_INLINE_TABLE:
        type = BOX_TABLE;
        break;
    case DISPLAY_ROW_GROUP:
    case DISPLAY_HEADER_GROUP:
    case DISPLAY_FOOTER_GROUP:
        type = BOX_ROW_GROUP;
        break;
    case DISPLAY_ROW:
        type = BOX_ROW;
        break;
    case DISPLAY_FLEX:
    case DISPLAY_INLINE_FLEX:
        type = BOX_FLEX;
        break;
    case DISPLAY_GRID:
    case DISPLAY_INLINE_GRID:
        type = BOX_GRID;
        break;
    default:
        break;
    }
    struct box *box = new_box(type, style, node);
    box->is_inline = display == DISPLAY_INLINE_BLOCK || display == DISPLAY_INLINE_TABLE ||
                     display == DISPLAY_INLINE_FLEX || display == DISPLAY_INLINE_GRID;
    box->is_floating = style->floating;
    box->is_absolute = style->position == POSITION_ABSOLUTE || style->position == POSITION_FIXED;
    box->is_cell = display == DISPLAY_CELL;
    box->is_caption = display == DISPLAY_CAPTION;
    box->is_header = display == DISPLAY_HEADER_GROUP;
    box->is_footer = display == DISPLAY_FOOTER_GROUP;
    return box;
}

/* The box for ::before or ::after. */
static void add_pseudo(struct box *parent, const struct style *style, struct node *node)
{
    if (!style || style->display == DISPLAY_NONE)
        return;
    struct box *box = box_for(style, node);
    if (style->content[0])
        add_text(box, style, node, style->content);
    fix_children(box);
    append(parent, box);
}

static int limited(const char *value, int least, int most)
{
    int number = value ? parse_int(value, 1) : 1;
    return number < least ? least : number > most ? most : number;
}

/* The text on a button that is an <input>. */
static const char *button_text(const struct node *node)
{
    const char *type = node_attribute(node, "type"), *value = node_attribute(node, "value");
    struct text name = { type ? type : "", type ? strlen(type) : 0 };
    if (text_is(name, "image")) {
        const char *alt = node_attribute(node, "alt");
        return alt ? alt : "Submit";
    }
    if (text_is(name, "file"))
        return "Files cannot be sent";
    return value ? value : text_is(name, "reset") ? "Reset" : text_is(name, "submit") ? "Submit"
                                                                                      : "";
}

static void add_node(struct box *parent, struct node *node, int number);

static void add_children(struct box *box, struct node *node)
{
    const char *start = node->tag == TAG_OL ? node_attribute(node, "start") : NULL;
    int step = 1, number = start ? parse_int(start, 1) : 1;
    if (node->tag == TAG_OL && node_attribute(node, "reversed")) {
        step = -1;
        if (!start) {
            number = 0;
            for (const struct node *child = node->first; child; child = child->next)
                number += child->name && child->tag == TAG_LI;
        }
    }
    add_pseudo(box, node->before, node);
    for (struct node *child = node->first; child; child = child->next) {
        const char *value = child->name && child->tag == TAG_LI ? node_attribute(child, "value")
                                                                : NULL;
        if (value)
            number = parse_int(value, number);
        add_node(box, child, number);
        if (child->name && child->style && child->style->display == DISPLAY_LIST_ITEM)
            number += step;
    }
    add_pseudo(box, node->after, node);
}

static void add_node(struct box *parent, struct node *node, int number)
{
    if (!node->name) {
        const struct style *style = node->parent->style;
        if (node->length == 0 || !style)
            return;
        struct box *box = new_box(BOX_TEXT, style, node);
        box->text = (struct text){ node->text, node->length };
        append(parent, box);
        return;
    }
    const struct style *style = node->style;
    if (!style || style->display == DISPLAY_NONE || style->display == DISPLAY_COLUMN ||
        style->display == DISPLAY_COLUMN_GROUP)
        return;
    if (style->display == DISPLAY_CONTENTS) {
        add_children(parent, node);
        return;
    }
    if (node->tag == TAG_BR || node->tag == TAG_WBR) {
        if (node->tag == TAG_BR)
            append(parent, new_box(BOX_BREAK, style, node));
        else
            add_text(parent, style, node, "\u200B");
        return;
    }
    if (picture_is_shown(node)) {
        struct box *box = box_for(style, node);
        box->is_inline |= box->type == BOX_INLINE;
        box->type = BOX_PICTURE;
        node->box = box;
        append(parent, box);
        return;
    }
    if (node->tag == TAG_SVG)
        return;
    /* If the picture is not there, we show what is said to be on it. If it would be above or below
     * something else, that would make both unreadable. */
    if (node->tag == TAG_IMG && (style->position == POSITION_ABSOLUTE ||
                                 style->position == POSITION_FIXED))
        return;
    const char *alt = node->tag == TAG_IMG ? node_attribute(node, "alt") : NULL;
    if (node->tag == TAG_IMG && (!alt || !text_trim((struct text){ alt, strlen(alt) }).length))
        return; /* nobody has said what is on it */

    struct box *box = box_for(style, node);
    node->box = box;
    append(parent, box);
    if (node->control && node->control->type != CONTROL_BUTTON) {
        if (box->type == BOX_INLINE)
            box->is_inline = true;
        box->type = BOX_CONTROL;
        return;
    }
    if (box->is_cell) {
        box->column_span = limited(node_attribute(node, "colspan"), 1, 1000);
        box->row_span = limited(node_attribute(node, "rowspan"), 0, 65534);
    }
    if (style->display == DISPLAY_LIST_ITEM)
        add_marker(box, number);
    if (alt) {
        box->ignores_size = true;
        add_text(box, style, node, alt);
    } else if (node->tag == TAG_INPUT) {
        add_text(box, style, node, button_text(node));
    } else {
        add_children(box, node);
    }
    fix_children(box);
}

void boxes_build(struct page *of_page)
{
    page = of_page;
    /* Something has to be around the root, if only because that can be hidden. */
    struct style *style = arena_get(&page->layout, sizeof(*style));
    style_start(style, NULL);
    style->display = DISPLAY_BLOCK;
    style->font = font_get(FAMILY_SERIF, false, false, 16);
    page->box = new_box(BOX_BLOCK, style, NULL);
    page->box->is_anonymous = true;
    add_node(page->box, page->root, 1);
    fix_children(page->box);
}
