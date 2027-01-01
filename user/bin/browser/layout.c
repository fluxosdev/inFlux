#include "browser.h"

/*
 * Finding out where everything goes: blocks one below the other, boxes at the sides (with `float`),
 * and those with a position of their own.
 */

#define MAX_FLOATING 1000 /* in the same flow. Others are below them */

struct floating {
    struct floating *next;
    bool is_right;
    int x, y, width, height; /* with margins */
};

static struct page *page;

void *layout_get(size_t size)
{
    return arena_get(&page->layout, size);
}

struct context layout_context(const struct style *style)
{
    const struct style *root = page->root->style;
    return (struct context){ page, style->font_size, root ? root->font_size : style->font_size };
}

static int least(int a, int b)
{
    return a < b ? a : b;
}

static int most(int a, int b)
{
    return a > b ? a : b;
}

/* --- Sizes ---------------------------------------------------------------- */

static bool is_auto(const struct box *box, int side)
{
    return !box->is_anonymous && box->style->margin[side].kind == SIZE_AUTO;
}

void box_edges(struct box *box, int container)
{
    const struct style *style = box->style;
    bool has_none = box->is_anonymous || box->type == BOX_ROW || box->type == BOX_ROW_GROUP;
    for (int side = 0; side < SIDES; side++) {
        box->margin[side] = box->border[side] = box->padding[side] = 0;
        if (has_none)
            continue;
        if (!box->is_cell)
            box->margin[side] = size_in(style->margin[side], container);
        box->border[side] = least(size_in(style->border_width[side], 0), 1000);
        box->padding[side] = most(size_in(style->padding[side], container), 0);
    }
}

struct area box_content(const struct box *box)
{
    return (struct area){ box->x + box->border[SIDE_LEFT] + box->padding[SIDE_LEFT],
                          box->y + box->border[SIDE_TOP] + box->padding[SIDE_TOP],
                          most(box->width - box_extra_width(box), 0),
                          most(box->height - box_extra_height(box), 0) };
}

int box_extra_width(const struct box *box)
{
    return box->border[SIDE_LEFT] + box->border[SIDE_RIGHT] + box->padding[SIDE_LEFT] +
           box->padding[SIDE_RIGHT];
}

int box_extra_height(const struct box *box)
{
    return box->border[SIDE_TOP] + box->border[SIDE_BOTTOM] + box->padding[SIDE_TOP] +
           box->padding[SIDE_BOTTOM];
}

/* A width or height from the style, for the whole box. */
static int whole_size(const struct box *box, struct size size, int container, int extra)
{
    int result = size_in(size, container);
    return box->style->border_box ? most(result, extra) : most(result, 0) + extra;
}

static bool has_no_size(const struct box *box)
{
    return box->is_anonymous || box->ignores_size;
}

/* Whether the page wants a relation between width and height, for something else than a picture. */
static bool has_aspect(const struct box *box)
{
    return !has_no_size(box) && box->style->aspect != 0 &&
           (box->type == BOX_BLOCK || box->type == BOX_FLEX || box->type == BOX_GRID);
}

static int by_aspect(const struct box *box, int size, bool is_width)
{
    int64_t aspect = box->style->aspect < 0 ? -box->style->aspect : box->style->aspect;
    int across = box->style->border_box ? 0 : box_extra_width(box);
    int down = box->style->border_box ? 0 : box_extra_height(box);
    int64_t result = is_width ? (int64_t)most(size - across, 0) * FIXED_ONE / aspect + down
                              : (int64_t)most(size - down, 0) * aspect / FIXED_ONE + across;
    return result > INT32_MAX / 16 ? INT32_MAX / 16 : (int)result;
}

int box_wanted_width(const struct box *box, int container)
{
    if (has_no_size(box))
        return -1;
    if (box->style->width.kind == SIZE_AUTO)
        return has_aspect(box) && box_wanted_height(box) >= 0
                   ? by_aspect(box, box_wanted_height(box), false) : -1;
    return whole_size(box, box->style->width, container, box_extra_width(box));
}

