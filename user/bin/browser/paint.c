#include "browser.h"

/*
 * Drawing a page. Boxes are drawn in several steps, so that text is on top of all backgrounds, and
 * boxes with a position of their own are on top of everything else. To find out what is at a
 * position, the same is done without drawing: it is what would be drawn there last.
 */

#define MAX_LAYERS 512

static struct {
    const struct node *focus;
    bool is_probe;  /* look for what is at this position instead of drawing */
    int x, y;
    struct node *found;

    /* Boxes with a position of their own. */
    struct layer {
        const struct box *box;
        struct area clip; /* where it can be seen */
    } layers[MAX_LAYERS];
    int layer_count;
} painter;

/* --- Colours ------------------------------------------------------------------ */

static uint32_t opaque(uint32_t colour)
{
    return colour & 0xFFFFFF;
}

static uint32_t darker(uint32_t colour)
{
    return (colour >> 1 & 0x7F7F7F) + (colour >> 3 & 0x1F1F1F);
}

static uint32_t lighter(uint32_t colour)
{
    return blend(0x90FFFFFF, colour) & 0xFFFFFF;
}

/* --- Boxes -------------------------------------------------------------------- */

/* A line at one side of a box. Corners belong to both, so they are cut diagonally. */
static void draw_side(struct area area, int side, const int widths[SIDES], int from, int to,
                      uint32_t colour)
{
    int width = widths[side];
    for (int i = from; i < to; i++) { /* one row of pixels after the other, from the outside */
        int before = widths[side == SIDE_TOP || side == SIDE_BOTTOM ? SIDE_LEFT : SIDE_TOP] * i /
                     width;
        int after = widths[side == SIDE_TOP || side == SIDE_BOTTOM ? SIDE_RIGHT : SIDE_BOTTOM] * i /
                    width;
        if (side == SIDE_TOP)
            fill(area.x + before, area.y + i, area.width - before - after, 1, colour);
        else if (side == SIDE_BOTTOM)
            fill(area.x + before, area.y + area.height - 1 - i, area.width - before - after, 1,
                 colour);
        else if (side == SIDE_LEFT)
            fill(area.x + i, area.y + before, 1, area.height - before - after, colour);
        else
            fill(area.x + area.width - 1 - i, area.y + before, 1, area.height - before - after,
                 colour);
    }
}

static void draw_dashes(struct area area, int side, int width, int length, uint32_t colour)
{
    bool is_vertical = side == SIDE_LEFT || side == SIDE_RIGHT;
    int whole = is_vertical ? area.height : area.width;
    int x = side == SIDE_RIGHT ? area.x + area.width - width : area.x;
    int y = side == SIDE_BOTTOM ? area.y + area.height - width : area.y;
    struct area drawn = drawn_area(); /* a page can be very long */
    int first = is_vertical ? drawn.y - y : drawn.x - x;
    int last = first + (is_vertical ? drawn.height : drawn.width);
    for (int at = first > 0 ? first / (2 * length) * 2 * length : 0; at < whole && at < last;
         at += 2 * length) {
        int part = whole - at < length ? whole - at : length;
        fill(is_vertical ? x : x + at, is_vertical ? y + at : y, is_vertical ? width : part,
             is_vertical ? part : width, colour);
    }
}

static void draw_borders(struct area area, const struct style *style, const int widths[SIDES])
{
    for (int side = 0; side < SIDES; side++) {
        int width = widths[side];
        uint32_t colour = opaque(style->border_colour[side]);
        if (width <= 0 || style->border_colour[side] >> 24 == 0)
            continue;
        bool is_lit = side == SIDE_TOP || side == SIDE_LEFT;
        switch ((enum border_style)style->border_style[side]) {
        case BORDER_DASHED:
            draw_dashes(area, side, width, 3 * width > 3 ? 3 * width : 4, colour);
            break;
        case BORDER_DOTTED:
            draw_dashes(area, side, width, width, colour);
            break;
        case BORDER_DOUBLE:
            if (width < 3) {
                draw_side(area, side, widths, 0, width, colour);
                break;
            }
            draw_side(area, side, widths, 0, (width + 1) / 3, colour);
            draw_side(area, side, widths, width - (width + 1) / 3, width, colour);
            break;
        case BORDER_INSET:
        case BORDER_OUTSET:
            is_lit ^= style->border_style[side] == BORDER_INSET;
            draw_side(area, side, widths, 0, width, is_lit ? lighter(colour) : darker(colour));
            break;
        case BORDER_GROOVE:
        case BORDER_RIDGE:
            is_lit ^= style->border_style[side] == BORDER_GROOVE;
            draw_side(area, side, widths, 0, width / 2, is_lit ? lighter(colour) : darker(colour));
            draw_side(area, side, widths, width / 2, width,
                      is_lit ? darker(colour) : lighter(colour));
            break;
        default:
            draw_side(area, side, widths, 0, width, colour);
        }
    }
}

