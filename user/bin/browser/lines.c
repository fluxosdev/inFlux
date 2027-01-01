#include "browser.h"
#include "lib/unicode.h"

/*
 * Lines of text, with other things in them. First everything in a block is split into items, such
 * as words. Then the lines are filled with those.
 */

#define MAX_INLINE_DEPTH 400
#define MAX_WORD_WIDTH   400 /* a longer one does not make a column wider, but is split */

static int most(int a, int b)
{
    return a > b ? a : b;
}

/* --- Items -------------------------------------------------------------------- */

struct collector {
    int count;
    bool after_space; /* another space has no meaning */
    bool can_break;   /* before the next item */
};

static struct scratch collected; /* items, until it is known how many there are */

static struct item *add_item(struct collector *collector, enum item_type type, struct box *box)
{
    scratch_need(&collected, ((size_t)collector->count + 1) * sizeof(struct item));
    struct item *item = (struct item *)collected.data + collector->count++;
    *item = (struct item){ .type = type, .box = box };
    if (type != ITEM_CLOSE && type != ITEM_ABSOLUTE && type != ITEM_FLOAT) {
        item->can_break = collector->can_break;
        collector->can_break = false;
    }
    return item;
}

static bool wraps(const struct style *style)
{
    return style->white_space != SPACE_NOWRAP && style->white_space != SPACE_PRE;
}

static int spacing_of(const struct style *style)
{
    return size_in(style->letter_spacing, 0);
}

static void add_word(struct collector *collector, struct box *box, enum item_type type,
                     const char *start, const char *end)
{
    if (start == end)
        return;
    struct item *item = add_item(collector, type, box);
    item->text = (struct text){ start, (size_t)(end - start) };
    item->width = font_width(box->style->font, item->text, spacing_of(box->style));
    item->can_split = wraps(box->style);
}

/* There are no spaces between words in Chinese and Japanese, but any character can start a line. */
static bool stands_alone(uint32_t c)
{
    return (c >= 0x2E80 && c < 0xA000) || (c >= 0xF900 && c < 0xFB00) ||
           (c >= 0xFF00 && c < 0xFFF0) || (c >= 0x20000 && c < 0x40000);
}

/* Write a letter in upper or lower case, for the letters that the fonts have. */
static void change_case(char *text, size_t length, bool to_upper)
{
    if (length == 1) {
        if (to_upper ? *text >= 'a' && *text <= 'z' : *text >= 'A' && *text <= 'Z')
            *text ^= 0x20;
        return;
    }
    uint8_t first = (uint8_t)text[0], second = (uint8_t)text[1];
    if (length == 2 && first == 0xC3 && (second | 0x20) != 0xB7 && second != 0x9F &&
        second != 0xBF && (second >= 0xA0) == to_upper) /* Latin-1 */
        text[1] = (char)(second ^ 0x20);
    else if (length == 2 && (first == 0xC4 || first == 0xC5)) {
        uint32_t code = (uint32_t)(first & 0x1F) << 6 | (second & 0x3F); /* they are in pairs */
        bool is_odd = code & 1, starts_odd = (code >= 0x139 && code <= 0x148) || code >= 0x179;
        if (code == 0x130 || code == 0x131 || code == 0x138 || code == 0x149 || code == 0x178 ||
            code == 0x17F)
            return;
        bool is_upper = is_odd == starts_odd;
        if (is_upper != to_upper)
            code += to_upper ? -1u : 1u;
        utf8_put(text, code);
    }
}