int box_limit_width(const struct box *box, int container, int width)
{
    const struct style *style = box->style;
    int extra = box_extra_width(box);
    if (has_no_size(box))
        return most(width, extra);
    if (style->max_width.kind == SIZE_LENGTH)
        width = least(width, whole_size(box, style->max_width, container, extra));
    if (style->min_width.kind == SIZE_LENGTH)
        width = most(width, whole_size(box, style->min_width, container, extra));
    return most(width, extra);
}

/* We have no scroll bars within a page, so such boxes are as high as they have to be. */
static bool would_scroll(const struct box *box)
{
    return box->style->overflow == OVERFLOW_SCROLL || box->style->overflow == OVERFLOW_AUTO;
}

/* A percentage only means something if the height of what contains the box is known. */
static int height_from(const struct box *box, struct size size)
{
    int container = box->parent ? box->parent->inner_height : -1;
    if (size.kind == SIZE_AUTO || (size.percent != 0 && container < 0))
        return -1;
    return whole_size(box, size, container, box_extra_height(box));
}

int box_wanted_height(const struct box *box)
{
    return has_no_size(box) || would_scroll(box) ? -1 : height_from(box, box->style->height);
}

int box_limit_height(const struct box *box, int height)
{
    if (!has_no_size(box)) {
        int highest = would_scroll(box) ? -1 : height_from(box, box->style->max_height);
        int lowest = height_from(box, box->style->min_height);
        if (would_scroll(box))
            lowest = most(lowest, least(height_from(box, box->style->height), page->view_height));
        if (highest >= 0)
            height = least(height, highest);
        height = most(height, lowest);
    }
    return most(height, box_extra_height(box));
}

static void measure_blocks(struct box *box)
{
    int floats = 0; /* the width of those in a row */
    for (struct box *child = box->first; child; child = child->next) {
        if (child->is_absolute)
            continue;
        box_measure(child);
        box_edges(child, 0);
        int margins = child->margin[SIDE_LEFT] + child->margin[SIDE_RIGHT];
        int wide = child->max_content + margins;
        if (child->is_floating) {
            floats += wide;
            wide = floats;
        } else if (box_is_separate(child)) {
            wide += floats;
            floats = 0;
        }
        box->min_content = most(box->min_content, child->min_content + margins);
        box->max_content = most(box->max_content, wide);
    }
}

/* Find out the width of what is in a box, with its borders and padding. */
static void measure_content(struct box *box)
{
    box->min_content = box->max_content = 0;
    if (box->type == BOX_TABLE) {
        table_measure(box);
    } else if (box->type == BOX_FLEX) {
        flex_measure(box);
    } else if (box->type == BOX_GRID) {
        grid_measure(box);
    } else if (box->type == BOX_PICTURE) {
        const struct style *style = box->style;
        bool can_shrink = style->width.percent != 0 || style->max_width.percent != 0;
        box->max_content = picture_width(box);
        box->min_content = can_shrink ? 0 : box->max_content;
    } else if (box->type == BOX_CONTROL) {
        int height;
        control_size(box->node, &box->max_content, &height);
        box->min_content = box->style->width.kind == SIZE_LENGTH ? 0 : box->max_content;
    } else if (box->has_lines) {
        lines_measure(box);
    } else {
        measure_blocks(box);
    }
    box->min_content += box_extra_width(box);
    box->max_content += box_extra_width(box);
}

int box_least_content(struct box *box)
{
    int min_content = box->min_content, max_content = box->max_content;
    measure_content(box);
    int result = box->min_content;
    box->min_content = min_content;
    box->max_content = max_content;
    return result;
}

