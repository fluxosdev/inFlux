#include "browser.h"

/* The layout of flexible boxes, whose children share the room in a row or a column. */

#define MAX_REPEATS 4 /* how many boxes in each other can have their layout done twice */

struct child {
    struct box *box;
    int size, least, most; /* in the direction of the row or column, without margins */
    int margins;           /* in that direction */
    bool is_done;
};

static int smaller(int a, int b)
{
    return a < b ? a : b;
}

static int larger(int a, int b)
{
    return a > b ? a : b;
}

static bool is_row(const struct box *box)
{
    return box->style->flex_direction == FLEX_ROW || box->style->flex_direction == FLEX_ROW_REVERSE;
}

/* Get the children in the order in which they are shown. */
struct box **box_sorted_children(struct box *box, int *count)
{
    *count = 0;
    for (struct box *child = box->first; child; child = child->next)
        *count += !child->is_absolute;
    struct box **children = layout_get((size_t)*count * sizeof(*children));
    int i = 0;
    bool is_sorted = true;
    for (struct box *child = box->first; child; child = child->next) {
        if (child->is_absolute) {
            child->x = box->border[SIDE_LEFT] + box->padding[SIDE_LEFT];
            child->y = box->border[SIDE_TOP] + box->padding[SIDE_TOP];
            continue;
        }
        is_sorted &= i == 0 || children[i - 1]->style->order <= child->style->order;
        children[i++] = child;
    }
    for (int last = *count - 1; last > 0 && !is_sorted; last--) {
        is_sorted = true;
        for (i = 0; i < last; i++) {
            if (children[i]->style->order <= children[i + 1]->style->order)
                continue;
            struct box *other = children[i];
            children[i] = children[i + 1];
            children[i + 1] = other;
            is_sorted = false;
        }
    }
    return children;
}

static struct child *find_children(struct box *box, int *count)
{
    struct box **boxes = box_sorted_children(box, count);
    struct child *children = layout_get((size_t)*count * sizeof(*children));
    for (int i = 0; i < *count; i++)
        children[i].box = boxes[i];
    return children;
}

void flex_measure(struct box *box)
{
    int gap = size_in(box->style->column_gap, 0), count = 0;
    for (struct box *child = box->first; child; child = child->next) {
        if (child->is_absolute)
            continue;
        box_measure(child);
        box_edges(child, 0);
        int margins = child->margin[SIDE_LEFT] + child->margin[SIDE_RIGHT];
        int least = child->min_content + margins, wide = child->max_content + margins;
        if (!is_row(box)) {
            box->max_content = larger(box->max_content, wide);
            box->min_content = larger(box->min_content, least);
            continue;
        }
        int space = count++ > 0 ? gap : 0;
        box->max_content += wide + space;
        if (box->style->flex_wrap == FLEX_NOWRAP)
            box->min_content += least + space;
        else
            box->min_content = larger(box->min_content, least);
    }
}

