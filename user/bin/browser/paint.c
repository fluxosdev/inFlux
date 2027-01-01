#include "browser.h"

/*
 * Drawing a page. Boxes are drawn in several steps, so that text is on top of all backgrounds, and
 * boxes with a position of their own are on top of everything else. To find out what is at a
 * position, the same is done without drawing: it is what would be drawn there last.
 */

#define MAX_LAYERS      512
#define MAX_BACKGROUNDS 8 /* above each other, for one box */

#define COLOUR_MATCH         0xFFEE66 /* behind what has been found */
#define COLOUR_CURRENT_MATCH 0xFF9933 /* the same for the one that has been looked for last */

/* Where something can be seen. */
struct clipping {
    struct area area;
    const struct box *round; /* the innermost box with round corners that cuts it off, or NULL */
};

static const struct page *painted;

static struct {
    const struct node *focus;
    bool is_probe;  /* look for what is at this position instead of drawing */
    int x, y;
    struct node *found;

    /* Boxes with a position of their own. */
    struct layer {
        const struct box *box;
        struct clipping clip;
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

/* Draw the picture in the background, as often as it fits. */
static void draw_tiles(const struct style *style, struct area inside)
{
    const struct picture *picture = style->picture;
    if (!picture || !picture->pixels)
        return;
    struct area tile = picture_tile(style, inside);
    struct area range = tile_range(tile, (enum repeat)style->picture_repeat);
    for (int y = range.y; y < range.y + range.height; y += tile.height) {
        for (int x = range.x; x < range.x + range.width; x += tile.width)
            draw_picture(picture->pixels, picture->stored_width, picture->stored_height,
                         (struct area){ x, y, tile.width, tile.height }, picture->is_opaque);
    }
}

/* Draw what is in the background besides its colour. `inside` is what the sizes are relative to. */
static void draw_layers(const struct style *style, struct area inside, struct area area)
{
    struct area before = drawn_area();
    struct text layers[MAX_BACKGROUNDS], rest = { "", 0 };
    int count = 0, picture = 0;
    draw_only(area);
    if (drawn_area().width == 0) {
        set_drawn_area(before);
        return;
    }
    if (!style->layers)
        draw_tiles(style, inside);
    else
        rest = *style->layers;
    while (rest.length > 0 && count < MAX_BACKGROUNDS)
        layers[count++] = next_layer(&rest);
    for (int i = count; i-- > 0;) {
        if (text_contains(layers[i], "url("))
            picture = i; /* only the first one of them has been loaded */
    }
    while (count-- > 0) { /* the first one is on top */
        struct text gradient;
        if (gradient_find(layers[count], &gradient))
            draw_gradient(style, gradient, gradient_tile(style, inside),
                          (enum repeat)style->picture_repeat);
        else if (count == picture)
            draw_tiles(style, inside);
    }
    set_drawn_area(before);
}

/* Draw everything that belongs to a box but is not its content. */
static void draw_decoration(const struct style *style, struct area area, const int borders[SIDES],
                            const struct radii *radii)
{
    struct radii inner;
    struct area inside = { area.x + borders[SIDE_LEFT], area.y + borders[SIDE_TOP],
                           area.width - borders[SIDE_LEFT] - borders[SIDE_RIGHT],
                           area.height - borders[SIDE_TOP] - borders[SIDE_BOTTOM] };
    if (radii)
        inner = radii_inside(radii, borders);
    draw_shadows(style, area, radii, false);
    if (style != painted->canvas && /* otherwise it is behind the whole page */
        (style->background || style->picture || style->layers)) {
        struct rounding rounding;
        if (radii)
            rounding_start(&rounding, area, radii);
        if (style->background)
            fill_blended(area.x, area.y, area.width, area.height, style->background);
        draw_layers(style, inside, area);
        if (radii)
            rounding_end(&rounding);
    }
    draw_shadows(style, inside, radii ? &inner : NULL, true);
    if (!radii) {
        draw_borders(area, style, borders);
        return;
    }
    uint32_t colours[SIDES];
    for (int side = 0; side < SIDES; side++) {
        enum border_style kind = (enum border_style)style->border_style[side];
        bool is_lit = (side == SIDE_TOP || side == SIDE_LEFT) != (kind == BORDER_INSET);
        uint32_t colour = opaque(style->border_colour[side]);
        if (kind == BORDER_INSET || kind == BORDER_OUTSET)
            colour = is_lit ? lighter(colour) : darker(colour);
        colours[side] = style->border_colour[side] >> 24 ? 0xFF000000 | colour : 0;
    }
    draw_round_borders(area, radii, borders, colours);
}

static void draw_content(const struct box *box)
{
    const struct picture *picture = box->node->picture;
    const struct style *style = box->style;
    if (!is_visible(box) || painter.is_probe || !picture->pixels)
        return;
    struct area inside = box_content(box), before = drawn_area();
    struct area whole = { box->x, box->y, box->width, box->height };
    struct area area = picture_fit((enum fit)style->object_fit, style->object_x, style->object_y,
                                   zoomed(picture->width), zoomed(picture->height), inside);
    draw_only(inside);
    if (drawn_area().width > 0 && area.width > 0 && area.height > 0) {
        struct radii radii;
        struct rounding rounding;
        bool is_round = radii_find(style, whole, &radii);
        if (is_round) {
            int edges[SIDES];
            for (int side = 0; side < SIDES; side++)
                edges[side] = box->border[side] + box->padding[side];
            radii = radii_inside(&radii, edges);
            rounding_start(&rounding, inside, &radii);
        }
        draw_picture(picture->pixels, picture->stored_width, picture->stored_height, area,
                     picture->is_opaque);
        if (is_round)
            rounding_end(&rounding);
    }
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
        if (area.width > 0 && area.height > 0)
            control_draw(box->node, area, box->node == painter.focus);
        return;
    }
    struct radii radii;
    bool is_round = radii_find(box->style, area, &radii);
    draw_decoration(box->style, area, box->border, is_round ? &radii : NULL);
}

/* --- Text --------------------------------------------------------------------- */

static void draw_letters(const struct fragment *part, uint32_t colour)
{
    const struct style *style = part->box->style;
    const struct page_font *font = style->font;
    int thickness = font->ascent > 24 ? 2 : 1;
    font_draw(font, part->x, part->y, part->text, size_in(style->letter_spacing, 0), colour);
    if (style->decoration & DECORATION_UNDERLINE)
        fill(part->x, part->y + thickness, part->width, thickness, colour);
    if (style->decoration & DECORATION_OVERLINE)
        fill(part->x, part->y - font->ascent, part->width, thickness, colour);
    if (style->decoration & DECORATION_THROUGH)
        fill(part->x, part->y - font->ascent / 3, part->width, thickness, colour);
}

/* Draw what is in a range of the text of the page in other colours. */
static void draw_marked(const struct fragment *part, struct range range, uint32_t colour,
                        uint32_t behind)
{
    size_t start = part->run->start, end = start + part->text.length;
    if (range.end <= start || range.start >= end)
        return;
    int from = range.start > start ? fragment_width(part, range.start - start) : 0;
    int to = fragment_width(part, range.end - start);
    struct area before = drawn_area();
    struct area area = { part->x + from, part->y - part->box->style->font->ascent, to - from,
                         part->height };
    draw_only(area);
    if (drawn_area().width > 0) {
        fill(area.x, area.y, area.width, area.height, behind);
        draw_letters(part, colour);
    }
    set_drawn_area(before);
}

static void draw_marks(const struct fragment *part)
{
    const struct content *content = painted->content;
    size_t end = part->run->start + part->text.length;
    int low = 0, high = content->match_count; /* look for the first one that ends after the start */
    while (low < high) {
        int middle = (low + high) / 2;
        if (content->matches[middle].end <= part->run->start)
            low = middle + 1;
        else
            high = middle;
    }
    for (int i = low; i < content->match_count && content->matches[i].start < end; i++)
        draw_marked(part, content->matches[i], COLOUR_TEXT,
                    i == content->current ? COLOUR_CURRENT_MATCH : COLOUR_MATCH);
    draw_marked(part, content->selection, COLOUR_SELECTED, COLOUR_SELECTION);
}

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
    draw_letters(part, opaque(style->colour));
    if (painted->content && part->run)
        draw_marks(part);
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
    struct radii radii;
    bool is_round = radii_find(box->style, area, &radii);
    for (int i = 0; i < CORNERS; i++) {
        bool is_left = i == CORNER_TOP_LEFT || i == CORNER_BOTTOM_LEFT;
        if (!(is_left ? part->is_start : part->is_end))
            radii.x[i] = radii.y[i] = 0;
    }
    draw_decoration(box->style, area, widths, is_round ? &radii : NULL);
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

/* With its shadow. */
static struct area reach_of(const struct box *box)
{
    int reach = painted->shadow_reach;
    return (struct area){ box->bounds.x - reach, box->bounds.y - reach,
                          box->bounds.width + 2 * reach, box->bounds.height + 2 * reach };
}

static bool is_near(const struct box *box)
{
    return area_intersect(drawn_area(), reach_of(box)).width > 0;
}

/* A box that is handled as a whole. */
static void paint_whole(const struct box *box)
{
    if (is_near(box) && !is_layer(box))
        paint_all(box);
}

bool box_clips(const struct box *box)
{
    enum overflow overflow = (enum overflow)box->style->overflow;
    return !box->is_anonymous && !box_is_page(box) &&
           (overflow == OVERFLOW_HIDDEN || overflow == OVERFLOW_CLIP);
}

struct area box_inside(const struct box *box)
{
    return (struct area){ box->x + box->border[SIDE_LEFT], box->y + box->border[SIDE_TOP],
                          box->width - box->border[SIDE_LEFT] - box->border[SIDE_RIGHT],
                          box->height - box->border[SIDE_TOP] - box->border[SIDE_BOTTOM] };
}

/* The round corners that a box cuts off its content with. Returns false if it has none. */
static bool find_inner_radii(const struct box *box, struct radii *radii)
{
    struct area area = { box->x, box->y, box->width, box->height };
    if (!radii_find(box->style, area, radii))
        return false;
    *radii = radii_inside(radii, box->border);
    return true;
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
    struct rounding rounding = { .before = NULL };
    struct radii radii;
    if (box_clips(box)) {
        draw_only(box_inside(box));
        if (!painter.is_probe && find_inner_radii(box, &radii))
            rounding_start(&rounding, box_inside(box), &radii);
    }

    if (box->has_lines && step == STEP_FLOATS) {
        for (int i = 0; i < box->item_count; i++) {
            if (box->items[i].type == ITEM_FLOAT)
                paint_whole(box->items[i].box);
        }
    } else if (box->has_lines && step == STEP_CONTENT) {
        struct area drawn = drawn_area();
        for (const struct line *line = box->lines; line; line = line->next) {
            for (const struct fragment *part = line->first; part; part = part->next) {
                int reach = 100 + painted->shadow_reach;
                if (part->y - reach > drawn.y + drawn.height ||
                    part->y + part->height + reach < drawn.y)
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
    rounding_end(&rounding);
    set_drawn_area(before);
}

/* Find the boxes that are drawn on their own. Where they can be seen is limited by boxes around
 * them, but only by those that their position is relative to. */
static void find_layers(const struct box *box, struct clipping clip, struct clipping outer_clip)
{
    /* `clip` is for boxes in the normal flow, `outer_clip` for those with a position. */
    if (is_layer(box)) {
        if (box->is_absolute)
            clip = outer_clip;
        if (painter.layer_count < MAX_LAYERS &&
            area_intersect(clip.area, reach_of(box)).width > 0)
            painter.layers[painter.layer_count++] = (struct layer){ box, clip };
    }
    if (box_clips(box)) {
        struct radii radii;
        clip.area = area_intersect(clip.area, box_inside(box));
        if (find_inner_radii(box, &radii))
            clip.round = box;
    }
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
        draw_only(layer->clip.area);
        if (drawn_area().width > 0) {
            struct rounding rounding = { .before = NULL };
            struct radii radii;
            const struct box *round = layer->clip.round;
            if (round && !painter.is_probe && find_inner_radii(round, &radii))
                rounding_start(&rounding, box_inside(round), &radii);
            paint_all(layer->box);
            rounding_end(&rounding);
        }
        set_drawn_area(before);
    }
}

static void paint_page(const struct page *page)
{
    painter.layer_count = 0;
    const struct clipping all = { drawn_area(), NULL };
    find_layers(page->box, all, all);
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
        draw_layers(page->canvas, whole, area);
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
    painted = page;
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