void box_measure(struct box *box)
{
    if (box->is_measured)
        return;
    box->is_measured = true;
    int edges[3][SIDES];
    memcpy(edges[0], box->margin, sizeof(edges[0]));
    memcpy(edges[1], box->border, sizeof(edges[1]));
    memcpy(edges[2], box->padding, sizeof(edges[2]));
    box_edges(box, 0);

    const struct style *style = box->style;
    bool is_fixed = !has_no_size(box) && style->width.kind == SIZE_LENGTH &&
                    style->width.percent == 0;
    if (!is_fixed || box->is_cell || box->type == BOX_TABLE)
        measure_content(box);
    if (is_fixed) {
        int width = box_wanted_width(box, 0);
        bool can_grow = box->is_cell || box->type == BOX_TABLE;
        box->min_content = can_grow ? box->min_content : width;
        box->max_content = can_grow ? most(width, box->min_content) : width;
    }
    if (style->max_width.percent == 0 && style->min_width.percent == 0) {
        box->min_content = box_limit_width(box, 0, box->min_content);
        box->max_content = box_limit_width(box, 0, box->max_content);
    }
    box->max_content = most(box->min_content, box->max_content);
    memcpy(box->margin, edges[0], sizeof(edges[0]));
    memcpy(box->border, edges[1], sizeof(edges[1]));
    memcpy(box->padding, edges[2], sizeof(edges[2]));
}

int box_choose_width(struct box *box, int container, int available, bool shrink)
{
    int width = box_wanted_width(box, container);
    if (width < 0 && box->type == BOX_PICTURE) {
        bool is_item = box->parent && (box->parent->type == BOX_FLEX ||
                                       box->parent->type == BOX_GRID);
        width = picture_width(box) + box_extra_width(box);
        if (box->node->picture->lacks_size && !is_item && box_wanted_height(box) < 0)
            width = available;
    } else if (width < 0) {
        width = available;
        if (shrink || box->type == BOX_TABLE || box->type == BOX_CONTROL) {
            box_measure(box);
            width = least(most(box->min_content, available), box->max_content);
        }
    }
    width = box_limit_width(box, container, width);
    if (box->type == BOX_TABLE) {
        box_measure(box);
        width = most(width, box->min_content);
    }
    return width;
}

/* --- Boxes at the sides ------------------------------------------------------ */

bool box_is_separate(const struct box *box)
{
    if (!box->parent || box->type != BOX_BLOCK || box->is_floating || box->is_absolute ||
        box->is_inline || box->is_cell || box->is_caption || box->parent->type == BOX_FLEX ||
        box->parent->type == BOX_GRID)
        return true;
    if (box->is_anonymous)
        return false;
    return box->style->overflow != OVERFLOW_VISIBLE || box->style->display == DISPLAY_FLOW_ROOT;
}

void flow_room(const struct flow *flow, int y, int height, int *left, int *right)
{
    for (const struct floating *box = flow->first; box; box = box->next) {
        if (box->y >= y + most(height, 1) || box->y + box->height <= y)
            continue;
        if (box->is_right)
            *right = least(*right, box->x);
        else
            *left = most(*left, box->x + box->width);
    }
}

int flow_next(const struct flow *flow, int y)
{
    int next = INT32_MAX;
    for (const struct floating *box = flow->first; box; box = box->next) {
        if (box->y + box->height > y)
            next = least(next, box->y + box->height);
    }
    return next == INT32_MAX ? y : next;
}

int flow_clear(const struct flow *flow, enum clear clear, int y)
{
    for (const struct floating *box = flow->first; box; box = box->next) {
        if (clear == CLEAR_BOTH || clear == (box->is_right ? CLEAR_RIGHT : CLEAR_LEFT))
            y = most(y, box->y + box->height);
    }
    return y;
}