/* Let children grow or shrink until they fill the room, as far as their limits allow that. */
static void share(struct child children[], int count, int room)
{
    int used = 0;
    for (int i = 0; i < count; i++) {
        int limited = larger(smaller(children[i].size, children[i].most), children[i].least);
        used += limited + children[i].margins;
        children[i].is_done = false;
    }
    bool grows = used < room;
    for (;;) {
        int64_t weight = 0;
        int factors = 0, free = room;
        for (int i = 0; i < count; i++) {
            const struct style *style = children[i].box->style;
            bool is_anonymous = children[i].box->is_anonymous;
            int factor = grows ? (is_anonymous ? 0 : style->grow)
                               : (is_anonymous ? FIXED_ONE : style->shrink);
            free -= children[i].size + children[i].margins;
            if (children[i].is_done)
                continue;
            weight += grows ? factor : (int64_t)factor * children[i].size;
            factors += factor;
        }
        if (weight == 0 || free == 0 || (free > 0) != grows)
            break;
        if (grows && factors < FIXED_ONE) /* less than 1 takes only a part of the room */
            free = (int)((int64_t)free * factors / FIXED_ONE);
        bool is_limited = false;
        int64_t left = weight;
        int rest = free;
        for (int i = 0; i < count; i++) {
            struct child *child = &children[i];
            if (child->is_done)
                continue;
            const struct style *style = child->box->style;
            bool is_anonymous = child->box->is_anonymous;
            int64_t own = grows ? (is_anonymous ? 0 : style->grow)
                                : (int64_t)(is_anonymous ? FIXED_ONE : style->shrink) *
                                      child->size;
            int part = left > 0 ? (int)(rest * own / left) : 0;
            int size = child->size + part;
            left -= own;
            rest -= part;
            if (size < child->least || size > child->most) { /* the others have to take the rest */
                child->size = size < child->least ? child->least : child->most;
                child->is_done = is_limited = true;
            }
        }
        if (is_limited)
            continue;
        left = weight;
        for (int i = 0; i < count; i++) {
            struct child *child = &children[i];
            if (child->is_done)
                continue;
            const struct style *style = child->box->style;
            bool is_anonymous = child->box->is_anonymous;
            int64_t own = grows ? (is_anonymous ? 0 : style->grow)
                                : (int64_t)(is_anonymous ? FIXED_ONE : style->shrink) *
                                      child->size;
            int part = left > 0 ? (int)(free * own / left) : 0;
            child->size += part;
            left -= own;
            free -= part;
        }
        break;
    }
    for (int i = 0; i < count; i++)
        children[i].size = larger(smaller(children[i].size, children[i].most), children[i].least);
}

static bool is_auto(const struct box *box, int side)
{
    return !box->is_anonymous && box->style->margin[side].kind == SIZE_AUTO;
}

/* Where a child goes in the direction across the row or column. */
static enum arrange alignment(const struct box *box, const struct box *child)
{
    enum arrange align = child->is_anonymous ? ARRANGE_AUTO
                                             : (enum arrange)child->style->align_self;
    return align == ARRANGE_AUTO ? (enum arrange)box->style->align_items : align;
}

static bool is_stretched(enum arrange align)
{
    return align == ARRANGE_NORMAL || align == ARRANGE_STRETCH || align == ARRANGE_AUTO;
}

int align_offset(enum arrange align, int free)
{
    switch (align) {
    case ARRANGE_CENTRE:
        return free / 2;
    case ARRANGE_END:
    case ARRANGE_FLEX_END:
    case ARRANGE_SELF_END:
    case ARRANGE_RIGHT:
        return free;
    default:
        return 0;
    }
}

void arrange_room(enum arrange arrange, bool is_reversed, int free, int count, int *start,
                  int *between)
{
    *start = *between = 0;
    if (arrange == ARRANGE_CENTRE) {
        *start = free / 2;
        return;
    }
    if (free <= 0 && !is_reversed)
        return;
    switch (arrange) {
    case ARRANGE_END:
    case ARRANGE_RIGHT:
        *start = free;
        break;
    case ARRANGE_FLEX_END:
        *start = is_reversed ? 0 : free;
        break;
    case ARRANGE_BETWEEN:
        *between = count > 1 && free > 0 ? free / (count - 1) : 0;
        break;
    case ARRANGE_AROUND:
        *between = free > 0 ? free / count : 0;
        *start = *between / 2;
        break;
    case ARRANGE_EVENLY:
        *start = *between = free > 0 ? free / (count + 1) : 0;
        break;
    case ARRANGE_START:
    case ARRANGE_LEFT:
        break;
    default:
        *start = is_reversed ? free : 0;
    }
}

void box_stretch(struct box *box, int width, int height)
{
    static int repeats;
    if (box->height == height && box->type != BOX_FLEX && box->type != BOX_GRID)
        return;
    if (repeats >= MAX_REPEATS) {
        box->height = height;
        return;
    }
    repeats++;
    box_layout_alone(box, width, height);
    repeats--;
}