static void probe(struct area area, struct node *node)
{
    if (painter.is_probe && node && area_contains(area, painter.x, painter.y) &&
        area_contains(drawn_area(), painter.x, painter.y))
        painter.found = node;
}

static bool is_visible(const struct box *box)
{
    return box->style->visibility == 0 && (!box->style->is_transparent || painter.is_probe);
}

static const struct page *painted;

/* Draw the picture in the background, as often as it fits. */
static void draw_tiles(const struct style *style, struct area inside, struct area area)
{
    const struct picture *picture = style->picture;
    enum repeat repeat = (enum repeat)style->picture_repeat;
    if (!picture || !picture->pixels)
        return;
    struct area tile = picture_tile(style, inside), before = drawn_area();
    draw_only(area);
    struct area drawn = drawn_area();
    int left = tile.x, right = tile.x + 1, top = tile.y, bottom = tile.y + 1;
    if (repeat != REPEAT_NONE && repeat != REPEAT_Y && tile.width > 0) {
        left = drawn.x - ((drawn.x - tile.x) % tile.width + tile.width) % tile.width;
        right = drawn.x + drawn.width;
    }
    if (repeat != REPEAT_NONE && repeat != REPEAT_X && tile.height > 0) {
        top = drawn.y - ((drawn.y - tile.y) % tile.height + tile.height) % tile.height;
        bottom = drawn.y + drawn.height;
    }
    for (int y = top; y < bottom && tile.height > 0 && drawn.width > 0; y += tile.height) {
        for (int x = left; x < right && tile.width > 0; x += tile.width)
            draw_picture(picture->pixels, picture->stored_width, picture->stored_height,
                         (struct area){ x, y, tile.width, tile.height }, picture->is_opaque);
    }
    set_drawn_area(before);
    if (style->veil)
        fill_blended(area.x, area.y, area.width, area.height, style->veil);
}

static void draw_background(const struct box *box, struct area area, const int borders[SIDES])
{
    const struct style *style = box->style;
    if (style == painted->canvas) /* it is behind the whole page */
        return;
    if (style->background)
        fill_blended(area.x, area.y, area.width, area.height, style->background);
    struct area inside = { area.x + borders[SIDE_LEFT], area.y + borders[SIDE_TOP],
                           area.width - borders[SIDE_LEFT] - borders[SIDE_RIGHT],
                           area.height - borders[SIDE_TOP] - borders[SIDE_BOTTOM] };
    draw_tiles(style, inside, area);
}

static void draw_content(const struct box *box)
{
    const struct picture *picture = box->node->picture;
    const struct style *style = box->style;
    if (!is_visible(box) || painter.is_probe || !picture->pixels)
        return;
    struct area inside = box_content(box), before = drawn_area();
    struct area area = picture_fit((enum fit)style->object_fit, style->object_x, style->object_y,
                                   picture->width, picture->height, inside);
    draw_only(inside);
    if (drawn_area().width > 0 && area.width > 0 && area.height > 0)
        draw_picture(picture->pixels, picture->stored_width, picture->stored_height, area,
                     picture->is_opaque);
    set_drawn_area(before);
}

static void draw_frame(const struct box *box)
{
    struct area area = { box->x, box->y, box->width, box->height };
    if (box->type == BOX_TABLE) {
        int y, height;
        table_frame(box, &y, &height);
        area.y += y;
        area.height = height;
    }
    if (!is_visible(box) || box->is_anonymous)
        return;
    probe(area, box->node);
    if (painter.is_probe)
        return;
    if (box->type == BOX_CONTROL) {
        control_draw(box->node, area, box->node == painter.focus);
        return;
    }
    draw_background(box, area, box->border);
    draw_borders(area, box->style, box->border);
}

/* --- Text --------------------------------------------------------------------- */

static void draw_text_part(const struct fragment *part)
{
    const struct style *style = part->box->style;
    const struct page_font *font = style->font;
    struct area area = { part->x, part->y - font->ascent, part->width, part->height };
    if (!is_visible(part->box))
        return;
    probe(area, part->box->node);
    if (painter.is_probe)
        return;
    uint32_t colour = opaque(style->colour);
    int thickness = font->ascent > 24 ? 2 : 1;
    font_draw(font, part->x, part->y, part->text, size_in(style->letter_spacing, 0), colour);
    if (style->decoration & DECORATION_UNDERLINE)
        fill(part->x, part->y + thickness, part->width, thickness, colour);
    if (style->decoration & DECORATION_OVERLINE)
        fill(part->x, area.y, part->width, thickness, colour);
    if (style->decoration & DECORATION_THROUGH)
        fill(part->x, part->y - font->ascent / 3, part->width, thickness, colour);
}