void flow_add(struct flow *flow, struct box *box, int y, int left, int right)
{
    int container = right - left;
    box_edges(box, container);
    int margins = box->margin[SIDE_LEFT] + box->margin[SIDE_RIGHT];
    int width = box_choose_width(box, container, container - margins, true);
    box_layout_alone(box, width, -1);

    y = most(y, flow->last_top);
    if (box->style->clear != CLEAR_NONE || flow->count >= MAX_FLOATING)
        y = flow_clear(flow, flow->count >= MAX_FLOATING ? CLEAR_BOTH
                                                         : (enum clear)box->style->clear, y);
    int from, to;
    for (;;) {
        from = left, to = right;
        flow_room(flow, y, 1, &from, &to);
        int next = flow_next(flow, y);
        if (width + margins <= to - from || next == y || (from == left && to == right))
            break;
        y = next;
    }
    struct floating *floating = layout_get(sizeof(*floating));
    *floating = (struct floating){
        .next = flow->first,
        .is_right = box->style->floating == FLOAT_RIGHT,
        .y = y,
        .width = most(width + margins, 0),
        .height = most(box->height + box->margin[SIDE_TOP] + box->margin[SIDE_BOTTOM], 0),
    };
    floating->x = floating->is_right ? to - floating->width : from;
    flow->first = floating;
    flow->count++;
    flow->last_top = y;
    box->x = floating->x + box->margin[SIDE_LEFT];
    box->y = y + box->margin[SIDE_TOP];
}

/* --- Blocks ------------------------------------------------------------------- */

/* Margins that touch each other become one, which is as large as the largest of them. */
struct margin {
    int above, below; /* the highest positive one, and the lowest negative one */
};

static void join(struct margin *margin, int size)
{
    margin->above = most(margin->above, size);
    margin->below = least(margin->below, size);
}

static int total(struct margin margin)
{
    return margin.above + margin.below;
}

/* The child whose margin at the top is also that of the box, or NULL. */
static struct box *child_at_top(const struct box *box)
{
    if (box->type != BOX_BLOCK || box->has_lines || box_is_separate(box) ||
        box->border[SIDE_TOP] || box->padding[SIDE_TOP])
        return NULL;
    struct box *child = box->first;
    while (child && (child->is_absolute || child->is_floating))
        child = child->next;
    return child && child->style->clear == CLEAR_NONE ? child : NULL;
}

static void join_top(struct box *box, int container, struct margin *margin)
{
    for (;;) {
        join(margin, box->margin[SIDE_TOP]);
        struct box *child = child_at_top(box);
        if (!child)
            return;
        box_edges(child, container);
        box = child;
    }
}

/* How far to the right something goes that is smaller than the room for it. */
static int block_shift(const struct box *box, const struct box *container, int room)
{
    if (room <= 0)
        return 0;
    if (is_auto(box, SIDE_LEFT))
        return is_auto(box, SIDE_RIGHT) ? room / 2 : room;
    if (is_auto(box, SIDE_RIGHT))
        return 0;
    enum align align = (enum align)container->style->align;
    return align == ALIGN_BLOCK_CENTRE ? room / 2 : align == ALIGN_BLOCK_RIGHT ? room : 0;
}

/* Put the children of a box one below the other. `x` and `y` are where its content starts. Returns
 * the height, without the margin that is left at the end. */