/* One line of children beside each other. Returns its height. */
static int layout_line(struct box *box, struct child children[], int count, int x, int y,
                       int width, int height, int gap)
{
    share(children, count, width - gap * (count - 1));
    int used = gap * (count - 1), high = 0, autos = 0, above = 0;
    bool is_reversed = box->style->flex_direction == FLEX_ROW_REVERSE;
    for (int i = 0; i < count; i++) {
        struct box *child = children[i].box;
        box_layout_alone(child, children[i].size, -1);
        used += children[i].size + children[i].margins;
        high = larger(high, child->height + child->margin[SIDE_TOP] + child->margin[SIDE_BOTTOM]);
        autos += is_auto(child, SIDE_LEFT) + is_auto(child, SIDE_RIGHT);
        if (alignment(box, child) == ARRANGE_BASELINE && child->first_baseline >= 0)
            above = larger(above, child->margin[SIDE_TOP] + child->first_baseline);
    }
    if (height >= 0)
        high = height;

    int free = width - used, start, between;
    enum arrange arrange = autos > 0 && free > 0 ? ARRANGE_START
                                                 : (enum arrange)box->style->justify;
    arrange_room(arrange, is_reversed, free, count, &start, &between);
    int each = autos > 0 && free > 0 ? free / autos : 0;
    x += start;
    for (int i = 0; i < count; i++) {
        struct box *child = children[is_reversed ? count - 1 - i : i].box;
        enum arrange align = alignment(box, child);
        int vertical = child->margin[SIDE_TOP] + child->margin[SIDE_BOTTOM];
        bool is_auto_y = is_auto(child, SIDE_TOP) || is_auto(child, SIDE_BOTTOM);
        if (is_stretched(align) && !is_auto_y && box_wanted_height(child) < 0)
            box_stretch(child, child->width, box_limit_height(child, high - vertical));
        int room = high - child->height - vertical;
        x += child->margin[SIDE_LEFT] + (is_auto(child, SIDE_LEFT) ? each : 0);
        child->x = x;
        child->y = y + child->margin[SIDE_TOP];
        if (is_auto_y && room > 0)
            child->y += !is_auto(child, SIDE_TOP) ? 0
                      : is_auto(child, SIDE_BOTTOM) ? room / 2 : room;
        else if (align == ARRANGE_BASELINE && child->first_baseline >= 0)
            child->y = y + above - child->first_baseline;
        else
            child->y += align_offset(align, room);
        x += child->width + child->margin[SIDE_RIGHT] + (is_auto(child, SIDE_RIGHT) ? each : 0) +
             gap + between;
        if (child->first_baseline >= 0 && box->first_baseline < 0)
            box->first_baseline = box->baseline = child->y + child->first_baseline;
    }
    return high;
}

static int layout_rows(struct box *box, int x, int y, int width, int height)
{
    int count, gap = size_in(box->style->column_gap, width), top = y;
    struct child *children = find_children(box, &count);
    for (int i = 0; i < count; i++) {
        struct child *child = &children[i];
        const struct style *style = child->box->style;
        box_edges(child->box, width);
        box_measure(child->box);
        int extra = box_extra_width(child->box), wanted = box_wanted_width(child->box, width);
        child->margins = child->box->margin[SIDE_LEFT] + child->box->margin[SIDE_RIGHT];
        child->least = box_limit_width(child->box, width, 0);
        child->most = box_limit_width(child->box, width, INT32_MAX / 4);
        if (child->box->is_anonymous ||
            (style->min_width.kind == SIZE_AUTO && style->overflow == OVERFLOW_VISIBLE)) {
            /* It does not become smaller than its content, unless it should be. */
            int least = wanted >= 0 ? smaller(wanted, box_least_content(child->box))
                                    : child->box->min_content;
            child->least = smaller(larger(child->least, least), child->most);
        }
        if (!child->box->is_anonymous && style->basis.kind == SIZE_LENGTH)
            child->size = larger(size_in(style->basis, width) + (style->border_box ? 0 : extra),
                                 extra);
        else
            child->size = wanted >= 0 ? wanted : child->box->max_content;
    }
    bool can_wrap = box->style->flex_wrap != FLEX_NOWRAP;
    for (int first = 0; first < count;) {
        int last = first, used = 0;
        for (; last < count; last++) {
            const struct child *child = &children[last];
            int size = larger(smaller(child->size, child->most), child->least) + child->margins +
                       (last > first ? gap : 0);
            if (can_wrap && last > first && used + size > width)
                break;
            used += size;
        }
        if (first > 0)
            y += size_in(box->style->row_gap, 0);
        bool is_only = first == 0 && last == count;
        y += layout_line(box, children + first, last - first, x, y, width, is_only ? height : -1,
                         gap);
        first = last;
    }
    return y - top;
}