/* A piece of a box that can go over several lines. The borders at the sides are only where it
 * starts and ends. */
static void draw_piece(const struct fragment *part)
{
    const struct box *box = part->box;
    struct area area = { part->x, part->y, part->width, part->height };
    if (!is_visible(box))
        return;
    if (painter.is_probe)
        return; /* the text in it counts */
    int widths[SIDES];
    memcpy(widths, box->border, sizeof(widths));
    if (!part->is_start)
        widths[SIDE_LEFT] = 0;
    if (!part->is_end)
        widths[SIDE_RIGHT] = 0;
    draw_background(box, area, widths);
    draw_borders(area, box->style, widths);
}

/* The number or symbol of a list item, beside its first line. */
static void draw_marker(const struct box *box)
{
    if ((box->marker.length == 0 && !box->marker_type) || !is_visible(box) || painter.is_probe)
        return;
    const struct page_font *font = box->style->font;
    uint32_t colour = opaque(box->style->colour);
    int baseline = box->y + (box->first_baseline >= 0 ? box->first_baseline
                                                      : box->border[SIDE_TOP] + font->ascent);
    if (box->marker.length > 0) {
        int width = font_width(font, box->marker, 0);
        font_draw(font, box->x - width - 6, baseline, box->marker, 0, colour);
        return;
    }
    static const char *const disc[] = { " ### ", "#####", "#####", "#####", " ### " };
    static const char *const circle[] = { " ### ", "#   #", "#   #", "#   #", " ### " };
    int x = box->x - 14, y = baseline - font->ascent / 3 - 2;
    if (box->marker_type == LIST_SQUARE)
        fill(x, y, 5, 5, colour);
    else
        draw_pattern(x, y, box->marker_type == LIST_DISC ? disc : circle, 5, colour);
}

/* --- Everything in order -------------------------------------------------------- */

enum step {
    STEP_FRAMES,  /* backgrounds and borders of blocks */
    STEP_FLOATS,  /* boxes at the sides, with all that is in them */
    STEP_CONTENT, /* text, and what is in lines */
};

static void paint(const struct box *box, enum step step);

static bool is_layer(const struct box *box)
{
    return !box->is_anonymous && box->type != BOX_TEXT &&
           (box->is_absolute || (box->style->position == POSITION_RELATIVE &&
                                 box->type != BOX_INLINE && box->style->z_index != 0));
}

static void paint_all(const struct box *box)
{
    paint(box, STEP_FRAMES);
    paint(box, STEP_FLOATS);
    paint(box, STEP_CONTENT);
}

static bool is_near(const struct box *box)
{
    return area_intersect(drawn_area(), box->bounds).width > 0;
}

/* A box that is handled as a whole. */
static void paint_whole(const struct box *box)
{
    if (is_near(box) && !is_layer(box))
        paint_all(box);
}

static bool clips(const struct box *box)
{
    enum overflow overflow = (enum overflow)box->style->overflow;
    return !box->is_anonymous && !box_is_page(box) &&
           (overflow == OVERFLOW_HIDDEN || overflow == OVERFLOW_CLIP);
}

static struct area inside_of(const struct box *box)
{
    return (struct area){ box->x + box->border[SIDE_LEFT], box->y + box->border[SIDE_TOP],
                          box->width - box->border[SIDE_LEFT] - box->border[SIDE_RIGHT],
                          box->height - box->border[SIDE_TOP] - box->border[SIDE_BOTTOM] };
}

static void paint(const struct box *box, enum step step)
{
    if (!is_near(box))
        return;
    struct area before = drawn_area();
    if (step == STEP_FRAMES)
        draw_frame(box);
    if (step == STEP_CONTENT)
        draw_marker(box);
    if (step == STEP_CONTENT && box->type == BOX_PICTURE)
        draw_content(box);
    if (clips(box))
        draw_only(inside_of(box));

    if (box->has_lines && step == STEP_FLOATS) {
        for (int i = 0; i < box->item_count; i++) {
            if (box->items[i].type == ITEM_FLOAT)
                paint_whole(box->items[i].box);
        }
    } else if (box->has_lines && step == STEP_CONTENT) {
        struct area drawn = drawn_area();
        for (const struct line *line = box->lines; line; line = line->next) {
            for (const struct fragment *part = line->first; part; part = part->next) {
                if (part->y - 100 > drawn.y + drawn.height ||
                    part->y + part->height + 100 < drawn.y)
                    continue;
                if (part->box->type == BOX_TEXT)
                    draw_text_part(part);
                else if (part->box->type == BOX_INLINE)
                    draw_piece(part);
                else
                    paint_whole(part->box);
            }
        }
    } else if (!box->has_lines) {
        for (const struct box *child = box->first; child; child = child->next) {
            if (is_layer(child))
                continue;
            if (child->is_floating) {
                if (step == STEP_FLOATS)
                    paint_whole(child);
            } else {
                paint(child, step);
            }
        }
    }
    set_drawn_area(before);
}