static int layout_blocks(struct box *box, int x, int y, int width, struct flow *flow, int flow_x,
                         int flow_y, struct margin *margin)
{
    int start = y;
    const struct box *at_top = child_at_top(box);
    int left = flow_x + x, right = left + width;
    for (struct box *child = box->first; child; child = child->next) {
        if (child->is_absolute) {
            child->x = x;
            child->y = y + total(*margin);
            continue;
        }
        if (child->is_floating) {
            flow_add(flow, child, flow_y + y + total(*margin), left, right);
            child->x -= flow_x;
            child->y -= flow_y;
            continue;
        }
        box_edges(child, width);
        struct margin before = *margin;
        if (child == at_top)
            before = (struct margin){ 0 }; /* it has become one of the box itself */
        else
            join_top(child, width, &before);
        int top = y + total(before);
        bool is_moved = false;
        if (child->style->clear != CLEAR_NONE && !child->is_anonymous) {
            int below = flow_clear(flow, (enum clear)child->style->clear, flow_y + top) - flow_y;
            is_moved = below > top;
            top = below;
        }

        int margins = child->margin[SIDE_LEFT] + child->margin[SIDE_RIGHT];
        int from = left, to = right, room = width - margins;
        if (flow->first && box_is_separate(child)) { /* it goes beside those at the sides */
            box_measure(child);
            int needed = most(box_wanted_width(child, width), child->min_content) + margins;
            for (;;) {
                from = left, to = right;
                flow_room(flow, flow_y + top, 1, &from, &to);
                int next = flow_next(flow, flow_y + top) - flow_y;
                if (needed <= to - from || next == top || (from == left && to == right))
                    break;
                top = next;
            }
            room = to - from - margins;
        }
        int wide = box_choose_width(child, width, room, false);
        child->x = from - flow_x + child->margin[SIDE_LEFT] + block_shift(child, box, room - wide);
        child->y = top;
        box_layout(child, wide, -1, flow, flow_x + child->x, flow_y + child->y);

        struct margin after = { child->above, child->below };
        if (child->collapses) { /* there is nothing in it, so its margins touch each other */
            if (is_moved) { /* what follows is below the floating ones too */
                y = top;
                *margin = after;
            } else if (child != at_top) {
                join(&before, after.above);
                join(&before, after.below);
                *margin = before;
            }
            continue;
        }
        if (child->first_baseline >= 0 && box->first_baseline < 0)
            box->first_baseline = child->y + child->first_baseline;
        if (child->baseline >= 0)
            box->baseline = child->y + child->baseline;
        y = top + child->height;
        *margin = after;
    }
    return y - start;
}

void box_layout(struct box *box, int width, int height, struct flow *flow, int flow_x, int flow_y)
{
    struct flow own = { .last_top = INT32_MIN };
    bool is_separate = box_is_separate(box);
    if (is_separate) {
        if (box->laid_width == width && box->laid_height == height)
            return;
        flow = &own;
        flow_x = flow_y = 0;
    }
    box->laid_width = width;
    box->laid_height = height;
    box->width = width;
    box->baseline = box->first_baseline = -1;

    int x = box->border[SIDE_LEFT] + box->padding[SIDE_LEFT];
    int y = box->border[SIDE_TOP] + box->padding[SIDE_TOP];
    int inner = most(width - box_extra_width(box), 0), extra = box_extra_height(box);
    int wanted = height >= 0 ? height : box_wanted_height(box);
    bool can_grow = box->is_cell || box->type == BOX_TABLE;
    if (wanted < 0 && has_aspect(box)) {
        wanted = most(by_aspect(box, width, true), extra);
        can_grow |= box->style->overflow == OVERFLOW_VISIBLE;
    }
    if (box->is_anonymous && wanted < 0)
        box->inner_height = box->parent ? box->parent->inner_height : page->view_height;
    else
        box->inner_height = wanted >= 0 ? box_limit_height(box, wanted) - extra : -1;

    struct margin margin = { 0 };
    int content = 0;
    if (box->type == BOX_TABLE) {
        content = table_layout(box, inner, wanted >= 0 ? most(wanted - extra, 0) : -1);
    } else if (box->type == BOX_FLEX) {
        content = flex_layout(box, inner, wanted >= 0 ? box->inner_height : -1);
    } else if (box->type == BOX_GRID) {
        content = grid_layout(box, inner, wanted >= 0 ? box->inner_height : -1);
    } else if (box->type == BOX_PICTURE) {
        content = picture_height(box, inner);
    } else if (box->type == BOX_CONTROL) {
        int other;
        control_size(box->node, &other, &content);
    } else if (box->has_lines) {
        content = lines_layout(box, x, y, inner, flow, flow_x, flow_y);
    } else {
        content = layout_blocks(box, x, y, inner, flow, flow_x, flow_y, &margin);
    }

    bool keeps_margin = !is_separate && wanted < 0 && !box->border[SIDE_BOTTOM] &&
                        !box->padding[SIDE_BOTTOM];
    if (!keeps_margin) {
        content += total(margin);
        margin = (struct margin){ 0 };
    }
    if (is_separate) /* those at the sides belong to the content then */
        content = most(content, flow_clear(flow, CLEAR_BOTH, y) - y);
    content = most(content, 0) + extra;
    box->height = wanted < 0 ? content : can_grow ? most(content, wanted) : wanted;
    box->height = box_limit_height(box, box->height);
    if (box->type == BOX_CONTROL)
        box->baseline = box->first_baseline = control_baseline(box->node, box->height);

    box->collapses = !is_separate && box->height == 0 && wanted < 0 && box->baseline < 0;
    join(&margin, box->margin[SIDE_BOTTOM]);
    if (box->collapses)
        join(&margin, box->margin[SIDE_TOP]);
    box->above = margin.above;
    box->below = margin.below;
}