/* Split a text into words. What they look like depends on the style. */
static void add_text(struct collector *collector, struct box *box)
{
    const struct style *style = box->style;
    enum white_space space = (enum white_space)style->white_space;
    bool keeps_spaces = space == SPACE_PRE || space == SPACE_PRE_WRAP ||
                        space == SPACE_BREAK_SPACES;
    bool keeps_lines = keeps_spaces || space == SPACE_PRE_LINE, can_wrap = wraps(style);
    if (style->font_size < SIZE_UNIT)
        return;
    const char *at = box->text.start, *end = at + box->text.length;
    size_t tabs = 0;
    for (const char *c = at; c < end; c++)
        tabs += *c == '\t';
    char *output = layout_get(box->text.length + 8 * tabs + 5), *word = output;
    int column = 0;
    bool starts_word = true;
    while (at < end) {
        char c = *at;
        if (c == '\n' && keeps_lines) {
            add_word(collector, box, ITEM_TEXT, word, output);
            word = output;
            add_item(collector, ITEM_BREAK, box);
            collector->after_space = true;
            column = 0;
            starts_word = true;
            at++;
            continue;
        }
        if (is_blank(c)) {
            at++;
            starts_word = true;
            if (keeps_spaces) {
                int count = c == '\t' ? 8 - column % 8 : 1;
                column += count;
                if (can_wrap) {
                    add_word(collector, box, ITEM_TEXT, word, output);
                    word = output;
                }
                while (count-- > 0)
                    *output++ = ' ';
                if (can_wrap) {
                    add_word(collector, box, ITEM_SPACE, word, output);
                    word = output;
                    collector->can_break = true;
                }
                continue;
            }
            add_word(collector, box, ITEM_TEXT, word, output);
            word = output;
            if (!collector->after_space) {
                *output++ = ' ';
                add_word(collector, box, ITEM_SPACE, word, output);
                word = output;
            }
            collector->after_space = true;
            collector->can_break |= can_wrap;
            continue;
        }

        size_t length = 1;
        uint32_t code = (uint8_t)c;
        if (code >= 0x80) {
            char character[5] = { 0 };
            memcpy(character, at, (size_t)(end - at) < 4 ? (size_t)(end - at) : 4);
            const char *next = character;
            code = utf8_next(&next);
            length = (size_t)(next - character);
        }
        if (code == 0x200B || (can_wrap && stands_alone(code))) {
            add_word(collector, box, ITEM_TEXT, word, output);
            word = output;
            collector->can_break = true;
        }
        if (code != 0x200B) {
            memcpy(output, at, length);
            if (style->transform == TRANSFORM_UPPERCASE ||
                (style->transform == TRANSFORM_CAPITALIZE && starts_word))
                change_case(output, length, true);
            else if (style->transform == TRANSFORM_LOWERCASE)
                change_case(output, length, false);
            output += length;
            column++;
            collector->after_space = false;
        }
        at += length;
        starts_word = false;
        /* A line can also end after a hyphen between letters. */
        bool is_hyphen = c == '-' && output - word >= 2 && is_letter(output[-2]) && at < end &&
                         is_letter(*at);
        if (can_wrap && (is_hyphen || stands_alone(code))) {
            add_word(collector, box, ITEM_TEXT, word, output);
            word = output;
            collector->can_break = true;
        }
    }
    add_word(collector, box, ITEM_TEXT, word, output);
}

static void collect(struct collector *collector, struct box *box)
{
    for (struct box *child = box->first; child; child = child->next) {
        if (child->is_absolute) {
            add_item(collector, ITEM_ABSOLUTE, child);
        } else if (child->is_floating) {
            add_item(collector, ITEM_FLOAT, child);
        } else if (child->type == BOX_TEXT) {
            add_text(collector, child);
        } else if (child->type == BOX_BREAK) {
            add_item(collector, ITEM_BREAK, child);
            collector->after_space = true;
        } else if (child->type == BOX_INLINE) {
            add_item(collector, ITEM_OPEN, child);
            collect(collector, child);
            add_item(collector, ITEM_CLOSE, child);
        } else {
            collector->can_break |= wraps(box->style) && collector->count > 0;
            add_item(collector, ITEM_BOX, child);
            collector->can_break = wraps(box->style);
            collector->after_space = false;
        }
    }
}