static int layout_column(struct box *box, int x, int y, int width, int height)
{
    int count, gap = size_in(box->style->row_gap, 0), used = 0, autos = 0;
    struct child *children = find_children(box, &count);
    bool is_reversed = box->style->flex_direction == FLEX_COLUMN_REVERSE;
    for (int i = 0; i < count; i++) {
        struct child *child = &children[i];
        struct box *inside = child->box;
        const struct style *style = inside->style;
        box_edges(inside, width);
        int margins = inside->margin[SIDE_LEFT] + inside->margin[SIDE_RIGHT];
        bool fills = is_stretched(alignment(box, inside)) && !is_auto(inside, SIDE_LEFT) &&
                     !is_auto(inside, SIDE_RIGHT);
        int wide = box_choose_width(inside, width, width - margins, !fills);
        box_layout_alone(inside, wide, -1);
        child->margins = inside->margin[SIDE_TOP] + inside->margin[SIDE_BOTTOM];
        child->size = inside->height;
        if (!inside->is_anonymous && style->basis.kind == SIZE_LENGTH &&
            (style->basis.percent == 0 || height >= 0) && style->basis.pixels > 0)
            child->size = larger(size_in(style->basis, larger(height, 0)) +
                                 (style->border_box ? 0 : box_extra_height(inside)),
                                 box_extra_height(inside));
        child->most = INT32_MAX / 4;
        child->least = inside->height;
        used += child->size + child->margins + (i > 0 ? gap : 0);
        autos += is_auto(inside, SIDE_TOP) + is_auto(inside, SIDE_BOTTOM);
    }
    int extra = box_extra_height(box), whole = height;
    if (whole < 0)
        whole = box_limit_height(box, used + extra) - extra;
    if (whole > used) {
        share(children, count, whole - gap * (count - 1));
        used = gap * (count - 1);
        for (int i = 0; i < count; i++) {
            if (children[i].size != children[i].box->height)
                box_stretch(children[i].box, children[i].box->width, children[i].size);
            used += children[i].size + children[i].margins;
        }
    }
    int free = whole - used, start, between, top = y;
    enum arrange arrange = autos > 0 && free > 0 ? ARRANGE_START
                                                 : (enum arrange)box->style->justify;
    arrange_room(arrange, is_reversed, free, count > 0 ? count : 1, &start, &between);
    int each = autos > 0 && free > 0 ? free / autos : 0;
    y += start;
    for (int i = 0; i < count; i++) {
        struct box *child = children[is_reversed ? count - 1 - i : i].box;
        int room = width - child->width - child->margin[SIDE_LEFT] - child->margin[SIDE_RIGHT];
        y += child->margin[SIDE_TOP] + (is_auto(child, SIDE_TOP) ? each : 0);
        child->x = x + child->margin[SIDE_LEFT];
        child->y = y;
        if (is_auto(child, SIDE_LEFT) && room > 0)
            child->x += is_auto(child, SIDE_RIGHT) ? room / 2 : room;
        else if (!is_auto(child, SIDE_RIGHT))
            child->x += align_offset(alignment(box, child), room);
        y += child->height + child->margin[SIDE_BOTTOM] +
             (is_auto(child, SIDE_BOTTOM) ? each : 0) + gap + between;
        if (child->first_baseline >= 0 && box->first_baseline < 0)
            box->first_baseline = child->y + child->first_baseline;
        if (child->baseline >= 0)
            box->baseline = child->y + child->baseline;
    }
    return larger(y - (count > 0 ? gap + between : 0) - top, larger(whole, 0));
}

int flex_layout(struct box *box, int width, int height)
{
    int x = box->border[SIDE_LEFT] + box->padding[SIDE_LEFT];
    int y = box->border[SIDE_TOP] + box->padding[SIDE_TOP];
    if (!is_row(box))
        return layout_column(box, x, y, width, height);
    /* With a height that is not reached by the content, that is still where things are aligned. */
    int extra = box_extra_height(box), least = box_limit_height(box, 0) - extra;
    int content = layout_rows(box, x, y, width, height);
    if (height < 0 && content < least) {
        box->first_baseline = box->baseline = -1;
        content = layout_rows(box, x, y, width, least);
    }
    return content;
}