void box_layout_alone(struct box *box, int width, int height)
{
    struct flow flow = { .last_top = INT32_MIN };
    box_layout(box, width, height, &flow, 0, 0);
}

void box_shift_content(struct box *box, int distance)
{
    if (!box->has_lines) {
        for (struct box *child = box->first; child; child = child->next)
            child->y += distance;
        return;
    }
    for (struct line *line = box->lines; line; line = line->next) {
        line->y += distance;
        for (struct fragment *part = line->first; part; part = part->next) {
            part->y += distance;
            if (part->box->type != BOX_TEXT)
                part->box->y += distance;
        }
    }
    for (int i = 0; i < box->item_count; i++) {
        if (box->items[i].type == ITEM_FLOAT || box->items[i].type == ITEM_ABSOLUTE)
            box->items[i].box->y += distance;
    }
}

/* --- Positions on the page ---------------------------------------------------- */

/* What the position of a box can be relative to. */
struct container {
    struct area area;
    struct area *bounds; /* of the box, or of the page */
};

static struct area join_areas(struct area a, struct area b)
{
    if (a.width <= 0 || a.height <= 0)
        return b;
    if (b.width <= 0 || b.height <= 0)
        return a;
    int x = least(a.x, b.x), y = least(a.y, b.y);
    return (struct area){ x, y, most(a.x + a.width, b.x + b.width) - x,
                          most(a.y + a.height, b.y + b.height) - y };
}

/* Two sizes from opposite sides, where the first one counts if both are given. */
static int offset_from(struct size first, struct size second, int whole)
{
    if (first.kind == SIZE_LENGTH)
        return size_in(first, whole);
    return second.kind == SIZE_LENGTH ? -size_in(second, whole) : 0;
}

/* The place in one direction for a box that is relative to its container. `start` and `end` are the
 * distances from both sides, `size` the one of the box, and `at` where it would be otherwise. */
static int place_absolute(int start, int length, const struct size *from, const struct size *to,
                          int margin_from, int margin_to, bool is_centred, int size, int at)
{
    bool has_from = from->kind == SIZE_LENGTH, has_to = to->kind == SIZE_LENGTH;
    int first = size_in(*from, length), last = size_in(*to, length);
    if (has_from && has_to && is_centred)
        return start + first + most(length - first - last - size, 0) / 2;
    if (has_from)
        return start + first + margin_from;
    if (has_to)
        return start + length - last - margin_to - size;
    return at + margin_from;
}