static void need_items(struct box *box)
{
    if (box->items || !box->first)
        return;
    struct collector collector = { .after_space = true };
    collect(&collector, box);
    size_t size = (size_t)collector.count * sizeof(*box->items);
    box->items = layout_get(size);
    box->item_count = collector.count;
    memcpy(box->items, collected.data, size);
}

/* The width of an item. Those of boxes are only known with that of what contains them. */
static int item_width(const struct item *item, int container)
{
    struct box *box = item->box;
    switch (item->type) {
    case ITEM_TEXT:
    case ITEM_SPACE:
        return item->width;
    case ITEM_OPEN:
        box_edges(box, container);
        return box->margin[SIDE_LEFT] + box->border[SIDE_LEFT] + box->padding[SIDE_LEFT];
    case ITEM_CLOSE:
        return box->margin[SIDE_RIGHT] + box->border[SIDE_RIGHT] + box->padding[SIDE_RIGHT];
    case ITEM_BOX:
        return box->width + box->margin[SIDE_LEFT] + box->margin[SIDE_RIGHT];
    default:
        return 0;
    }
}

void lines_measure(struct box *box)
{
    need_items(box);
    int word = 0, line = size_in(box->style->indent, 0), space = 0;
    for (int i = 0; i < box->item_count; i++) {
        const struct item *item = &box->items[i];
        if (item->type == ITEM_ABSOLUTE)
            continue;
        int least = 0, wide;
        if (item->type == ITEM_BOX || item->type == ITEM_FLOAT) {
            box_measure(item->box);
            box_edges(item->box, 0);
            int margins = item->box->margin[SIDE_LEFT] + item->box->margin[SIDE_RIGHT];
            least = item->box->min_content + margins;
            wide = item->box->max_content + margins;
        } else {
            wide = item_width(item, 0);
            least = item->can_split && wide > MAX_WORD_WIDTH ? MAX_WORD_WIDTH : wide;
        }
        if (item->type == ITEM_FLOAT) {
            box->min_content = most(box->min_content, least);
            line += wide;
            continue;
        }
        if (item->type == ITEM_BREAK) {
            box->max_content = most(box->max_content, line);
            line = word = space = 0;
            continue;
        }
        if (item->can_break)
            word = space = 0;
        if (item->type == ITEM_SPACE) { /* it does not count at the end of a line */
            space += wide;
            line += wide;
            box->max_content = most(box->max_content, line - space);
            continue;
        }
        word += least + space;
        line += wide;
        space = 0;
        box->min_content = most(box->min_content, word);
        box->max_content = most(box->max_content, line);
    }
}

/* --- Vertical positions -------------------------------------------------------- */

static int line_height(const struct style *style)
{
    const struct page_font *font = style->font;
    if (style->line_height.kind == SIZE_AUTO)
        return font->ascent + font->descent + most((font->ascent + font->descent) / 10, 1);
    if (style->line_height.kind == SIZE_FACTOR)
        return (int)((int64_t)style->line_height.pixels * style->font_size /
                     (SIZE_UNIT * SIZE_UNIT));
    return size_in(style->line_height, 0);
}

/* Half the height of a small letter. */
static int middle_of(const struct style *style)
{
    return style->font->ascent / 3;
}

/* How far a part of a line is moved up from the baseline of what it is in. */
static int raise_of(const struct style *style, const struct style *outer)
{
    int size = outer->font_size / SIZE_UNIT;
    switch ((enum vertical)style->vertical) {
    case VERTICAL_SUB:
        return -(size / 5);
    case VERTICAL_SUPER:
        return size / 3;
    case VERTICAL_LENGTH:
        return size_in(style->raise, line_height(style));
    case VERTICAL_TEXT_TOP:
        return outer->font->ascent - style->font->ascent;
    case VERTICAL_TEXT_BOTTOM:
        return style->font->descent - outer->font->descent;
    case VERTICAL_MIDDLE:
        return middle_of(outer) - (style->font->ascent - style->font->descent) / 2;
    default:
        return 0;
    }
}