/* Find the boxes that are drawn on their own. Where they can be seen is limited by boxes around
 * them, but only by those that their position is relative to. */
static void find_layers(const struct box *box, struct area clip, struct area outer_clip)
{
    /* `clip` is for boxes in the normal flow, `outer_clip` for those with a position. */
    if (is_layer(box)) {
        if (box->is_absolute)
            clip = outer_clip;
        if (painter.layer_count < MAX_LAYERS && area_intersect(clip, box->bounds).width > 0)
            painter.layers[painter.layer_count++] = (struct layer){ box, clip };
    }
    if (clips(box))
        clip = area_intersect(clip, inside_of(box));
    if (box->style->position != POSITION_STATIC && !box->is_anonymous)
        outer_clip = clip;
    if (!box->has_lines) {
        for (const struct box *child = box->first; child; child = child->next)
            find_layers(child, clip, outer_clip);
        return;
    }
    for (int i = 0; i < box->item_count; i++) {
        enum item_type type = box->items[i].type;
        if (type == ITEM_BOX || type == ITEM_FLOAT || type == ITEM_ABSOLUTE)
            find_layers(box->items[i].box, clip, outer_clip);
    }
}

static int level_of(const struct layer *layer)
{
    return layer->box->style->z_index;
}

static void paint_layers(bool below)
{
    struct area before = drawn_area();
    for (int i = 0; i < painter.layer_count; i++) {
        const struct layer *layer = &painter.layers[i];
        if ((level_of(layer) < 0) != below)
            continue;
        draw_only(layer->clip);
        if (drawn_area().width > 0)
            paint_all(layer->box);
        set_drawn_area(before);
    }
}

static void paint_page(const struct page *page)
{
    painter.layer_count = 0;
    find_layers(page->box, drawn_area(), drawn_area());
    for (int i = 1; i < painter.layer_count; i++) { /* they stay in order if they are equal */
        struct layer layer = painter.layers[i];
        int j = i;
        for (; j > 0 && level_of(&painter.layers[j - 1]) > level_of(&layer); j--)
            painter.layers[j] = painter.layers[j - 1];
        painter.layers[j] = layer;
    }
    paint_layers(true);
    paint_all(page->box);
    paint_layers(false);
}

void page_draw(const struct page *page, const struct node *focus)
{
    struct area area = drawn_area();
    fill(area.x, area.y, area.width, area.height, page->background);
    painted = page;
    if (page->canvas) {
        struct area whole = { 0, 0, page->width, page->height };
        draw_tiles(page->canvas, whole, area);
    }
    painter.focus = focus;
    painter.is_probe = false;
    paint_page(page);
}

struct node *page_find(const struct page *page, int x, int y)
{
    static uint32_t pixel;
    draw_on(&pixel, 1, 1); /* so that everything elsewhere is skipped */
    draw_within((struct area){ 0, 0, 1, 1 }, -x, -y);
    painter.is_probe = true;
    painter.x = x;
    painter.y = y;
    painter.found = NULL;
    paint_page(page);
    painter.is_probe = false;
    return painter.found;
}

static bool is_target(const struct node *node, const char *name)
{
    const char *other = node->tag == TAG_A ? node_attribute(node, "name") : NULL;
    return (node->id && strcmp(node->id->text, name) == 0) || (other && strcmp(other, name) == 0);
}

int page_position(const struct page *page, const char *name)
{
    for (struct node *node = page->root; node; node = node_next(node, page->root)) {
        if (!node->name || !is_target(node, name))
            continue;
        /* If it cannot be seen, what comes next can. */
        for (; node; node = node_next(node, page->root)) {
            if (node->name && node->box)
                return node->box->y;
        }
        return page->height;
    }
    return -1;
}

struct node *page_anchor(const struct page *page, int top, int height)
{
    struct node *around = NULL;
    for (struct node *node = page->root; node; node = node_next(node, page->root)) {
        const struct box *box = node->name ? node->box : NULL;
        if (!box || box->type == BOX_INLINE || box->is_absolute || box->height == 0)
            continue;
        if (box->y >= top && box->y < top + height)
            return node;
        if (box->y < top && box->y + box->height > top)
            around = node;
    }
    return around;
}