static void layout_absolute(struct box *box, const struct container *container)
{
    const struct style *style = box->style;
    const struct size *offset = style->offset;
    struct area area = container->area;
    if (style->position == POSITION_FIXED) {
        /* It would stay where it is while the rest scrolls. Here it is at the start or the end of
         * the page, so it does not cover anything for ever. */
        area = (struct area){ 0, 0, page->view_width, page->view_height };
        if (offset[SIDE_TOP].kind == SIZE_AUTO)
            area.height = most(area.height, page->box->height);
    }
    box_edges(box, area.width);
    int margins = box->margin[SIDE_LEFT] + box->margin[SIDE_RIGHT];
    int room = area.width - margins, width;
    if (offset[SIDE_LEFT].kind == SIZE_LENGTH)
        room -= size_in(offset[SIDE_LEFT], area.width);
    if (offset[SIDE_RIGHT].kind == SIZE_LENGTH)
        room -= size_in(offset[SIDE_RIGHT], area.width);
    bool is_stretched = offset[SIDE_LEFT].kind == SIZE_LENGTH &&
                        offset[SIDE_RIGHT].kind == SIZE_LENGTH;
    width = box_choose_width(box, area.width, most(room, 0), !is_stretched);

    int height = -1, extra = box_extra_height(box);
    int vertical = box->margin[SIDE_TOP] + box->margin[SIDE_BOTTOM];
    if (style->height.kind == SIZE_LENGTH && !box->ignores_size && !would_scroll(box))
        height = whole_size(box, style->height, area.height, extra);
    else if (style->height.kind == SIZE_AUTO && offset[SIDE_TOP].kind == SIZE_LENGTH &&
             offset[SIDE_BOTTOM].kind == SIZE_LENGTH && !would_scroll(box))
        height = most(area.height - vertical - size_in(offset[SIDE_TOP], area.height) -
                      size_in(offset[SIDE_BOTTOM], area.height), extra);
    box_layout_alone(box, width, height);

    box->x = place_absolute(area.x, area.width, &offset[SIDE_LEFT], &offset[SIDE_RIGHT],
                            box->margin[SIDE_LEFT], box->margin[SIDE_RIGHT],
                            is_auto(box, SIDE_LEFT) && is_auto(box, SIDE_RIGHT), width, box->x);
    box->y = place_absolute(area.y, area.height, &offset[SIDE_TOP], &offset[SIDE_BOTTOM],
                            box->margin[SIDE_TOP], box->margin[SIDE_BOTTOM],
                            is_auto(box, SIDE_TOP) && is_auto(box, SIDE_BOTTOM), box->height,
                            box->y);
}

static void finish(struct box *box, int x, int y, const struct container *container);

static void finish_child(struct box *box, struct box *child, const struct container *container)
{
    finish(child, box->x, box->y, container);
    if (!child->is_absolute || box->style->position != POSITION_STATIC)
        box->bounds = join_areas(box->bounds, child->bounds);
    else
        *container->bounds = join_areas(*container->bounds, child->bounds);
}

bool box_is_page(const struct box *box)
{
    return !box->is_anonymous && box->node &&
           (box->node->tag == TAG_HTML || box->node->tag == TAG_BODY);
}

static void find_shadow_reach(const struct box *box)
{
    if (box->style->shadow && !box->is_anonymous)
        page->shadow_reach = most(page->shadow_reach, shadow_reach(box->style));
}

/* Turn positions that are relative to the box around into positions on the page, from the outside
 * to the inside. Only then it is known where boxes with a position of their own go. */