/* How far a line goes up and down from its baseline. */
struct extent {
    int above, below;
    int whole; /* for boxes that go to the top or bottom of the line */
};

static void extend(struct extent *extent, int above, int below)
{
    extent->above = most(extent->above, above);
    extent->below = most(extent->below, below);
}

static void extend_by_text(struct extent *extent, const struct style *style, int raise)
{
    int height = line_height(style), text = style->font->ascent + style->font->descent;
    int extra = height - text, half = extra >= 0 ? extra / 2 : -((1 - extra) / 2);
    int above = style->font->ascent + half;
    extend(extent, above + raise, height - above - raise);
}

/* The part above the baseline of a box in a line, with its margins. */
static int above_baseline(const struct box *box, const struct style *outer, int raise)
{
    int height = box->height + box->margin[SIDE_TOP] + box->margin[SIDE_BOTTOM];
    int above = box->baseline >= 0 ? box->margin[SIDE_TOP] + box->baseline : height;
    switch ((enum vertical)box->style->vertical) {
    case VERTICAL_MIDDLE:
        return raise + middle_of(outer) + height / 2;
    case VERTICAL_TEXT_TOP:
        return raise + outer->font->ascent;
    case VERTICAL_TEXT_BOTTOM:
        return raise + height - outer->font->descent;
    default:
        return raise + above + raise_of(box->style, outer);
    }
}

static bool is_at_edge(const struct box *box)
{
    return box->style->vertical == VERTICAL_TOP || box->style->vertical == VERTICAL_BOTTOM;
}

/* --- Filling lines -------------------------------------------------------------- */

struct filler {
    struct box *box;
    int x, y, width; /* of the content */
    struct flow *flow;
    int flow_x, flow_y;
    struct line **end;
    /* A word that is split has a part here that goes to the next line, instead of the item. */
    struct item rest;
    int rest_index;
};

static const struct item *item_at(const struct filler *filler, int index)
{
    return index == filler->rest_index ? &filler->rest : &filler->box->items[index];
}

/* The box that the content of an item is in, as far as its position in the line is concerned. */
static struct box *outer_of(const struct item *item)
{
    return item->type == ITEM_CLOSE ? item->box : item->box->parent;
}

static int raise_in(const struct filler *filler, const struct box *outer)
{
    return outer == filler->box ? 0 : outer->raise;
}

static struct fragment *add_fragment(struct line *line, struct box *box)
{
    struct fragment *part = layout_get(sizeof(*part));
    part->box = box;
    if (line->last)
        line->last->next = part;
    else
        line->first = part;
    line->last = part;
    return part;
}

/* Start a piece of an inline box, which can have a background and borders. */
static struct fragment *open_piece(const struct filler *filler, struct line *line,
                                   struct box *box, int x, bool is_start)
{
    struct fragment *part = add_fragment(line, box);
    const struct page_font *font = box->style->font;
    part->is_start = is_start;
    part->x = x + (is_start ? box->margin[SIDE_LEFT] : 0);
    part->y = filler->y + line->baseline - box->raise + box->drop - font->ascent -
              box->padding[SIDE_TOP] - box->border[SIDE_TOP];
    part->height = font->ascent + font->descent + box_extra_height(box);
    return part;
}

static bool is_collapsible(const struct item *item)
{
    enum white_space space = (enum white_space)item->box->style->white_space;
    return item->type == ITEM_SPACE && space != SPACE_PRE && space != SPACE_PRE_WRAP &&
           space != SPACE_BREAK_SPACES;
}

/* Put the items from `first` to before `last`, and maybe a part of a word, on a line. `y` is where
 * that is in the content, and `left` and `room` the part of the width that it can use. Returns the
 * height, which is 0 if there is nothing on it. */
