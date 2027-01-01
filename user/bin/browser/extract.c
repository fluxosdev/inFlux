#include "browser.h"

/*
 * The text of a page as one piece, in the order of the file: for finding something in it, and for
 * copying. It is put together after the layout, so only what can be seen is in it. Blocks are on
 * lines of their own, and there is a tab between the cells of a table.
 */

/* There only is one page at a time whose text is needed. */
static struct scratch text_data, run_data;

static struct {
    size_t length;
    int run_count;
    /* What comes before the next text. */
    int newlines, tabs;
    bool has_space;
    size_t start; /* of the cell. There is nothing between it and the first text in it. */
} extract;

static void append(const char *text, size_t length)
{
    scratch_need(&text_data, extract.length + length + 1);
    memcpy((char *)text_data.data + extract.length, text, length);
    extract.length += length;
}

/* What follows is at least so many lines further down. */
static void need_lines(int count)
{
    if (extract.length == extract.start)
        return;
    if (extract.newlines < count)
        extract.newlines = count;
    extract.tabs = 0;
}

static void add_text(struct fragment *part)
{
    if (part->text.length == 0)
        return;
    if (extract.length > 0) {
        for (int i = 0; i < extract.newlines; i++)
            append("\n", 1);
        for (int i = 0; i < extract.tabs; i++)
            append("\t", 1);
        if (extract.has_space && extract.newlines == 0 && extract.tabs == 0)
            append(" ", 1);
    }
    extract.newlines = extract.tabs = 0;
    extract.has_space = false;
    scratch_need(&run_data, (size_t)(extract.run_count + 1) * sizeof(struct run));
    ((struct run *)run_data.data)[extract.run_count++] = (struct run){ part, extract.length };
    append(part->text.start, part->text.length);
}

static bool can_be_seen(const struct fragment *part, struct area clip)
{
    const struct style *style = part->box->style;
    struct area area = { part->x, part->y - style->font->ascent, part->width, part->height };
    return style->visibility == 0 && !style->is_transparent &&
           area_intersect(area, clip).width > 0;
}

/* Blocks with an empty line around them. */
static bool stands_apart(const struct box *box)
{
    if (box->is_anonymous || !box->node)
        return false;
    switch (box->node->tag) {
    case TAG_P: case TAG_H1: case TAG_H2: case TAG_H3: case TAG_H4: case TAG_H5: case TAG_H6:
    case TAG_PRE: case TAG_BLOCKQUOTE:
        return true;
    default:
        return false;
    }
}

static void add_box(struct box *box, struct area clip, struct area outer_clip);

static void add_block(struct box *box, struct area clip, struct area outer_clip)
{
    int lines = stands_apart(box) ? 2 : 1;
    need_lines(lines);
    add_box(box, clip, outer_clip);
    need_lines(lines);
}

static void add_cell(struct box *box, struct area clip, struct area outer_clip)
{
    size_t start = extract.start, length = extract.length;
    extract.start = length;
    add_box(box, clip, outer_clip);
    if (extract.length > length)
        extract.newlines = 0;
    extract.start = start;
    extract.tabs++;
}

static void add_lines(struct box *box, struct area clip, struct area outer_clip)
{
    const char *end = NULL; /* of the last text */
    for (struct line *line = box->lines; line; line = line->next) {
        bool is_first = line != box->lines;
        for (struct fragment *part = line->first; part; part = part->next) {
            if (part->box->type == BOX_INLINE)
                continue;
            bool is_text = part->box->type == BOX_TEXT;
            if (is_first && !(is_text && part->text.start == end)) /* otherwise it is split */
                extract.has_space = true;
            is_first = false;
            end = is_text ? part->text.start + part->text.length : NULL;
            if (!is_text)
                add_box(part->box, clip, outer_clip);
            else if (can_be_seen(part, clip))
                add_text(part);
        }
        if (line->has_break && extract.length > extract.start)
            extract.newlines++;
    }
    for (int i = 0; i < box->item_count; i++) {
        enum item_type type = box->items[i].type;
        if (type == ITEM_FLOAT || type == ITEM_ABSOLUTE)
            add_block(box->items[i].box, clip, outer_clip);
    }
}

/* The areas are where something in the box can be seen, as in paint.c. */
static void add_box(struct box *box, struct area clip, struct area outer_clip)
{
    if (box->is_absolute)
        clip = outer_clip;
    if (box_clips(box))
        clip = area_intersect(clip, box_inside(box));
    if (box->style->position != POSITION_STATIC && !box->is_anonymous)
        outer_clip = clip;
    if (box->has_lines) {
        add_lines(box, clip, outer_clip);
        return;
    }
    for (struct box *child = box->first; child; child = child->next) {
        if (child->is_cell)
            add_cell(child, clip, outer_clip);
        else
            add_block(child, clip, outer_clip);
    }
    if (box->type == BOX_ROW) {
        extract.tabs = 0;
        need_lines(1);
    }
}