static void finish(struct box *box, int x, int y, const struct container *container)
{
    const struct style *style = box->style;
    box->x += x;
    box->y += y;
    if (box->is_absolute)
        layout_absolute(box, container);
    if (style->position == POSITION_RELATIVE && !box->is_anonymous && box->parent) {
        box->x += offset_from(style->offset[SIDE_LEFT], style->offset[SIDE_RIGHT],
                              box->parent->width);
        box->y += offset_from(style->offset[SIDE_TOP], style->offset[SIDE_BOTTOM],
                              most(box->parent->inner_height, 0));
    }
    box->bounds = (struct area){ box->x, box->y, box->width, box->height };
    find_shadow_reach(box);
    if (box->marker.length > 0 || box->marker_type) { /* that is at the left of it */
        box->bounds.x -= 80;
        box->bounds.width += 80;
    }
    struct container own = { { box->x + box->border[SIDE_LEFT], box->y + box->border[SIDE_TOP],
                               box->width - box->border[SIDE_LEFT] - box->border[SIDE_RIGHT],
                               box->height - box->border[SIDE_TOP] - box->border[SIDE_BOTTOM] },
                             &box->bounds };
    if (style->position != POSITION_STATIC && !box->is_anonymous)
        container = &own;
    if (!box->has_lines) {
        for (struct box *child = box->first; child; child = child->next)
            finish_child(box, child, container);
    }
    for (struct line *line = box->lines; line; line = line->next) {
        line->y += box->y;
        for (struct fragment *part = line->first; part; part = part->next) {
            part->x += box->x;
            part->y += box->y;
            struct area area = { part->x, part->y, part->width, part->height };
            if (part->box->type == BOX_TEXT) {
                area.y -= part->box->style->font->ascent;
            } else if (part->box->type == BOX_INLINE) {
                if (part->is_start) {
                    find_shadow_reach(part->box);
                    part->box->x = part->x;
                    part->box->y = part->y;
                }
            } else {
                finish_child(box, part->box, container);
                continue;
            }
            box->bounds = join_areas(box->bounds, area);
        }
    }
    for (int i = 0; i < box->item_count && box->has_lines; i++) {
        struct item *item = &box->items[i];
        if (item->type != ITEM_FLOAT && item->type != ITEM_ABSOLUTE)
            continue;
        const struct container *around = container;
        struct container part = { .bounds = &box->bounds };
        for (const struct box *outer = item->box->parent; outer != box; outer = outer->parent) {
            if (outer->style->position == POSITION_STATIC)
                continue;
            part.area = (struct area){ outer->x, outer->y, outer->width, outer->height };
            around = &part; /* the innermost one */
            break;
        }
        finish_child(box, item->box, around);
    }
    if (style->overflow != OVERFLOW_VISIBLE && !would_scroll(box) && !box->is_anonymous) {
        bool is_page = box_is_page(box);
        box->bounds = area_intersect(box->bounds, (struct area){
            box->x, is_page ? box->bounds.y : box->y, box->width,
            is_page ? box->bounds.height : box->height });
    }
}

static bool has_background(const struct style *style)
{
    return style && (style->background || style->picture || style->layers);
}

void page_layout(struct page *of_page, int width, int height)
{
    page = of_page;
    arena_clear(&page->layout);
    page->box = NULL;
    page->view_width = width;
    page->view_height = height;
    page->shadow_reach = 0;
    page->content = NULL;
    style_page(page);
    boxes_build(page);

    struct box *box = page->box;
    box_layout_alone(box, width, -1);
    struct area bounds = { 0 };
    struct container container = { { 0, 0, width, height }, &bounds };
    finish(box, 0, 0, &container);
    if (box->style->overflow != OVERFLOW_VISIBLE)
        bounds.width = least(bounds.width, most(width - bounds.x, 0));
    bounds = join_areas(bounds, box->bounds);
    page->width = most(width, least(bounds.x + bounds.width, 20000));
    page->height = most(box->height, bounds.y + bounds.height);

    /* The colour behind everything is that of the root, or else of the body. */
    const struct style *root = page->root->style, *body = page->body ? page->body->style : NULL;
    page->background = 0xFFFFFF;
    page->canvas = has_background(root) ? root : has_background(body) ? body : NULL;
    if (page->canvas && page->canvas->background)
        page->background = blend(page->canvas->background, 0xFFFFFFFF) & 0xFFFFFF;
}