static int place_line(struct filler *filler, int first, int last, const struct item *part,
                      int y, int left, int room, bool is_last, int indent)
{
    struct box *box = filler->box;
    int count = last - first + (part ? 1 : 0), content_end = 0, width = indent, spaces = 0;
    bool has_break = false;
#define ITEM(i) (part && (i) == count - 1 ? part : item_at(filler, first + (i)))
    /* Spaces at the end are not there. */
    for (int i = 0; i < count; i++) {
        enum item_type type = ITEM(i)->type;
        if (type == ITEM_TEXT || type == ITEM_BOX || type == ITEM_BREAK)
            content_end = i + 1;
        has_break |= type == ITEM_BREAK;
    }

    struct extent extent = { INT32_MIN / 2, INT32_MIN / 2, 0 };
    extend_by_text(&extent, box->style, 0);
    bool is_empty = true;
    for (int i = 0; i < count; i++) {
        const struct item *item = ITEM(i);
        struct box *inside = item->box, *outer = outer_of(item);
        if (item->type == ITEM_SPACE && i >= content_end)
            continue;
        width += item_width(item, filler->width);
        spaces += item->type == ITEM_SPACE;
        if (item->type == ITEM_OPEN) {
            inside->raise = raise_in(filler, outer) + raise_of(inside->style, outer->style);
            inside->drop = outer == box ? 0 : outer->drop;
            const struct size *offset = inside->style->offset;
            if (inside->style->position == POSITION_RELATIVE)
                inside->drop += offset[SIDE_TOP].kind == SIZE_LENGTH
                                    ? size_in(offset[SIDE_TOP], 0)
                                    : offset[SIDE_BOTTOM].kind == SIZE_LENGTH
                                          ? -size_in(offset[SIDE_BOTTOM], 0) : 0;
            is_empty &= box_extra_width(inside) == 0;
        } else if (item->type == ITEM_TEXT || item->type == ITEM_SPACE) {
            extend_by_text(&extent, inside->style, raise_in(filler, outer));
            is_empty = false;
        } else if (item->type == ITEM_BOX) {
            int height = inside->height + inside->margin[SIDE_TOP] + inside->margin[SIDE_BOTTOM];
            int above = above_baseline(inside, outer->style, raise_in(filler, outer));
            if (is_at_edge(inside))
                extent.whole = most(extent.whole, height);
            else
                extend(&extent, above, height - above);
            is_empty = false;
        }
    }
    int height = most(extent.above + extent.below, extent.whole);
    if (is_empty && !has_break)
        height = 0;

    int free = room - width, x = filler->x + left + indent, extra = 0, wider = 0;
    switch ((enum align)box->style->align) {
    case ALIGN_RIGHT:
    case ALIGN_BLOCK_RIGHT:
        x += most(free, 0);
        break;
    case ALIGN_CENTRE:
    case ALIGN_BLOCK_CENTRE:
        x += most(free, 0) / 2;
        break;
    case ALIGN_JUSTIFY:
        if (!is_last && !has_break && spaces > 0 && free > 0) {
            extra = free / spaces;
            wider = free % spaces; /* so many spaces get one pixel more */
        }
        break;
    default:
        break;
    }

    struct line *line = layout_get(sizeof(*line));
    line->y = filler->y + y;
    line->height = height;
    line->baseline = y + extent.above;
    line->has_break = has_break;
    struct fragment *open[MAX_INLINE_DEPTH];
    int depth = 0;
    /* What has been opened on a line before goes on here. */
    if (count > 0) {
        struct box *outer[MAX_INLINE_DEPTH];
        int outer_count = 0;
        for (struct box *b = outer_of(ITEM(0)); b != box && outer_count < MAX_INLINE_DEPTH;
             b = b->parent)
            outer[outer_count++] = b;
        while (outer_count > 0)
            open[depth++] = open_piece(filler, line, outer[--outer_count], x, false);
    }
    for (int i = 0; i < count; i++) {
        const struct item *item = ITEM(i);
        struct box *inside = item->box;
        int wide = item_width(item, filler->width);
        if (item->type == ITEM_OPEN) {
            if (depth < MAX_INLINE_DEPTH)
                open[depth++] = open_piece(filler, line, inside, x, true);
        } else if (item->type == ITEM_CLOSE) {
            struct fragment *piece = depth > 0 ? open[--depth] : NULL;
            if (piece) {
                piece->is_end = true;
                piece->width = x + wide - inside->margin[SIDE_RIGHT] - piece->x;
                inside->width = piece->width;
                inside->height = piece->height;
            }
        } else if (item->type == ITEM_ABSOLUTE) {
            inside->x = x;
            inside->y = filler->y + y;
        } else if (item->type == ITEM_BOX) {
            const struct style *outer = inside->parent->style;
            int raise = raise_in(filler, inside->parent);
            int whole = inside->height + inside->margin[SIDE_TOP] + inside->margin[SIDE_BOTTOM];
            inside->x = x + inside->margin[SIDE_LEFT];
            inside->y = inside->style->vertical == VERTICAL_TOP ? line->y
                      : inside->style->vertical == VERTICAL_BOTTOM ? line->y + height - whole
                      : filler->y + line->baseline - above_baseline(inside, outer, raise);
            inside->y += inside->margin[SIDE_TOP];
            struct fragment *whole_part = add_fragment(line, inside);
            *whole_part = (struct fragment){ .box = inside, .x = inside->x, .y = inside->y,
                                             .width = inside->width, .height = inside->height };
        } else if (item->type == ITEM_TEXT || (item->type == ITEM_SPACE && i < content_end)) {
            if (item->type == ITEM_SPACE) {
                wide += extra + (wider > 0);
                wider -= wider > 0;
            }
            struct fragment *before = line->last;
            if (before && before->box == inside && !extra && !wider &&
                before->text.start + before->text.length == item->text.start) {
                before->text.length += item->text.length; /* they can be drawn together */
                before->width += wide;
            } else {
                const struct page_font *font = inside->style->font;
                const struct box *outer = inside->parent;
                struct fragment *text = add_fragment(line, inside);
                text->text = item->text;
                text->x = x;
                text->y = filler->y + line->baseline - raise_in(filler, outer) +
                          (outer == box ? 0 : outer->drop);
                text->width = wide;
                text->height = font->ascent + font->descent;
            }
        } else {
            wide = 0;
        }
        if (item->type != ITEM_SPACE || i < content_end)
            x += wide;
    }
#undef ITEM
    while (depth-- > 0) {
        open[depth]->width = x - open[depth]->x;
        open[depth]->box->width = open[depth]->width;
        open[depth]->box->height = open[depth]->height;
    }
    *filler->end = line;
    filler->end = &line->next;
    if (height > 0) {
        box->baseline = filler->y + line->baseline;
        if (box->first_baseline < 0)
            box->first_baseline = box->baseline;
    }
    return height;
}