struct content *content_get(struct page *page)
{
    if (page->content || !page->box)
        return page->content;
    const struct area all = { 0, 0, INT32_MAX / 2, INT32_MAX / 2 };
    memset(&extract, 0, sizeof(extract));
    add_box(page->box, all, all);
    append("", 0);

    struct content *content = arena_get(&page->layout, sizeof(*content));
    content->text = text_data.data;
    content->length = extract.length;
    content->runs = run_data.data;
    content->run_count = extract.run_count;
    content->current = -1;
    for (int i = 0; i < content->run_count; i++)
        content->runs[i].part->run = &content->runs[i];
    content->hash = 2166136261u;
    for (size_t i = 0; i < content->length; i++)
        content->hash = (content->hash ^ (uint8_t)content->text[i]) * 16777619;
    page->content = content;
    return content;
}

/* --- Finding something --------------------------------------------------------- */

/* How many bytes at the start of a text match, or 0. One space stands for everything that looks
 * like one. */
static size_t match(const char *text, const char *end, const char *wanted)
{
    const char *at = text;
    for (; *wanted; wanted++) {
        if (at == end)
            return 0;
        if (*wanted == ' ' && end - at >= 2 && at[0] == '\xC2' && at[1] == '\xA0')
            at += 2;
        else if (*wanted == ' ' ? is_blank(*at) : to_lower(*at) == to_lower(*wanted))
            at++;
        else
            return 0;
    }
    return (size_t)(at - text);
}

void content_find(struct page *page, const char *wanted)
{
    struct content *content = content_get(page);
    if (!content)
        return;
    const char *end = content->text + content->length;
    content->matches = NULL;
    content->match_count = 0;
    content->current = -1;
    if (!wanted[0])
        return;
    for (int step = 0; step < 2; step++) { /* first count them */
        int count = 0;
        for (const char *at = content->text; at < end;) {
            size_t length = match(at, end, wanted);
            if (length > 0 && step == 1) {
                size_t start = (size_t)(at - content->text);
                content->matches[count] = (struct range){ start, start + length };
            }
            count += length > 0;
            at += length > 0 ? length : 1;
        }
        if (step == 0)
            content->matches = arena_get(&page->layout, (size_t)count * sizeof(struct range));
        content->match_count = count;
    }
}

/* --- Positions ------------------------------------------------------------------ */

static size_t next_character(struct text text, size_t at)
{
    do {
        at++;
    } while (at < text.length && (text.start[at] & 0xC0) == 0x80);
    return at;
}

int fragment_width(const struct fragment *part, size_t length)
{
    const struct style *style = part->box->style;
    if (length >= part->text.length) /* spaces can be wider in some lines */
        return part->width;
    return font_width(style->font, (struct text){ part->text.start, length },
                      size_in(style->letter_spacing, 0));
}

/* How far a position is from a range. */
static int distance(int position, int start, int size)
{
    return position < start ? start - position
         : position >= start + size ? position - (start + size) + 1 : 0;
}

size_t content_position(const struct content *content, int x, int y)
{
    const struct run *best = NULL;
    int best_x = 0, best_y = 0;
    for (int i = 0; i < content->run_count; i++) {
        const struct fragment *part = content->runs[i].part;
        int far_y = distance(y, part->y - part->box->style->font->ascent, part->height);
        int far_x = distance(x, part->x, part->width);
        if (best && (far_y > best_y || (far_y == best_y && far_x >= best_x)))
            continue;
        best = &content->runs[i];
        best_x = far_x;
        best_y = far_y;
    }
    if (!best)
        return 0;
    const struct fragment *part = best->part;
    size_t at = 0;
    while (at < part->text.length) {
        size_t next = next_character(part->text, at);
        if (x - part->x < (fragment_width(part, at) + fragment_width(part, next)) / 2)
            break;
        at = next;
    }
    return best->start + at;
}

struct area content_area(const struct content *content, size_t position)
{
    const struct run *run = NULL;
    for (int i = 0; i < content->run_count && content->runs[i].start <= position; i++)
        run = &content->runs[i];
    if (!run)
        return (struct area){ 0 };
    const struct fragment *part = run->part;
    return (struct area){ part->x + fragment_width(part, position - run->start),
                          part->y - part->box->style->font->ascent, 1, part->height };
}

static bool is_word(char c)
{
    return is_letter(c) || is_digit(c) || c == '_' || (uint8_t)c >= 0x80;
}

struct range content_word(const struct content *content, size_t position)
{
    struct range range = { position, position };
    while (range.start > 0 && is_word(content->text[range.start - 1]))
        range.start--;
    while (range.end < content->length && is_word(content->text[range.end]))
        range.end++;
    return range;
}