/* Find out how much of a word fits into a width, but at least one character. */
static struct item split(struct filler *filler, const struct item *item, int index, int width)
{
    const struct style *style = item->box->style;
    size_t length = 0;
    int used = 0;
    while (length < item->text.length) {
        size_t next = length + 1;
        while (next < item->text.length && (item->text.start[next] & 0xC0) == 0x80)
            next++;
        int wide = font_width(style->font, (struct text){ item->text.start + length,
                                                          next - length }, spacing_of(style));
        if (used + wide > width && length > 0)
            break;
        used += wide;
        length = next;
    }
    struct item part = *item, rest = *item;
    part.text.length = length;
    part.width = used;
    rest.text.start += length;
    rest.text.length -= length;
    rest.width -= used;
    rest.can_break = true;
    filler->rest = rest;
    filler->rest_index = index;
    return part;
}

/* Put a box at the side, and find out how much room is left. `y` is in the content. */
static void place_floating(struct filler *filler, struct item *item, int y)
{
    int left = filler->flow_x + filler->x;
    flow_add(filler->flow, item->box, filler->flow_y + filler->y + y, left, left + filler->width);
    item->box->x -= filler->flow_x;
    item->box->y -= filler->flow_y;
    item->is_placed = true;
}

static void find_room(const struct filler *filler, int y, int height, int *left, int *room)
{
    int start = filler->flow_x + filler->x, from = start, to = start + filler->width;
    flow_room(filler->flow, filler->flow_y + filler->y + y, height, &from, &to);
    *left = from - start;
    *room = to - from;
}

int lines_layout(struct box *box, int x, int y, int width, struct flow *flow, int flow_x,
                 int flow_y)
{
    struct filler filler = { box, x, y, width, flow, flow_x, flow_y, &box->lines, { 0 }, -1 };
    need_items(box);
    box->lines = NULL;
    for (int i = 0; i < box->item_count; i++) {
        struct item *item = &box->items[i];
        item->is_placed = false;
        if (item->type != ITEM_BOX)
            continue;
        box_edges(item->box, width);
        int margins = item->box->margin[SIDE_LEFT] + item->box->margin[SIDE_RIGHT];
        box_layout_alone(item->box, box_choose_width(item->box, width, width - margins, true), -1);
    }

    int top = 0, index = 0, guess = line_height(box->style);
    int indent = size_in(box->style->indent, width);
    while (index < box->item_count) {
        if (is_collapsible(item_at(&filler, index))) {
            index++; /* no line starts with a space */
            continue;
        }
        int left, room, used = indent, best = -1, end = index;
        bool is_moved = false, has_part = false, has_late = false;
        struct item part;
        find_room(&filler, top, guess, &left, &room);
        for (; end < box->item_count; end++) {
            const struct item *item = item_at(&filler, end);
            if (item->type == ITEM_FLOAT) {
                if (item->is_placed)
                    continue;
                box_edges(item->box, width);
                int margins = item->box->margin[SIDE_LEFT] + item->box->margin[SIDE_RIGHT];
                int wide = margins + box_choose_width(item->box, width, width - margins, true);
                if (used > indent && used + wide > room) {
                    has_late = true; /* it goes below this line */
                    continue;
                }
                place_floating(&filler, &box->items[end], top);
                find_room(&filler, top, guess, &left, &room);
                continue;
            }
            if (item->type == ITEM_BREAK) {
                end++;
                break;
            }
            if (item->can_break && used > indent)
                best = end;
            int wide = item_width(item, width);
            if (item->type == ITEM_SPACE || item->type == ITEM_ABSOLUTE || used + wide <= room ||
                wide <= 0) {
                used += wide;
                continue;
            }
            if (best >= 0) {
                end = best;
                break;
            }
            int next = flow_next(flow, flow_y + y + top) - flow_y - y;
            if (room < width && used <= indent && next > top) {
                top = next; /* there is more room further down */
                is_moved = true;
                break;
            }
            if (item->type == ITEM_TEXT && item->can_split) {
                part = split(&filler, item, end, room - used);
                has_part = true;
                break;
            }
            used += wide;
        }
        if (is_moved)
            continue;
        bool is_last = end == box->item_count;
        enum clear clear = CLEAR_NONE;
        if (end > index && item_at(&filler, end - 1)->type == ITEM_BREAK)
            clear = (enum clear)item_at(&filler, end - 1)->box->style->clear;
        top += place_line(&filler, index, end, has_part ? &part : NULL, top, left, room, is_last,
                          indent);
        for (int i = index; has_late && i < end; i++) {
            if (box->items[i].type == ITEM_FLOAT && !box->items[i].is_placed)
                place_floating(&filler, &box->items[i], top);
        }
        if (clear != CLEAR_NONE)
            top = flow_clear(flow, clear, flow_y + y + top) - flow_y - y;
        index = end;
        indent = 0;
    }
    return top;
}
