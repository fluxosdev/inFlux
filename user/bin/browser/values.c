#include <math.h>

#include "browser.h"

/* The properties of CSS, and the values that they can have. */

#define RANGE (FIXED_ONE * 1000000) /* numbers are limited to this, positive or negative */

/* What a property can be, besides its words. */
#define TAKES_LENGTH   0x01
#define TAKES_PERCENT  0x02
#define TAKES_NUMBER   0x04
#define TAKES_COLOUR   0x08
#define TAKES_TEXT     0x10 /* anything, which is looked at later */
#define TAKES_NEGATIVE 0x20
#define IS_INHERITED   0x40
#define IS_SHORT       0x80 /* it stands for several others */

#define BREAKS     "none hidden solid dashed dotted double groove ridge inset outset"
#define ARRANGES   "auto normal start end center space-between space-around space-evenly stretch " \
                   "baseline flex-start flex-end left right self-start self-end"
#define WIDTHS     "thin medium thick"
#define AUTO_SIZE  TAKES_LENGTH | TAKES_PERCENT

enum property {
    /* These have to be known before the others, in this order. */
    P_FONT_SIZE, P_COLOUR,
    P_FONT_FAMILY, P_FONT_WEIGHT, P_FONT_STYLE, P_LINE_HEIGHT, P_TEXT_ALIGN, P_TEXT_INDENT,
    P_LETTER_SPACING, P_TEXT_TRANSFORM, P_WHITE_SPACE, P_OVERFLOW_WRAP, P_WORD_BREAK, P_VISIBILITY,
    P_LIST_TYPE, P_LIST_POSITION, P_BORDER_COLLAPSE, P_BORDER_SPACING, P_CAPTION_SIDE,
    P_DISPLAY, P_POSITION, P_FLOAT, P_CLEAR, P_OVERFLOW, P_BOX_SIZING, P_VERTICAL_ALIGN,
    P_DECORATION, P_BACKGROUND, P_CONTENT, P_Z_INDEX, P_OPACITY,
    P_MASK, P_MASK_IMAGE, P_OLD_MASK, P_OLD_MASK_IMAGE,
    P_WIDTH, P_HEIGHT, P_MIN_WIDTH, P_MIN_HEIGHT, P_MAX_WIDTH, P_MAX_HEIGHT,
    /* Each four of these are in the order of the sides. */
    P_MARGIN, P_PADDING = P_MARGIN + SIDES, P_OFFSET = P_PADDING + SIDES,
    P_BORDER_WIDTH = P_OFFSET + SIDES, P_BORDER_STYLE = P_BORDER_WIDTH + SIDES,
    P_BORDER_COLOUR = P_BORDER_STYLE + SIDES, P_AFTER_SIDES = P_BORDER_COLOUR + SIDES,
    P_FLEX_DIRECTION = P_AFTER_SIDES, P_FLEX_WRAP, P_JUSTIFY, P_ALIGN_ITEMS, P_ALIGN_SELF,
    P_ALIGN_CONTENT, P_FLEX_GROW, P_FLEX_SHRINK, P_FLEX_BASIS, P_ORDER, P_ROW_GAP, P_COLUMN_GAP,
    P_JUSTIFY_ITEMS, P_JUSTIFY_SELF,
    P_GRID, /* these are in the order of enum grid_part */
    P_GRID_ROW_START = P_GRID + GRID_ROW_START, P_GRID_COLUMN_START = P_GRID + GRID_COLUMN_START,
    P_PICTURE = P_GRID + GRID_PARTS, P_VEIL, P_LAYERS, P_PICTURE_REPEAT, P_PICTURE_POSITION,
    P_PICTURE_SIZE, P_BACKGROUND_CLIP, P_OBJECT_FIT, P_OBJECT_POSITION, P_ASPECT_RATIO, P_SHADOW,
    P_RADIUS, P_AFTER_RADIUS = P_RADIUS + CORNERS, /* in the order of the corners */

    /* These are only for drawings, whose library reads them. The first ones are inherited. */
    P_DRAWING = P_AFTER_RADIUS, P_FILL = P_DRAWING, P_FILL_OPACITY, P_FILL_RULE, P_CLIP_RULE,
    P_STROKE, P_STROKE_WIDTH, P_STROKE_CAP, P_STROKE_JOIN, P_STROKE_MITER, P_STROKE_DASHES,
    P_STROKE_OFFSET, P_STROKE_OPACITY, P_TEXT_ANCHOR, P_BASELINE, P_PAINT_ORDER, P_MARKER,
    P_MARKER_START, P_MARKER_MIDDLE, P_MARKER_END,
    P_STOP_COLOUR, P_STOP_OPACITY, P_FLOOD_COLOUR, P_FLOOD_OPACITY, P_CLIP_PATH, P_FILTER, P_BLEND,
    P_TRANSFORM,

    P_SHORT, /* from here on, they stand for others */
    P_ALL_MARGIN = P_SHORT, P_ALL_PADDING, P_ALL_OFFSET, P_ALL_WIDTH, P_ALL_STYLE, P_ALL_COLOUR,
    P_MARGIN_X, P_MARGIN_Y, P_PADDING_X, P_PADDING_Y, P_OFFSET_X, P_OFFSET_Y,
    P_BORDER, P_BORDER_TOP, P_BORDER_RIGHT, P_BORDER_BOTTOM, P_BORDER_LEFT,
    P_FONT, P_LIST, P_ALL_BACKGROUND, P_FLEX, P_FLEX_FLOW, P_GAP, P_DECORATION_ALL,
    P_PLACE_CONTENT, P_PLACE_ITEMS, P_PLACE_SELF, P_BACKGROUND_IMAGE,
    P_ALL_GRID, P_GRID_TEMPLATE, P_GRID_AREA, P_GRID_ROW, P_GRID_COLUMN, P_ALL_RADIUS,
    PROPERTY_COUNT,
};

static const struct {
    const char *name;
    int flags;
    const char *words; /* a word is known by its position here */
} properties[PROPERTY_COUNT] = {
    [P_FONT_SIZE] = { "font-size", AUTO_SIZE | IS_INHERITED,
                      "xx-small x-small small medium large x-large xx-large smaller larger" },
    [P_COLOUR] = { "color", TAKES_COLOUR | IS_INHERITED, "" },
    [P_FONT_FAMILY] = { "font-family", TAKES_TEXT | IS_INHERITED, "" },
    [P_FONT_WEIGHT] = { "font-weight", TAKES_NUMBER | IS_INHERITED, "normal bold bolder lighter" },
    [P_FONT_STYLE] = { "font-style", IS_INHERITED, "normal italic oblique" },
    [P_LINE_HEIGHT] = { "line-height", AUTO_SIZE | TAKES_NUMBER | IS_INHERITED, "normal" },
    [P_TEXT_ALIGN] = { "text-align", IS_INHERITED,
                       "left right center justify start end -webkit-center -webkit-right "
                       "-webkit-left" },
    [P_TEXT_INDENT] = { "text-indent", AUTO_SIZE | TAKES_NEGATIVE | IS_INHERITED, "" },
    [P_LETTER_SPACING] = { "letter-spacing", TAKES_LENGTH | TAKES_NEGATIVE | IS_INHERITED,
                           "normal" },
    [P_TEXT_TRANSFORM] = { "text-transform", IS_INHERITED, "none uppercase lowercase capitalize" },
    [P_WHITE_SPACE] = { "white-space", IS_INHERITED,
                        "normal nowrap pre pre-wrap pre-line break-spaces" },
    [P_OVERFLOW_WRAP] = { "overflow-wrap", IS_INHERITED, "normal break-word anywhere" },
    [P_WORD_BREAK] = { "word-break", IS_INHERITED, "normal break-word break-all keep-all" },
    [P_VISIBILITY] = { "visibility", IS_INHERITED, "visible hidden collapse" },
    [P_LIST_TYPE] = { "list-style-type", IS_INHERITED,
                      "none disc circle square decimal decimal-leading-zero lower-alpha "
                      "upper-alpha lower-latin upper-latin lower-roman upper-roman" },
    [P_LIST_POSITION] = { "list-style-position", IS_INHERITED, "outside inside" },
    [P_BORDER_COLLAPSE] = { "border-collapse", IS_INHERITED, "separate collapse" },
    [P_BORDER_SPACING] = { "border-spacing", TAKES_LENGTH | IS_INHERITED, "" },
    [P_CAPTION_SIDE] = { "caption-side", IS_INHERITED, "top bottom" },
    [P_DISPLAY] = { "display", 0,
                    "none inline block inline-block list-item table inline-table table-row-group "
                    "table-header-group table-footer-group table-row table-cell table-caption "
                    "table-column table-column-group flex inline-flex grid inline-grid contents "
                    "flow-root" },
    [P_POSITION] = { "position", 0, "static relative absolute fixed sticky" },
    [P_FLOAT] = { "float", 0, "none left right inline-start inline-end" },
    [P_CLEAR] = { "clear", 0, "none left right both inline-start inline-end" },
    [P_OVERFLOW] = { "overflow", 0, "visible hidden clip scroll auto" },
    [P_BOX_SIZING] = { "box-sizing", 0, "content-box border-box" },
    [P_VERTICAL_ALIGN] = { "vertical-align", AUTO_SIZE | TAKES_NEGATIVE,
                           "baseline top middle bottom sub super text-top text-bottom" },
    [P_DECORATION] = { "text-decoration-line", TAKES_TEXT, "" },
    [P_BACKGROUND] = { "background-color", TAKES_COLOUR, "" },
    [P_CONTENT] = { "content", TAKES_TEXT, "" },
    [P_Z_INDEX] = { "z-index", TAKES_NUMBER | TAKES_NEGATIVE, "auto" },
    [P_OPACITY] = { "opacity", TAKES_NUMBER, "" },
    [P_MASK] = { "mask", TAKES_TEXT, "" },
    [P_MASK_IMAGE] = { "mask-image", TAKES_TEXT, "" },
    [P_OLD_MASK] = { "-webkit-mask", TAKES_TEXT, "" },
    [P_OLD_MASK_IMAGE] = { "-webkit-mask-image", TAKES_TEXT, "" },
    [P_WIDTH] = { "width", AUTO_SIZE, "auto" },
    [P_HEIGHT] = { "height", AUTO_SIZE, "auto" },
    [P_MIN_WIDTH] = { "min-width", AUTO_SIZE, "auto" },
    [P_MIN_HEIGHT] = { "min-height", AUTO_SIZE, "auto" },
    [P_MAX_WIDTH] = { "max-width", AUTO_SIZE, "none" },
    [P_MAX_HEIGHT] = { "max-height", AUTO_SIZE, "none" },
    [P_MARGIN + SIDE_TOP] = { "margin-top", AUTO_SIZE | TAKES_NEGATIVE, "auto" },
    [P_MARGIN + SIDE_RIGHT] = { "margin-right", AUTO_SIZE | TAKES_NEGATIVE, "auto" },
    [P_MARGIN + SIDE_BOTTOM] = { "margin-bottom", AUTO_SIZE | TAKES_NEGATIVE, "auto" },
    [P_MARGIN + SIDE_LEFT] = { "margin-left", AUTO_SIZE | TAKES_NEGATIVE, "auto" },
    [P_PADDING + SIDE_TOP] = { "padding-top", AUTO_SIZE, "" },
    [P_PADDING + SIDE_RIGHT] = { "padding-right", AUTO_SIZE, "" },
    [P_PADDING + SIDE_BOTTOM] = { "padding-bottom", AUTO_SIZE, "" },
    [P_PADDING + SIDE_LEFT] = { "padding-left", AUTO_SIZE, "" },
    [P_OFFSET + SIDE_TOP] = { "top", AUTO_SIZE | TAKES_NEGATIVE, "auto" },
    [P_OFFSET + SIDE_RIGHT] = { "right", AUTO_SIZE | TAKES_NEGATIVE, "auto" },
    [P_OFFSET + SIDE_BOTTOM] = { "bottom", AUTO_SIZE | TAKES_NEGATIVE, "auto" },
    [P_OFFSET + SIDE_LEFT] = { "left", AUTO_SIZE | TAKES_NEGATIVE, "auto" },
    [P_BORDER_WIDTH + SIDE_TOP] = { "border-top-width", TAKES_LENGTH, WIDTHS },
    [P_BORDER_WIDTH + SIDE_RIGHT] = { "border-right-width", TAKES_LENGTH, WIDTHS },
    [P_BORDER_WIDTH + SIDE_BOTTOM] = { "border-bottom-width", TAKES_LENGTH, WIDTHS },
    [P_BORDER_WIDTH + SIDE_LEFT] = { "border-left-width", TAKES_LENGTH, WIDTHS },
    [P_BORDER_STYLE + SIDE_TOP] = { "border-top-style", 0, BREAKS },
    [P_BORDER_STYLE + SIDE_RIGHT] = { "border-right-style", 0, BREAKS },
    [P_BORDER_STYLE + SIDE_BOTTOM] = { "border-bottom-style", 0, BREAKS },
    [P_BORDER_STYLE + SIDE_LEFT] = { "border-left-style", 0, BREAKS },
    [P_BORDER_COLOUR + SIDE_TOP] = { "border-top-color", TAKES_COLOUR, "" },
    [P_BORDER_COLOUR + SIDE_RIGHT] = { "border-right-color", TAKES_COLOUR, "" },
    [P_BORDER_COLOUR + SIDE_BOTTOM] = { "border-bottom-color", TAKES_COLOUR, "" },
    [P_BORDER_COLOUR + SIDE_LEFT] = { "border-left-color", TAKES_COLOUR, "" },
    [P_FLEX_DIRECTION] = { "flex-direction", 0, "row row-reverse column column-reverse" },
    [P_FLEX_WRAP] = { "flex-wrap", 0, "nowrap wrap wrap-reverse" },
    [P_JUSTIFY] = { "justify-content", 0, ARRANGES },
    [P_ALIGN_ITEMS] = { "align-items", 0, ARRANGES },
    [P_ALIGN_SELF] = { "align-self", 0, ARRANGES },
    [P_ALIGN_CONTENT] = { "align-content", 0, ARRANGES },
    [P_FLEX_GROW] = { "flex-grow", TAKES_NUMBER, "" },
    [P_FLEX_SHRINK] = { "flex-shrink", TAKES_NUMBER, "" },
    [P_FLEX_BASIS] = { "flex-basis", AUTO_SIZE, "auto content" },
    [P_ORDER] = { "order", TAKES_NUMBER | TAKES_NEGATIVE, "" },
    [P_JUSTIFY_ITEMS] = { "justify-items", 0, ARRANGES },
    [P_JUSTIFY_SELF] = { "justify-self", 0, ARRANGES },
    [P_GRID + GRID_COLUMNS] = { "grid-template-columns", TAKES_TEXT, "" },
    [P_GRID + GRID_ROWS] = { "grid-template-rows", TAKES_TEXT, "" },
    [P_GRID + GRID_AREAS] = { "grid-template-areas", TAKES_TEXT, "" },
    [P_GRID + GRID_AUTO_COLUMNS] = { "grid-auto-columns", TAKES_TEXT, "" },
    [P_GRID + GRID_AUTO_ROWS] = { "grid-auto-rows", TAKES_TEXT, "" },
    [P_GRID + GRID_AUTO_FLOW] = { "grid-auto-flow", TAKES_TEXT, "" },
    [P_GRID + GRID_ROW_START] = { "grid-row-start", TAKES_TEXT, "" },
    [P_GRID + GRID_ROW_END] = { "grid-row-end", TAKES_TEXT, "" },
    [P_GRID + GRID_COLUMN_START] = { "grid-column-start", TAKES_TEXT, "" },
    [P_GRID + GRID_COLUMN_END] = { "grid-column-end", TAKES_TEXT, "" },
    [P_PICTURE] = { "-background-picture", TAKES_TEXT, "" }, /* only set by `background` */
    [P_VEIL] = { "-background-veil", TAKES_COLOUR, "" },
    [P_LAYERS] = { "-background-layers", TAKES_TEXT, "" }, /* only if there are gradients */
    [P_PICTURE_REPEAT] = { "background-repeat", 0,
                           "repeat no-repeat repeat-x repeat-y space round" },
    [P_PICTURE_POSITION] = { "background-position", TAKES_TEXT, "" },
    [P_PICTURE_SIZE] = { "background-size", TAKES_TEXT, "" },
    [P_OBJECT_FIT] = { "object-fit", 0, "fill contain cover none scale-down" },
    [P_OBJECT_POSITION] = { "object-position", TAKES_TEXT, "" },
    [P_ASPECT_RATIO] = { "aspect-ratio", TAKES_TEXT, "" },
    [P_BACKGROUND_CLIP] = { "background-clip", 0, "border-box padding-box content-box text" },
    [P_SHADOW] = { "box-shadow", TAKES_TEXT, "" },
    [P_FILL] = { "fill", TAKES_TEXT | IS_INHERITED, "" },
    [P_FILL_OPACITY] = { "fill-opacity", TAKES_TEXT | IS_INHERITED, "" },
    [P_FILL_RULE] = { "fill-rule", TAKES_TEXT | IS_INHERITED, "" },
    [P_CLIP_RULE] = { "clip-rule", TAKES_TEXT | IS_INHERITED, "" },
    [P_STROKE] = { "stroke", TAKES_TEXT | IS_INHERITED, "" },
    [P_STROKE_WIDTH] = { "stroke-width", TAKES_TEXT | IS_INHERITED, "" },
    [P_STROKE_CAP] = { "stroke-linecap", TAKES_TEXT | IS_INHERITED, "" },
    [P_STROKE_JOIN] = { "stroke-linejoin", TAKES_TEXT | IS_INHERITED, "" },
    [P_STROKE_MITER] = { "stroke-miterlimit", TAKES_TEXT | IS_INHERITED, "" },
    [P_STROKE_DASHES] = { "stroke-dasharray", TAKES_TEXT | IS_INHERITED, "" },
    [P_STROKE_OFFSET] = { "stroke-dashoffset", TAKES_TEXT | IS_INHERITED, "" },
    [P_STROKE_OPACITY] = { "stroke-opacity", TAKES_TEXT | IS_INHERITED, "" },
    [P_TEXT_ANCHOR] = { "text-anchor", TAKES_TEXT | IS_INHERITED, "" },
    [P_BASELINE] = { "dominant-baseline", TAKES_TEXT | IS_INHERITED, "" },
    [P_PAINT_ORDER] = { "paint-order", TAKES_TEXT | IS_INHERITED, "" },
    [P_MARKER] = { "marker", TAKES_TEXT | IS_INHERITED, "" },
    [P_MARKER_START] = { "marker-start", TAKES_TEXT | IS_INHERITED, "" },
    [P_MARKER_MIDDLE] = { "marker-mid", TAKES_TEXT | IS_INHERITED, "" },
    [P_MARKER_END] = { "marker-end", TAKES_TEXT | IS_INHERITED, "" },
    [P_STOP_COLOUR] = { "stop-color", TAKES_TEXT, "" },
    [P_STOP_OPACITY] = { "stop-opacity", TAKES_TEXT, "" },
    [P_FLOOD_COLOUR] = { "flood-color", TAKES_TEXT, "" },
    [P_FLOOD_OPACITY] = { "flood-opacity", TAKES_TEXT, "" },
    [P_CLIP_PATH] = { "clip-path", TAKES_TEXT, "" },
    [P_FILTER] = { "filter", TAKES_TEXT, "" },
    [P_BLEND] = { "mix-blend-mode", TAKES_TEXT, "" },
    [P_TRANSFORM] = { "transform", TAKES_TEXT, "" },
    [P_RADIUS + CORNER_TOP_LEFT] = { "border-top-left-radius", AUTO_SIZE, "" },
    [P_RADIUS + CORNER_TOP_RIGHT] = { "border-top-right-radius", AUTO_SIZE, "" },
    [P_RADIUS + CORNER_BOTTOM_RIGHT] = { "border-bottom-right-radius", AUTO_SIZE, "" },
    [P_RADIUS + CORNER_BOTTOM_LEFT] = { "border-bottom-left-radius", AUTO_SIZE, "" },
    [P_ROW_GAP] = { "row-gap", AUTO_SIZE, "normal" },
    [P_COLUMN_GAP] = { "column-gap", AUTO_SIZE, "normal" },

    [P_ALL_MARGIN] = { "margin", IS_SHORT, "" },
    [P_ALL_PADDING] = { "padding", IS_SHORT, "" },
    [P_ALL_OFFSET] = { "inset", IS_SHORT, "" },
    [P_ALL_WIDTH] = { "border-width", IS_SHORT, "" },
    [P_ALL_STYLE] = { "border-style", IS_SHORT, "" },
    [P_ALL_COLOUR] = { "border-color", IS_SHORT, "" },
    [P_MARGIN_X] = { "margin-inline", IS_SHORT, "" },
    [P_MARGIN_Y] = { "margin-block", IS_SHORT, "" },
    [P_PADDING_X] = { "padding-inline", IS_SHORT, "" },
    [P_PADDING_Y] = { "padding-block", IS_SHORT, "" },
    [P_OFFSET_X] = { "inset-inline", IS_SHORT, "" },
    [P_OFFSET_Y] = { "inset-block", IS_SHORT, "" },
    [P_BORDER] = { "border", IS_SHORT, "" },
    [P_BORDER_TOP] = { "border-top", IS_SHORT, "" },
    [P_BORDER_RIGHT] = { "border-right", IS_SHORT, "" },
    [P_BORDER_BOTTOM] = { "border-bottom", IS_SHORT, "" },
    [P_BORDER_LEFT] = { "border-left", IS_SHORT, "" },
    [P_FONT] = { "font", IS_SHORT, "" },
    [P_LIST] = { "list-style", IS_SHORT, "" },
    [P_ALL_BACKGROUND] = { "background", IS_SHORT, "" },
    [P_FLEX] = { "flex", IS_SHORT, "" },
    [P_FLEX_FLOW] = { "flex-flow", IS_SHORT, "" },
    [P_GAP] = { "gap", IS_SHORT, "" },
    [P_DECORATION_ALL] = { "text-decoration", IS_SHORT, "" },
    [P_PLACE_CONTENT] = { "place-content", IS_SHORT, "" },
    [P_PLACE_ITEMS] = { "place-items", IS_SHORT, "" },
    [P_PLACE_SELF] = { "place-self", IS_SHORT, "" },
    [P_ALL_GRID] = { "grid", IS_SHORT, "" },
    [P_GRID_TEMPLATE] = { "grid-template", IS_SHORT, "" },
    [P_GRID_AREA] = { "grid-area", IS_SHORT, "" },
    [P_GRID_ROW] = { "grid-row", IS_SHORT, "" },
    [P_GRID_COLUMN] = { "grid-column", IS_SHORT, "" },
    [P_BACKGROUND_IMAGE] = { "background-image", IS_SHORT, "" },
    [P_ALL_RADIUS] = { "border-radius", IS_SHORT, "" },
};

/* Other names. Text always goes from left to right here. */
static const struct {
    const char *name;
    int property;
} aliases[] = {
    { "word-wrap", P_OVERFLOW_WRAP },
    { "margin-inline-start", P_MARGIN + SIDE_LEFT },
    { "margin-inline-end", P_MARGIN + SIDE_RIGHT },
    { "margin-block-start", P_MARGIN + SIDE_TOP },
    { "margin-block-end", P_MARGIN + SIDE_BOTTOM },
    { "padding-inline-start", P_PADDING + SIDE_LEFT },
    { "padding-inline-end", P_PADDING + SIDE_RIGHT },
    { "padding-block-start", P_PADDING + SIDE_TOP },
    { "padding-block-end", P_PADDING + SIDE_BOTTOM },
    { "inset-inline-start", P_OFFSET + SIDE_LEFT },
    { "inset-inline-end", P_OFFSET + SIDE_RIGHT },
    { "inset-block-start", P_OFFSET + SIDE_TOP },
    { "inset-block-end", P_OFFSET + SIDE_BOTTOM },
    { "border-inline-start", P_BORDER_LEFT },
    { "border-inline-end", P_BORDER_RIGHT },
    { "border-block-start", P_BORDER_TOP },
    { "border-block-end", P_BORDER_BOTTOM },
    { "inline-size", P_WIDTH },
    { "block-size", P_HEIGHT },
    { "min-inline-size", P_MIN_WIDTH },
    { "max-inline-size", P_MAX_WIDTH },
    { "min-block-size", P_MIN_HEIGHT },
    { "max-block-size", P_MAX_HEIGHT },
    { "overflow-y", P_OVERFLOW },
    { "grid-gap", P_GAP },
    { "grid-row-gap", P_ROW_GAP },
    { "grid-column-gap", P_COLUMN_GAP },
    { "border-start-start-radius", P_RADIUS + CORNER_TOP_LEFT },
    { "border-start-end-radius", P_RADIUS + CORNER_TOP_RIGHT },
    { "border-end-end-radius", P_RADIUS + CORNER_BOTTOM_RIGHT },
    { "border-end-start-radius", P_RADIUS + CORNER_BOTTOM_LEFT },
    { "-webkit-border-radius", P_ALL_RADIUS },
    { "-moz-border-radius", P_ALL_RADIUS },
    { "-webkit-box-shadow", P_SHADOW },
    { "-moz-box-shadow", P_SHADOW },
    { "-webkit-background-clip", P_BACKGROUND_CLIP },
    { "-webkit-background-size", P_PICTURE_SIZE },
    { "-webkit-box-sizing", P_BOX_SIZING },
    { "-moz-box-sizing", P_BOX_SIZING },
};

int property_count(void)
{
    return P_SHORT;
}

int property_find(struct text name)
{
    for (int i = 0; i < PROPERTY_COUNT; i++) {
        if (text_is(name, properties[i].name))
            return i;
    }
    for (size_t i = 0; i < sizeof(aliases) / sizeof(aliases[0]); i++) {
        if (text_is(name, aliases[i].name))
            return aliases[i].property;
    }
    return -1;
}

const char *property_name(int property)
{
    return properties[property].name;
}

struct text property_word(int property, int index)
{
    struct text rest = { properties[property].words, strlen(properties[property].words) };
    while (index-- > 0)
        text_next(&rest, ' ');
    return text_next(&rest, ' ');
}

bool property_is_inherited(int property)
{
    return properties[property].flags & IS_INHERITED;
}

/* The position of a word in a list, or -1. */
static int find_word(const char *words, struct text word)
{
    struct text rest = { words, strlen(words) };
    for (int i = 0;; i++) {
        struct text other = text_next(&rest, ' ');
        if (other.length == 0)
            return -1;
        if (other.length != word.length)
            continue;
        size_t same = 0;
        while (same < word.length && to_lower(word.start[same]) == other.start[same])
            same++;
        if (same == word.length)
            return i;
    }
}

/* --- Colours --------------------------------------------------------------- */

static bool find_colour(struct text name, uint32_t *colour)
{
    if (colour_named(name.start, name.length, colour))
        return true;
    if (text_is(name, "transparent")) {
        *colour = COLOUR_NONE;
        return true;
    }
    if (text_is(name, "currentcolor")) {
        *colour = COLOUR_CURRENT;
        return true;
    }
    return false;
}

/* The digits after a #. */
static bool parse_hex_colour(struct text text, uint32_t *colour)
{
    uint32_t digits = 0;
    if (text.length != 3 && text.length != 4 && text.length != 6 && text.length != 8)
        return false;
    for (size_t i = 0; i < text.length; i++) {
        int digit = hex_value(text.start[i]);
        if (digit < 0)
            return false;
        digits = digits << 4 | (uint32_t)digit;
        if (text.length < 6) /* each digit stands for two */
            digits = digits << 4 | (uint32_t)digit;
    }
    if (text.length == 4 || text.length == 8)
        *colour = digits >> 8 | digits << 24;
    else
        *colour = 0xFF000000 | digits;
    return true;
}

bool parse_colour(struct text text, uint32_t *colour)
{
    text = text_trim(text);
    if (find_colour(text, colour))
        return *colour != COLOUR_CURRENT;
    if (text.length > 0 && text.start[0] == '#')
        text.start++, text.length--;
    return parse_hex_colour(text, colour);
}

uint32_t blend(uint32_t above, uint32_t below)
{
    uint32_t opacity = above >> 24, result = 0xFF000000;
    for (int shift = 0; shift < 24; shift += 8)
        result |= ((above >> shift & 0xFF) * opacity + (below >> shift & 0xFF) * (255 - opacity) +
                   127) / 255 << shift;
    return result;
}

static int limit(int number, int least, int most)
{
    return number < least ? least : number > most ? most : number;
}

static uint32_t make_colour(int red, int green, int blue, int opacity)
{
    return (uint32_t)limit(opacity, 0, 255) << 24 | (uint32_t)limit(red, 0, 255) << 16 |
           (uint32_t)limit(green, 0, 255) << 8 | (uint32_t)limit(blue, 0, 255);
}

/* The hue is in degrees, the others are parts of FIXED_ONE. This gives one of the three colours,
 * for which the hue is shifted. */
static int hsl_part(int hue, int saturation, int lightness)
{
    hue = (hue % 360 + 360) % 360;
    int most = saturation * (lightness < FIXED_ONE / 2 ? lightness : FIXED_ONE - lightness) /
               FIXED_ONE;
    int high = lightness + most, low = lightness - most, part;
    if (hue < 60)
        part = low + (high - low) * hue / 60;
    else if (hue < 180)
        part = high;
    else if (hue < 240)
        part = low + (high - low) * (240 - hue) / 60;
    else
        part = low;
    return (part * 255 + FIXED_ONE / 2) / FIXED_ONE;
}

struct rgb {
    double r, g, b;
};

static struct rgb linear_rgb(struct oklab lab)
{
    double l = lab.lightness + 0.3963377774 * lab.a + 0.2158037573 * lab.b;
    double m = lab.lightness - 0.1055613458 * lab.a - 0.0638541728 * lab.b;
    double s = lab.lightness - 0.0894841775 * lab.a - 1.2914855480 * lab.b;
    l = l * l * l;
    m = m * m * m;
    s = s * s * s;
    return (struct rgb){ +4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s,
                         -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s,
                         -0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s };
}

static double cube_root(double component)
{
    return component == 0 ? 0 : pow(component, 1.0 / 3);
}

static struct oklab linear_to_oklab(struct rgb rgb)
{
    double l = cube_root(0.4122214708 * rgb.r + 0.5363325363 * rgb.g + 0.0514459929 * rgb.b);
    double m = cube_root(0.2119034982 * rgb.r + 0.6806995451 * rgb.g + 0.1073969566 * rgb.b);
    double s = cube_root(0.0883024619 * rgb.r + 0.2817188376 * rgb.g + 0.6299787005 * rgb.b);
    return (struct oklab){ +0.2104542553 * l + 0.7936177850 * m - 0.0040720468 * s,
                          +1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s,
                          +0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s };
}

static double linear_component(uint32_t byte)
{
    double value = (byte & 255) / 255.0;
    return value <= 0.04045 ? value / 12.92 : pow((value + 0.055) / 1.055, 2.4);
}

struct oklab srgb_to_oklab(uint32_t colour)
{
    return linear_to_oklab((struct rgb){ linear_component(colour >> 16),
                                        linear_component(colour >> 8), linear_component(colour) });
}

static double clamp_component(double value)
{
    return value < 0 ? 0 : value > 1 ? 1 : value;
}

static int srgb_byte(double value)
{
    double encoded = value <= 0.0031308 ? 12.92 * value : 1.055 * pow(value, 1.0 / 2.4) - 0.055;
    return (int)(encoded * 255 + 0.5);
}

static bool in_srgb(struct rgb colour)
{
    return colour.r >= 0 && colour.r <= 1 && colour.g >= 0 && colour.g <= 1 &&
           colour.b >= 0 && colour.b <= 1;
}

static struct rgb clip_rgb(struct rgb colour)
{
    return (struct rgb){ clamp_component(colour.r), clamp_component(colour.g),
                         clamp_component(colour.b) };
}

static double clipping_error(struct oklab lab, struct rgb clipped)
{
    struct oklab mapped = linear_to_oklab(clipped);
    double l = lab.lightness - mapped.lightness, a = lab.a - mapped.a, b = lab.b - mapped.b;
    return sqrt(l * l + a * a + b * b);
}

/* CSS Color 4 binary search with local MINDE: reduce chroma while holding lightness and hue. */
static struct rgb map_to_srgb(struct oklab lab)
{
    if (lab.lightness <= 0)
        return (struct rgb){ 0, 0, 0 };
    if (lab.lightness >= 1)
        return (struct rgb){ 1, 1, 1 };
    struct rgb rgb = linear_rgb(lab);
    if (in_srgb(rgb))
        return rgb;
    struct rgb clipped = clip_rgb(rgb);
    const double jnd = 0.02, epsilon = 0.0001;
    if (clipping_error(lab, clipped) < jnd)
        return clipped;
    double chroma = sqrt((double)lab.a * lab.a + (double)lab.b * lab.b);
    double low = 0, high = chroma;
    bool low_in_gamut = true;
    while (high - low > epsilon) {
        double middle = (low + high) / 2, scale = middle / chroma;
        struct oklab candidate = { lab.lightness, lab.a * scale, lab.b * scale };
        rgb = linear_rgb(candidate);
        if (low_in_gamut && in_srgb(rgb)) {
            low = middle;
            continue;
        }
        clipped = clip_rgb(rgb);
        double error = clipping_error(candidate, clipped);
        if (error >= jnd) {
            high = middle;
        } else {
            if (jnd - error < epsilon)
                break;
            low_in_gamut = false;
            low = middle;
        }
    }
    return clipped;
}

uint32_t oklab_to_srgb(struct oklab lab, double alpha)
{
    struct rgb rgb = map_to_srgb(lab);
    return make_colour(srgb_byte(rgb.r), srgb_byte(rgb.g), srgb_byte(rgb.b),
                       (int)(clamp_component(alpha) * 255 + 0.5));
}

static struct token colour_component(struct scanner *scanner)
{
    struct token token;
    do {
        token = css_next(scanner);
    } while (token.type == TOKEN_SPACE);
    if (token.type == TOKEN_NAME && text_is(token.text, "none"))
        token.type = TOKEN_NUMBER;
    return token;
}

static bool parse_oklab(struct text text, struct arena *arena, bool is_lch, struct value *value)
{
    struct scanner scanner = { text.start, text.start + text.length, arena };
    double components[4] = { 0, 0, 0, 1 };
    for (int i = 0; i < 4; i++) {
        struct token token = colour_component(&scanner);
        if (i == 3) {
            if (token.type == TOKEN_END)
                break;
            if (token.type != TOKEN_OTHER || token.c != '/')
                return false;
            token = colour_component(&scanner);
        }
        double number = token.decimal;
        if (is_lch && i == 2) {
            if (token.type == TOKEN_DIMENSION) {
                if (text_is(token.text, "turn"))
                    number *= 360;
                else if (text_is(token.text, "rad"))
                    number *= 180 / M_PI;
                else if (text_is(token.text, "grad"))
                    number *= 0.9;
                else if (!text_is(token.text, "deg"))
                    return false;
            } else if (token.type != TOKEN_NUMBER) {
                return false;
            }
        } else if (token.type == TOKEN_PERCENT) {
            number *= i == 0 || i == 3 ? 0.01 : 0.004;
        } else if (token.type != TOKEN_NUMBER) {
            return false;
        }
        components[i] = number;
    }
    if (colour_component(&scanner).type != TOKEN_END)
        return false;
    double a = components[1], b = components[2];
    if (is_lch) {
        double hue = fmod(b, 360) * M_PI / 180;
        double chroma = fmax(a, 0);
        a = chroma * cos(hue);
        b = chroma * sin(hue);
    }
    value->lab = (struct oklab){ clamp_component(components[0]), a, b };
    value->colour = oklab_to_srgb(value->lab, components[3]);
    value->is_oklab = true;
    return true;
}

/* Other colour spaces without conversion are still approximated by their lightness. */
static bool parse_colour_function(struct text name, struct text inside, struct arena *arena,
                                  uint32_t *colour)
{
    bool is_rgb = text_is(name, "rgb") || text_is(name, "rgba");
    bool is_hsl = text_is(name, "hsl") || text_is(name, "hsla");
    bool is_other = text_is(name, "lch") || text_is(name, "lab") ||
                    text_is(name, "hwb") || text_is(name, "color");
    if (!is_rgb && !is_hsl && !is_other)
        return false;
    struct { fixed number; bool is_percent; } parts[4] = { { 0, false }, { 0, false },
                                                           { 0, false }, { FIXED_ONE, false } };
    int count = 0;
    struct scanner scanner = { inside.start, inside.start + inside.length, arena };
    for (;;) {
        struct token token = css_next(&scanner);
        if (token.type == TOKEN_END)
            break;
        if (token.type == TOKEN_SPACE ||
            (token.type == TOKEN_OTHER && (token.c == ',' || token.c == '/')))
            continue;
        if (count == 4)
            return false;
        if (token.type == TOKEN_FUNCTION) { /* something to calculate, which is rare here */
            css_skip_block(&scanner);
            count++;
            continue;
        }
        if (token.type == TOKEN_NAME && is_other && count == 0 && !text_is(token.text, "none"))
            continue; /* the name of a colour space */
        if (token.type != TOKEN_NUMBER && token.type != TOKEN_PERCENT &&
            token.type != TOKEN_DIMENSION && token.type != TOKEN_NAME)
            return false;
        parts[count].number = limit(token.number, -FIXED_ONE * 1000, FIXED_ONE * 1000);
        parts[count++].is_percent = token.type == TOKEN_PERCENT;
    }
    if (count < 3)
        return false;
    int opacity = parts[3].is_percent ? parts[3].number / 100 * 255 / FIXED_ONE
                                      : (parts[3].number * 255 + FIXED_ONE / 2) / FIXED_ONE;
    if (is_rgb) {
        int values[3];
        for (int i = 0; i < 3; i++)
            values[i] = ((parts[i].is_percent ? parts[i].number / 20 * 51 : parts[i].number) +
                         FIXED_ONE / 2) / FIXED_ONE;
        *colour = make_colour(values[0], values[1], values[2], opacity);
    } else if (is_hsl) {
        int hue = parts[0].number / FIXED_ONE;
        int saturation = limit(parts[1].number / 100, 0, FIXED_ONE);
        int lightness = limit(parts[2].number / 100, 0, FIXED_ONE);
        *colour = make_colour(hsl_part(hue + 120, saturation, lightness),
                              hsl_part(hue, saturation, lightness),
                              hsl_part(hue - 120, saturation, lightness), opacity);
    } else {
        int grey = parts[0].number / 100 * 255 / FIXED_ONE;
        *colour = make_colour(grey, grey, grey, opacity);
    }
    return true;
}

/* --- Reading values --------------------------------------------------------- */

static const struct {
    const char *name;
    enum unit unit;
    fixed factor; /* how many of that unit it is */
} units[] = {
    { "px", UNIT_PX, FIXED_ONE },   { "em", UNIT_EM, FIXED_ONE },
    { "rem", UNIT_REM, FIXED_ONE }, { "ex", UNIT_EX, FIXED_ONE },
    { "ch", UNIT_CH, FIXED_ONE },   { "vw", UNIT_VW, FIXED_ONE },
    { "vh", UNIT_VH, FIXED_ONE },   { "vmin", UNIT_VMIN, FIXED_ONE },
    { "vmax", UNIT_VMAX, FIXED_ONE }, { "pt", UNIT_PX, FIXED_ONE * 4 / 3 },
    { "pc", UNIT_PX, FIXED_ONE * 16 }, { "in", UNIT_PX, FIXED_ONE * 96 },
    { "cm", UNIT_PX, 38700 },       { "mm", UNIT_PX, 3870 },
    { "q", UNIT_PX, 968 },          { "dvh", UNIT_VH, FIXED_ONE },
    { "svh", UNIT_VH, FIXED_ONE },  { "lvh", UNIT_VH, FIXED_ONE },
    { "dvw", UNIT_VW, FIXED_ONE },  { "svw", UNIT_VW, FIXED_ONE },
    { "lvw", UNIT_VW, FIXED_ONE },  { "lh", UNIT_EM, FIXED_ONE * 5 / 4 },
};

static bool find_unit(struct text name, fixed number, struct value *value)
{
    for (size_t i = 0; i < sizeof(units) / sizeof(units[0]); i++) {
        if (!text_is(name, units[i].name))
            continue;
        int64_t result = (int64_t)number * units[i].factor / FIXED_ONE;
        value->kind = VALUE_LENGTH;
        value->unit = units[i].unit;
        value->number = result > RANGE ? RANGE : result < -RANGE ? -RANGE : (int)result;
        return true;
    }
    return false;
}

static bool is_math(struct text name)
{
    return text_is(name, "calc") || text_is(name, "min") || text_is(name, "max") ||
           text_is(name, "clamp") || text_is(name, "-webkit-calc");
}

/* Read the next part of a value, such as "2px" in "2px solid red". Returns false if there is
 * nothing more, or it cannot be a part of any value here. In that case, `is_valid` is false. */
static bool next_part(struct scanner *scanner, struct value *value, bool *is_valid)
{
    struct token token;
    do {
        token = css_next(scanner);
    } while (token.type == TOKEN_SPACE);
    *is_valid = true;
    *value = (struct value){ .kind = VALUE_TEXT, .text = token.text };
    switch (token.type) {
    case TOKEN_END:
        return false;
    case TOKEN_NAME:
    case TOKEN_STRING:
    case TOKEN_URL:
        return true;
    case TOKEN_NUMBER:
        value->kind = VALUE_NUMBER;
        value->number = token.number;
        return true;
    case TOKEN_PERCENT:
        value->kind = VALUE_LENGTH;
        value->unit = UNIT_PERCENT;
        value->number = token.number;
        return true;
    case TOKEN_DIMENSION:
        *is_valid = find_unit(token.text, token.number, value);
        return *is_valid;
    case TOKEN_HASH:
        value->kind = VALUE_COLOUR;
        *is_valid = parse_hex_colour(token.text, &value->colour);
        return *is_valid;
    case TOKEN_FUNCTION: {
        struct text name = token.text, inside = css_skip_block(scanner);
        if (is_math(name)) {
            value->kind = VALUE_MATH;
            value->text = (struct text){ token.start, (size_t)(scanner->at - token.start) };
        } else if (text_is(name, "oklab") || text_is(name, "oklch")) {
            value->kind = VALUE_COLOUR;
            *is_valid = parse_oklab(inside, scanner->arena, text_is(name, "oklch"), value);
            return *is_valid;
        } else if (parse_colour_function(name, inside, scanner->arena, &value->colour)) {
            value->kind = VALUE_COLOUR;
        } else if (text_is(name, "light-dark") && !text_contains(inside, "light-dark")) {
            struct scanner first = { inside.start, inside.start + inside.length, scanner->arena };
            return next_part(&first, value, is_valid); /* pages are always light here */
        } else {
            value->text = (struct text){ token.start, (size_t)(scanner->at - token.start) };
        }
        return true;
    }
    case TOKEN_OTHER:
        if (token.c == '/' || token.c == ',') {
            value->text = (struct text){ token.start, 1 };
            return true;
        }
        break;
    default:
        break;
    }
    *is_valid = false;
    return false;
}

/* Find out whether a property can have this value, and bring it into the right form for it. */
static bool fit_value(int property, struct value *value)
{
    int flags = properties[property].flags;
    switch (value->kind) {
    case VALUE_TEXT: {
        int word = find_word(properties[property].words, value->text);
        if (word >= 0) {
            value->kind = VALUE_WORD;
            value->number = word;
            return true;
        }
        if (flags & TAKES_COLOUR && find_colour(value->text, &value->colour)) {
            value->kind = VALUE_COLOUR;
            return true;
        }
        /* These depend on the content, which is close to `auto` or `none`, the first words. */
        if (flags & TAKES_PERCENT && (strncmp(properties[property].words, "auto", 4) == 0 ||
                                      strncmp(properties[property].words, "none", 4) == 0) &&
            find_word("fit-content max-content min-content -moz-fit-content -webkit-fit-content "
                      "stretch -webkit-fill-available", value->text) >= 0) {
            value->kind = VALUE_WORD;
            value->number = 0;
            return true;
        }
        return false;
    }
    case VALUE_NUMBER:
        if (value->number < 0 && !(flags & TAKES_NEGATIVE))
            return false;
        if (flags & TAKES_NUMBER)
            return true;
        if (value->number != 0 || !(flags & TAKES_LENGTH))
            return false;
        value->kind = VALUE_LENGTH; /* only 0 can do without a unit */
        value->unit = UNIT_PX;
        return true;
    case VALUE_LENGTH:
        return flags & (value->unit == UNIT_PERCENT ? TAKES_PERCENT : TAKES_LENGTH) &&
               (value->number >= 0 || flags & TAKES_NEGATIVE);
    case VALUE_MATH:
        return flags & (TAKES_LENGTH | TAKES_NUMBER);
    case VALUE_COLOUR:
        return flags & TAKES_COLOUR;
    default:
        return true;
    }
}

bool value_next(struct scanner *scanner, struct value *value)
{
    bool is_valid;
    if (!next_part(scanner, value, &is_valid))
        return false;
    if (value->kind == VALUE_TEXT && find_colour(value->text, &value->colour))
        value->kind = VALUE_COLOUR;
    return true;
}

static void add(struct declarations *list, int property, struct value value)
{
    struct declaration *declaration = arena_get(list->arena, sizeof(*declaration));
    declaration->property = property;
    declaration->is_important = list->is_important;
    declaration->base = list->base;
    declaration->value = value;
    *list->end = declaration;
    list->end = &declaration->next;
}

static void add_initial(struct declarations *list, int property)
{
    add(list, property, (struct value){ .kind = VALUE_INITIAL });
}

#define MAX_PARTS 24

/* Up to four values, for the sides from the top on clockwise. */
static bool parse_sides(struct declarations *list, int first, struct value parts[], int count)
{
    static const uint8_t sources[4][SIDES] = {
        { 0, 0, 0, 0 }, { 0, 1, 0, 1 }, { 0, 1, 2, 1 }, { 0, 1, 2, 3 },
    };
    if (count < 1 || count > 4)
        return false;
    for (int i = 0; i < count; i++) {
        if (!fit_value(first, &parts[i]))
            return false;
    }
    for (int side = 0; side < SIDES; side++)
        add(list, first + side, parts[sources[count - 1][side]]);
    return true;
}

/* One or two values for two properties. */
static bool parse_two(struct declarations *list, int first, int second, struct value parts[],
                      int count)
{
    struct value other = parts[count - 1];
    if (count < 1 || count > 2 || !fit_value(first, &parts[0]) || !fit_value(second, &other))
        return false;
    add(list, first, parts[0]);
    add(list, second, other);
    return true;
}

/* Values in any order, each for the first property that can have it. The other properties get back
 * to what they are at first. */
static bool parse_any(struct declarations *list, const int targets[], int target_count,
                      struct value parts[], int count)
{
    struct value found[8];
    bool has[8] = { false };
    for (int i = 0; i < count; i++) {
        int target = 0;
        for (; target < target_count; target++) {
            found[target] = has[target] ? found[target] : parts[i];
            if (!has[target] && fit_value(targets[target], &found[target]))
                break;
        }
        if (target == target_count)
            return false;
        has[target] = true;
    }
    for (int i = 0; i < target_count; i++) {
        if (has[i])
            add(list, targets[i], found[i]);
        else
            add_initial(list, targets[i]);
    }
    return true;
}

static bool parse_border(struct declarations *list, int first, int last, struct value parts[],
                         int count)
{
    for (int side = first; side <= last; side++) {
        const int targets[] = { P_BORDER_STYLE + side, P_BORDER_WIDTH + side,
                                P_BORDER_COLOUR + side };
        struct value copy[3];
        if (count > 3)
            return false;
        memcpy(copy, parts, (size_t)count * sizeof(copy[0]));
        if (!parse_any(list, targets, 3, copy, count))
            return false;
    }
    return true;
}

static bool is_text(const struct value *value, const char *text)
{
    return value->kind == VALUE_TEXT && text_is(value->text, text);
}

/* Such as "italic bold 12px/1.5 Arial, sans-serif". */
static bool parse_font(struct declarations *list, struct text text)
{
    static const int before[] = { P_FONT_STYLE, P_FONT_WEIGHT };
    struct scanner scanner = { text.start, text.start + text.length, list->arena };
    struct value value, found[2];
    bool has[2] = { false }, is_valid;
    for (;;) {
        if (!next_part(&scanner, &value, &is_valid))
            return false; /* or the name of a font of the system, such as "menu" */
        if (is_text(&value, "normal") || is_text(&value, "small-caps"))
            continue;
        int i = 0;
        for (; i < 2; i++) {
            struct value fitting = value;
            if (has[i] || !fit_value(before[i], &fitting))
                continue;
            found[i] = fitting;
            break;
        }
        if (i == 2)
            break;
        has[i] = true;
    }
    if (!fit_value(P_FONT_SIZE, &value))
        return false;
    struct value height = { .kind = VALUE_INITIAL }, slash;
    struct scanner after = scanner;
    if (next_part(&after, &slash, &is_valid) && is_text(&slash, "/")) {
        if (!next_part(&after, &height, &is_valid) || !fit_value(P_LINE_HEIGHT, &height))
            return false;
        scanner = after;
    }
    struct text family = text_trim((struct text){ scanner.at, (size_t)(scanner.end - scanner.at) });
    if (family.length == 0)
        return false;
    for (int i = 0; i < 2; i++) {
        if (has[i])
            add(list, before[i], found[i]);
        else
            add_initial(list, before[i]);
    }
    add(list, P_FONT_SIZE, value);
    add(list, P_LINE_HEIGHT, height);
    add(list, P_FONT_FAMILY, (struct value){ .kind = VALUE_TEXT, .text = family });
    return true;
}

/* The first colour that can be seen in a function such as linear-gradient(). It is what the text on
 * it is assumed to be on. */
static bool find_gradient_colour(struct arena *arena, struct text text, uint32_t *colour)
{
    if (!text_contains(text, "gradient("))
        return false;
    while (text.length > 0 && text.start[0] != '(')
        text.start++, text.length--;
    struct scanner scanner = { text.start + 1, text.start + text.length, arena };
    while (scanner.at < scanner.end) {
        struct value value;
        bool is_valid;
        next_part(&scanner, &value, &is_valid);
        if (fit_value(P_BACKGROUND, &value) && value.kind == VALUE_COLOUR) {
            *colour = value.colour;
            if (*colour >> 24 > 0)
                return true;
        }
    }
    return false;
}

/* --- Pictures in the background --- */

/* The address in url(...), or an empty text. */
static struct text find_url(struct arena *arena, struct text text)
{
    struct scanner scanner = { text.start, text.start + text.length, arena };
    struct token token = css_next(&scanner);
    if (token.type == TOKEN_URL)
        return token.text;
    if (token.type == TOKEN_FUNCTION && text_is(token.text, "url")) {
        struct text inside = css_skip_block(&scanner);
        scanner = (struct scanner){ inside.start, inside.start + inside.length, arena };
        do {
            token = css_next(&scanner);
        } while (token.type == TOKEN_SPACE);
        if (token.type == TOKEN_STRING)
            return token.text;
    }
    return (struct text){ 0 };
}

static void add_picture(struct declarations *list, struct text url)
{
    char *whole = arena_copy(list->arena, url.start, url.length);
    char address[URL_SIZE];
    if (strncmp(whole, "data:", 5) != 0) {
        if (!list->base || !url_resolve(list->base, whole, address))
            return;
        whole = arena_copy(list->arena, address, strlen(address));
    }
    add(list, P_PICTURE, (struct value){ .kind = VALUE_TEXT, .text = { whole, strlen(whole) } });
}

static bool is_position(const struct value *value)
{
    return value->kind == VALUE_LENGTH || value->kind == VALUE_MATH ||
           (value->kind == VALUE_NUMBER && value->number == 0) ||
           (value->kind == VALUE_TEXT &&
            find_word("left right top bottom center", value->text) >= 0);
}

/* `background` and `background-image`. There can be several layers above each other. Of the pictures
 * we show just one, but all gradients, for which the whole text is kept. */
static bool parse_background(struct declarations *list, struct text text, bool is_only_image)
{
    struct value colour = { .kind = VALUE_INITIAL }, repeat = colour, veil = colour, value;
    struct text url = { 0 }, position = { 0 }, size = { 0 };
    bool has_colour = false, has_picture = false, after_slash = false, is_valid;
    struct scanner scanner = { text.start, text.start + text.length, list->arena };
    for (;;) {
        while (scanner.at < scanner.end && is_blank(*scanner.at))
            scanner.at++;
        const char *start = scanner.at;
        if (!next_part(&scanner, &value, &is_valid))
            break;
        struct text part = { start, (size_t)(scanner.at - start) };
        struct value fitting = value;
        if (is_text(&value, ",")) {
            has_picture = url.length > 0;
            after_slash = false;
        } else if (is_text(&value, "/")) {
            after_slash = true;
        } else if (value.kind == VALUE_TEXT &&
                   find_gradient_colour(list->arena, value.text, &value.colour)) {
            value.kind = VALUE_COLOUR;
            if (veil.kind == VALUE_INITIAL)
                veil = value;
        } else if (!has_picture && find_url(list->arena, part).length > 0) {
            url = find_url(list->arena, part);
        } else if (!is_only_image && fit_value(P_BACKGROUND, &fitting) &&
                   fitting.kind == VALUE_COLOUR) {
            if (!has_colour || fitting.colour >> 24 > 0)
                colour = fitting;
            has_colour = true;
        } else if (!has_picture && !is_only_image && fit_value(P_PICTURE_REPEAT, &fitting)) {
            repeat = fitting;
        } else if (!has_picture && !is_only_image &&
                   (is_position(&value) || (after_slash && value.kind == VALUE_TEXT &&
                                            find_word("auto cover contain", value.text) >= 0))) {
            struct text *target = after_slash ? &size : &position;
            if (!target->start)
                target->start = start;
            target->length = (size_t)(scanner.at - target->start);
        }
    }
    if (!is_valid)
        return false;
    if (has_colour || !is_only_image)
        add(list, P_BACKGROUND, colour);
    add_initial(list, P_PICTURE);
    if (url.length > 0)
        add_picture(list, url);
    add(list, P_VEIL, veil);
    if (veil.kind == VALUE_COLOUR)
        add(list, P_LAYERS, (struct value){ .kind = VALUE_TEXT, .text = text });
    else
        add_initial(list, P_LAYERS);
    if (is_only_image)
        return true;
    add_initial(list, P_BACKGROUND_CLIP);
    add(list, P_PICTURE_REPEAT, repeat);
    if (position.length > 0)
        add(list, P_PICTURE_POSITION, (struct value){ .kind = VALUE_TEXT, .text = position });
    else
        add_initial(list, P_PICTURE_POSITION);
    if (size.length > 0)
        add(list, P_PICTURE_SIZE, (struct value){ .kind = VALUE_TEXT, .text = size });
    else
        add_initial(list, P_PICTURE_SIZE);
    return true;
}

/* --- Grids --- */

/* Split a text at the slashes that are not in brackets. Returns how many parts there are. */
static int split_slashes(struct arena *arena, struct text text, struct text parts[], int most)
{
    struct scanner scanner = { text.start, text.start + text.length, arena };
    int count = 0;
    const char *start = text.start;
    for (;;) {
        struct token token = css_next(&scanner);
        if (token.type == TOKEN_FUNCTION || (token.type == TOKEN_OTHER && token.c == '['))
            css_skip_block(&scanner);
        bool is_slash = token.type == TOKEN_OTHER && token.c == '/';
        if (!is_slash && token.type != TOKEN_END)
            continue;
        if (count == most)
            return most + 1;
        const char *end = is_slash ? scanner.at - 1 : scanner.end;
        parts[count++] = text_trim((struct text){ start, (size_t)(end - start) });
        if (!is_slash)
            return count;
        start = scanner.at;
    }
}

static void add_text(struct declarations *list, int property, struct text text)
{
    if (text.length > 0 && !text_is(text, "none"))
        add(list, property, (struct value){ .kind = VALUE_TEXT, .text = text });
    else
        add_initial(list, property);
}

/* Such as "2 / span 3" for grid-row. If it is a name, that is also for the other end. */
static bool parse_grid_lines(struct declarations *list, int property, struct text text)
{
    struct text parts[4], empty = { "", 0 };
    int most = property == P_GRID_AREA ? 4 : 2;
    int count = split_slashes(list->arena, text, parts, most);
    if (count > most || parts[0].length == 0)
        return false;
    for (int i = count; i < most; i++) {
        struct text other = parts[i < 2 ? 0 : i - 2];
        bool is_name = other.length > 0 && !text_is(other, "auto") && !is_digit(other.start[0]) &&
                       other.start[0] != '-' && other.start[0] != '+';
        for (size_t c = 0; c < other.length; c++)
            is_name &= !is_blank(other.start[c]);
        parts[i] = is_name ? other : empty;
    }
    if (property == P_GRID_AREA) {
        static const uint8_t order[] = { GRID_ROW_START, GRID_COLUMN_START, GRID_ROW_END,
                                         GRID_COLUMN_END };
        for (int i = 0; i < 4; i++)
            add_text(list, P_GRID + order[i], parts[i]);
        return true;
    }
    int first = property == P_GRID_ROW ? P_GRID_ROW_START : P_GRID_COLUMN_START;
    add_text(list, first, parts[0]);
    add_text(list, first + 1, parts[1]);
    return true;
}

/* The form of grid-template with the names of the areas and the heights of their rows, such as:
 * "head head" 40px "menu main" auto. */
static bool parse_grid_picture(struct declarations *list, struct text text)
{
    char *areas = arena_get(list->arena, text.length + 1);
    char *rows = arena_get(list->arena, 8 * text.length + 1); /* "auto " for each string */
    size_t areas_length = 0, rows_length = 0;
    bool needs_size = false;
    struct scanner scanner = { text.start, text.start + text.length, list->arena };
    for (;;) {
        struct token token = css_next(&scanner);
        if (token.type == TOKEN_SPACE)
            continue;
        bool is_name = token.type == TOKEN_OTHER && token.c == '[';
        if (token.type == TOKEN_FUNCTION || is_name)
            css_skip_block(&scanner);
        if (needs_size && (token.type == TOKEN_STRING || token.type == TOKEN_END || is_name)) {
            memcpy(rows + rows_length, "auto ", 5);
            rows_length += 5;
            needs_size = false;
        }
        if (token.type == TOKEN_END)
            break;
        size_t length = (size_t)(scanner.at - token.start);
        if (token.type == TOKEN_STRING) {
            memcpy(areas + areas_length, token.start, length);
            areas_length += length;
            needs_size = true;
            continue;
        }
        memcpy(rows + rows_length, token.start, length);
        rows_length += length;
        rows[rows_length++] = ' ';
        needs_size &= is_name;
    }
    add_text(list, P_GRID + GRID_AREAS, (struct text){ areas, areas_length });
    add_text(list, P_GRID + GRID_ROWS, (struct text){ rows, rows_length });
    return areas_length > 0;
}

/* `grid` and `grid-template`. */
static bool parse_grid(struct declarations *list, int property, struct text text)
{
    static const char flow[] = "auto-flow";
    struct text parts[2];
    int count = split_slashes(list->arena, text, parts, 2);
    if (count > 2 || text.length == 0 || (count == 1 && !text_contains(text, "\"") &&
                                          !text_contains(text, "'") && !text_is(text, "none")))
        return false;
    if (count == 1)
        parts[1] = (struct text){ "", 0 };
    if (property == P_ALL_GRID) {
        add_initial(list, P_GRID + GRID_AUTO_COLUMNS);
        add_initial(list, P_GRID + GRID_AUTO_ROWS);
        add_initial(list, P_GRID + GRID_AUTO_FLOW);
    }
    for (int i = 0; i < 2 && property == P_ALL_GRID; i++) { /* the rows come first */
        if (!text_contains(parts[i], flow))
            continue;
        struct text rest = parts[i], word;
        bool is_dense = false;
        const char *start = rest.start;
        while ((word = text_next(&rest, ' ')).length > 0 &&
               (text_is(word, flow) || text_is(word, "dense"))) {
            is_dense |= text_is(word, "dense");
            start = word.start + word.length;
        }
        const char *end = parts[i].start + parts[i].length;
        static const struct text flows[2][2] = {
            { { "row", 3 }, { "row dense", 9 } }, { { "column", 6 }, { "column dense", 12 } },
        };
        add_text(list, P_GRID + GRID_AUTO_FLOW, flows[i][is_dense]);
        add_text(list, P_GRID + (i ? GRID_AUTO_COLUMNS : GRID_AUTO_ROWS),
                 text_trim((struct text){ start, (size_t)(end - start) }));
        parts[i] = (struct text){ "", 0 };
    }
    add_text(list, P_GRID + GRID_COLUMNS, parts[1]);
    if (text_contains(parts[0], "\"") || text_contains(parts[0], "'"))
        return parse_grid_picture(list, parts[0]);
    add_initial(list, P_GRID + GRID_AREAS);
    add_text(list, P_GRID + GRID_ROWS, parts[0]);
    return true;
}

static bool parse_flex(struct declarations *list, struct value parts[], int count)
{
    struct value grow = { .kind = VALUE_NUMBER, .number = FIXED_ONE }, shrink = grow;
    struct value basis = { .kind = VALUE_LENGTH, .unit = UNIT_PX };
    int numbers = 0;
    if (count == 1 && (is_text(&parts[0], "none") || is_text(&parts[0], "auto"))) {
        if (is_text(&parts[0], "none"))
            grow.number = shrink.number = 0;
        basis = (struct value){ .kind = VALUE_WORD };
        count = 0;
    }
    for (int i = 0; i < count; i++) {
        if (parts[i].kind == VALUE_NUMBER && parts[i].number >= 0 && numbers < 2) {
            *(numbers++ ? &shrink : &grow) = parts[i];
        } else {
            basis = parts[i];
            if (!fit_value(P_FLEX_BASIS, &basis))
                return false;
        }
    }
    add(list, P_FLEX_GROW, grow);
    add(list, P_FLEX_SHRINK, shrink);
    add(list, P_FLEX_BASIS, basis);
    return true;
}

static bool parse_list_style(struct declarations *list, struct value parts[], int count)
{
    static const int targets[] = { P_LIST_TYPE, P_LIST_POSITION };
    int kept = 0;
    for (int i = 0; i < count; i++) {
        if (parts[i].kind == VALUE_TEXT && text_contains(parts[i].text, "url("))
            continue; /* a picture */
        parts[kept++] = parts[i];
    }
    if (kept < count && kept == 0)
        return false;
    return parse_any(list, targets, 2, parts, kept);
}

/* The radii of the corners from the top left on clockwise. After a slash there can be others for the
 * vertical direction, but corners mostly are the same in both. */
static bool parse_radii(struct declarations *list, struct value parts[], int count)
{
    for (int i = 0; i < count; i++) {
        if (is_text(&parts[i], "/"))
            count = i;
    }
    return parse_sides(list, P_RADIUS, parts, count);
}

/* Properties that stand for others. */
static bool parse_short(struct declarations *list, int property, struct text text)
{
    if (property == P_FONT)
        return parse_font(list, text);
    if (property == P_DECORATION_ALL)
        return value_parse(list, P_DECORATION, text);
    if (property == P_ALL_BACKGROUND || property == P_BACKGROUND_IMAGE)
        return parse_background(list, text, property == P_BACKGROUND_IMAGE);
    if (property == P_GRID_AREA || property == P_GRID_ROW || property == P_GRID_COLUMN)
        return parse_grid_lines(list, property, text);
    if (property == P_ALL_GRID || property == P_GRID_TEMPLATE)
        return parse_grid(list, property, text);

    struct value parts[MAX_PARTS];
    int count = 0;
    bool is_valid;
    struct scanner scanner = { text.start, text.start + text.length, list->arena };
    while (count < MAX_PARTS && next_part(&scanner, &parts[count], &is_valid))
        count++;
    if (!is_valid || count == 0)
        return false;
    switch (property) {
    case P_ALL_MARGIN:
        return parse_sides(list, P_MARGIN, parts, count);
    case P_ALL_PADDING:
        return parse_sides(list, P_PADDING, parts, count);
    case P_ALL_OFFSET:
        return parse_sides(list, P_OFFSET, parts, count);
    case P_ALL_WIDTH:
        return parse_sides(list, P_BORDER_WIDTH, parts, count);
    case P_ALL_STYLE:
        return parse_sides(list, P_BORDER_STYLE, parts, count);
    case P_ALL_COLOUR:
        return parse_sides(list, P_BORDER_COLOUR, parts, count);
    case P_MARGIN_X:
        return parse_two(list, P_MARGIN + SIDE_LEFT, P_MARGIN + SIDE_RIGHT, parts, count);
    case P_MARGIN_Y:
        return parse_two(list, P_MARGIN + SIDE_TOP, P_MARGIN + SIDE_BOTTOM, parts, count);
    case P_PADDING_X:
        return parse_two(list, P_PADDING + SIDE_LEFT, P_PADDING + SIDE_RIGHT, parts, count);
    case P_PADDING_Y:
        return parse_two(list, P_PADDING + SIDE_TOP, P_PADDING + SIDE_BOTTOM, parts, count);
    case P_OFFSET_X:
        return parse_two(list, P_OFFSET + SIDE_LEFT, P_OFFSET + SIDE_RIGHT, parts, count);
    case P_OFFSET_Y:
        return parse_two(list, P_OFFSET + SIDE_TOP, P_OFFSET + SIDE_BOTTOM, parts, count);
    case P_BORDER:
        return parse_border(list, SIDE_TOP, SIDE_LEFT, parts, count);
    case P_BORDER_TOP:
    case P_BORDER_RIGHT:
    case P_BORDER_BOTTOM:
    case P_BORDER_LEFT:
        return parse_border(list, property - P_BORDER_TOP, property - P_BORDER_TOP, parts, count);
    case P_ALL_RADIUS:
        return parse_radii(list, parts, count);
    case P_LIST:
        return parse_list_style(list, parts, count);
    case P_FLEX:
        return parse_flex(list, parts, count);
    case P_FLEX_FLOW:
        return parse_any(list, (const int[]){ P_FLEX_DIRECTION, P_FLEX_WRAP }, 2, parts, count);
    case P_GAP:
        return parse_two(list, P_ROW_GAP, P_COLUMN_GAP, parts, count);
    case P_PLACE_CONTENT:
        return parse_two(list, P_ALIGN_CONTENT, P_JUSTIFY, parts, count);
    case P_PLACE_ITEMS:
        return parse_two(list, P_ALIGN_ITEMS, P_JUSTIFY_ITEMS, parts, count);
    case P_PLACE_SELF:
        return parse_two(list, P_ALIGN_SELF, P_JUSTIFY_SELF, parts, count);
    }
    return false;
}

/* The properties that one stands for, one after another from 0 on. Returns -1 after the last. */
static int short_member(int property, int index)
{
    static const struct {
        int property;
        uint8_t first, count;
        uint8_t second, second_count;
    } members[] = {
        { P_ALL_MARGIN, P_MARGIN, 4, 0, 0 }, { P_ALL_PADDING, P_PADDING, 4, 0, 0 },
        { P_ALL_OFFSET, P_OFFSET, 4, 0, 0 }, { P_ALL_WIDTH, P_BORDER_WIDTH, 4, 0, 0 },
        { P_ALL_STYLE, P_BORDER_STYLE, 4, 0, 0 }, { P_ALL_COLOUR, P_BORDER_COLOUR, 4, 0, 0 },
        { P_BORDER, P_BORDER_WIDTH, 12, 0, 0 }, { P_FONT, P_FONT_FAMILY, 4, P_FONT_SIZE, 1 },
        { P_LIST, P_LIST_TYPE, 2, 0, 0 }, { P_ALL_BACKGROUND, P_BACKGROUND, 1, P_PICTURE, 7 },
        { P_BACKGROUND_IMAGE, P_PICTURE, 3, 0, 0 }, { P_FLEX, P_FLEX_GROW, 3, 0, 0 },
        { P_FLEX_FLOW, P_FLEX_DIRECTION, 2, 0, 0 }, { P_GAP, P_ROW_GAP, 2, 0, 0 },
        { P_DECORATION_ALL, P_DECORATION, 1, 0, 0 },
        { P_PLACE_CONTENT, P_ALIGN_CONTENT, 1, P_JUSTIFY, 1 },
        { P_PLACE_ITEMS, P_ALIGN_ITEMS, 1, P_JUSTIFY_ITEMS, 1 },
        { P_PLACE_SELF, P_ALIGN_SELF, 1, P_JUSTIFY_SELF, 1 },
        { P_ALL_GRID, P_GRID, 6, 0, 0 }, { P_GRID_TEMPLATE, P_GRID, 3, 0, 0 },
        { P_GRID_AREA, P_GRID_ROW_START, 4, 0, 0 }, { P_GRID_ROW, P_GRID_ROW_START, 2, 0, 0 },
        { P_GRID_COLUMN, P_GRID_COLUMN_START, 2, 0, 0 },
        { P_ALL_RADIUS, P_RADIUS, CORNERS, 0, 0 },
    };
    if (property < P_SHORT)
        return index == 0 ? property : -1;
    if (property >= P_BORDER_TOP && property <= P_BORDER_LEFT)
        return index < 3 ? P_BORDER_WIDTH + SIDES * index + property - P_BORDER_TOP : -1;
    for (size_t i = 0; i < sizeof(members) / sizeof(members[0]); i++) {
        if (members[i].property != property)
            continue;
        if (index < members[i].count)
            return members[i].first + index;
        index -= members[i].count;
        return index < members[i].second_count ? members[i].second + index : -1;
    }
    return -1;
}

bool value_parse(struct declarations *list, int property, struct text text)
{
    text = text_trim(text);
    static const char *const general[] = { "inherit", "initial", "unset", "revert" };
    for (int i = 0; i < 4; i++) {
        if (!text_is(text, general[i]))
            continue;
        struct value value = { .kind = i == 0 ? VALUE_INHERIT : i == 1 ? VALUE_INITIAL
                                                                       : VALUE_UNSET };
        for (int index = 0, member; (member = short_member(property, index)) >= 0; index++)
            add(list, member, value);
        return true;
    }
    if (text_contains(text, "var(")) {
        add(list, property, (struct value){ .kind = VALUE_UNPARSED, .text = text });
        return true;
    }
    if (properties[property].flags & IS_SHORT)
        return parse_short(list, property, text);
    if (property >= P_GRID && property < P_PICTURE &&
        (text_contains(text, "subgrid") || text_contains(text, "masonry")))
        return false; /* there often is something else for browsers that do not have it */
    if (properties[property].flags & TAKES_TEXT) {
        add(list, property, (struct value){ .kind = VALUE_TEXT, .text = text });
        return text.length > 0;
    }

    struct scanner scanner = { text.start, text.start + text.length, list->arena };
    struct value value, other;
    bool is_valid;
    if (!next_part(&scanner, &value, &is_valid))
        return false;
    /* "inline flex" and others with two words are rare. Those that matter have one. */
    bool has_more = next_part(&scanner, &other, &is_valid);
    if (has_more && (is_text(&value, "safe") || is_text(&value, "unsafe") ||
                     is_text(&value, "first") || is_text(&value, "last"))) {
        value = other; /* as in "safe center" */
        has_more = false;
    }
    if (!fit_value(property, &value) || !is_valid)
        return false;
    if (has_more && property == P_BORDER_SPACING) {
        if (!fit_value(property, &other))
            return false;
        /* The second one is for the rows. Both fit into one value, as they are lengths. */
        if (value.kind == VALUE_LENGTH && other.kind == VALUE_LENGTH && other.unit == UNIT_PX)
            value.colour = (uint32_t)other.number + 1;
    } else if (has_more && property == P_PICTURE_REPEAT && fit_value(property, &other)) {
        if (value.number != other.number) /* one is for each direction */
            value.number = value.number == 1 ? 3 : other.number == 1 ? 2 : value.number;
    } else if (has_more && property != P_OVERFLOW &&
               !(property >= P_RADIUS && property < P_AFTER_RADIUS)) {
        return false;
    }
    add(list, property, value);
    return true;
}

/* --- Calculating ----------------------------------------------------------- */

#define MOST_PIXELS 0xFFFFF /* so that many of them can be added */

/* How large everything is shown, in percent. */
static int zoom = 100;

void values_zoom(int percent)
{
    zoom = percent;
}

int zoomed(int pixels)
{
    return (int)(((int64_t)pixels * zoom + 50) / 100);
}

int unzoomed(int pixels)
{
    return (int)((int64_t)pixels * 100 / zoom);
}

int size_in(struct size size, int whole)
{
    int64_t result = size.pixels + (int64_t)size.percent * whole / 100;
    result = result >= 0 ? result / SIZE_UNIT : -(-result / SIZE_UNIT);
    result = result > MOST_PIXELS ? MOST_PIXELS : result;
    return result < -MOST_PIXELS ? -MOST_PIXELS : (int)result;
}

static struct size make_size(int64_t pixels, int64_t percent)
{
    const int64_t most = (int64_t)MOST_PIXELS * SIZE_UNIT;
    pixels = pixels > most ? most : pixels < -most ? -most : pixels;
    percent = percent > INT16_MAX ? INT16_MAX : percent < -INT16_MAX ? -INT16_MAX : percent;
    return (struct size){ .pixels = (int32_t)pixels, .percent = (int16_t)percent };
}

/* A number with a unit, in the units of `struct size`. */
static struct size length_size(enum unit unit, int64_t number, const struct context *context)
{
    int64_t width = context->page->view_width, height = context->page->view_height, one;
    switch (unit) {
    case UNIT_EM:
        one = context->font_size;
        break;
    case UNIT_REM:
        one = context->root_font_size;
        break;
    case UNIT_EX:
    case UNIT_CH:
        one = context->font_size / 2;
        break;
    case UNIT_VW:
        return make_size(number * width * SIZE_UNIT / 100 / FIXED_ONE, 0);
    case UNIT_VH:
        return make_size(number * height * SIZE_UNIT / 100 / FIXED_ONE, 0);
    case UNIT_VMIN:
        return make_size(number * (width < height ? width : height) * SIZE_UNIT / 100 / FIXED_ONE,
                         0);
    case UNIT_VMAX:
        return make_size(number * (width > height ? width : height) * SIZE_UNIT / 100 / FIXED_ONE,
                         0);
    case UNIT_PERCENT:
        return make_size(0, number * SIZE_UNIT / FIXED_ONE);
    default:
        one = SIZE_UNIT;
        if (zoom != 100) {
            int64_t pixels = number * zoom / 100;
            /* A thin line is still a line. */
            number = pixels > 0 && pixels < FIXED_ONE && number >= FIXED_ONE ? FIXED_ONE : pixels;
        }
    }
    return make_size((number * one + (number >= 0 ? FIXED_ONE / 2 : -FIXED_ONE / 2)) / FIXED_ONE,
                     0);
}

/* What a part of a formula is: a number without a unit, or a length. */
struct result {
    bool is_number;
    int64_t number; /* a fraction */
    int64_t pixels, percent;
    bool is_valid;
};

static struct result calculate_sum(struct scanner *scanner, const struct context *context,
                                   int depth, char *end);

/* For comparing. A percentage is taken as one of the width of the window, as what it is really
 * about is only known later. */
static int64_t weight(const struct result *result, const struct context *context)
{
    return result->is_number ? result->number
                             : result->pixels + result->percent * context->page->view_width / 100;
}

/* min(), max() and clamp(). */
static struct result choose(struct scanner *scanner, struct text name,
                            const struct context *context, int depth)
{
    struct result results[3] = { { 0 } };
    bool is_clamp = text_is(name, "clamp"), is_max = text_is(name, "max");
    int count = 0;
    char end = ',';
    for (; end == ','; count++) {
        struct result next = calculate_sum(scanner, context, depth, &end);
        if (is_clamp || count == 0) {
            results[count < 2 ? count : 2] = next;
            continue;
        }
        bool is_more = weight(&next, context) > weight(&results[0], context);
        results[0].is_valid &= next.is_valid;
        if (is_more == is_max)
            next.is_valid &= results[0].is_valid, results[0] = next;
    }
    if (is_clamp) {
        struct result *least = &results[0], *wanted = &results[1], *most = &results[2];
        if (count != 3 || !least->is_valid || !wanted->is_valid || !most->is_valid)
            return (struct result){ 0 };
        if (weight(wanted, context) > weight(most, context))
            wanted = most;
        return weight(wanted, context) < weight(least, context) ? *least : *wanted;
    }
    return results[0];
}

static struct result calculate_value(struct scanner *scanner, const struct context *context,
                                     int depth, struct token token)
{
    struct result result = { .is_valid = true };
    struct value value;
    char end;
    if (token.type == TOKEN_NUMBER) {
        result.is_number = true;
        result.number = token.number;
    } else if (token.type == TOKEN_PERCENT) {
        result.percent = (int64_t)token.number * SIZE_UNIT / FIXED_ONE;
    } else if (token.type == TOKEN_DIMENSION && find_unit(token.text, token.number, &value)) {
        struct size size = length_size(value.unit, value.number, context);
        result.pixels = size.pixels;
        result.percent = size.percent;
    } else if (depth < 16 && ((token.type == TOKEN_OTHER && token.c == '(') ||
                              (token.type == TOKEN_FUNCTION &&
                               (text_is(token.text, "calc") ||
                                text_is(token.text, "-webkit-calc"))))) {
        result = calculate_sum(scanner, context, depth + 1, &end);
        result.is_valid &= end == ')';
    } else if (depth < 16 && token.type == TOKEN_FUNCTION && is_math(token.text)) {
        result = choose(scanner, token.text, context, depth + 1);
    } else {
        result.is_valid = false;
    }
    return result;
}

static int64_t in_range(int64_t value)
{
    return value > INT32_MAX ? INT32_MAX : value < -INT32_MAX ? -INT32_MAX : value;
}

static int64_t scale(int64_t value, int64_t by, int64_t divisor)
{
    return in_range(in_range(value) * in_range(by) / divisor);
}

/* Calculate up to a comma, a bracket or the end, which is given back. */
static struct result calculate_sum(struct scanner *scanner, const struct context *context,
                                   int depth, char *end)
{
    struct result sum = { .is_valid = true }, product = { 0 };
    bool is_first = true;
    char operation = '+', sign = '+';
    for (;;) {
        struct token token;
        do {
            token = css_next(scanner);
        } while (token.type == TOKEN_SPACE);
        struct result value = calculate_value(scanner, context, depth, token);
        if (operation == '*') {
            if (!value.is_number && product.is_number) {
                struct result other = value;
                value = product, value.is_valid &= other.is_valid;
                other.is_valid = value.is_valid;
                product = other;
            }
            product.is_valid &= value.is_valid && value.is_number;
            product.number = scale(product.number, value.number, FIXED_ONE);
            product.pixels = scale(product.pixels, value.number, FIXED_ONE);
            product.percent = scale(product.percent, value.number, FIXED_ONE);
        } else if (operation == '/') {
            product.is_valid &= value.is_valid && value.is_number && value.number != 0;
            if (product.is_valid) {
                product.number = scale(product.number, FIXED_ONE, value.number);
                product.pixels = scale(product.pixels, FIXED_ONE, value.number);
                product.percent = scale(product.percent, FIXED_ONE, value.number);
            }
        } else {
            product = value;
        }
        do {
            token = css_next(scanner);
        } while (token.type == TOKEN_SPACE);
        operation = token.type == TOKEN_OTHER ? token.c : token.type == TOKEN_END ? ')' : '?';
        if (operation == '*' || operation == '/')
            continue;
        int factor = sign == '-' ? -1 : 1;
        bool is_zero = is_first || (sum.is_number && sum.number == 0) ||
                       (product.is_number && product.number == 0);
        sum.is_valid &= product.is_valid && (is_zero || sum.is_number == product.is_number);
        sum.is_number = is_first ? product.is_number : sum.is_number && product.is_number;
        sum.number += factor * product.number;
        sum.pixels += factor * product.pixels;
        sum.percent += factor * product.percent;
        is_first = false;
        sign = operation;
        if (operation == '+' || operation == '-')
            continue;
        *end = operation;
        sum.is_valid &= operation == ')' || operation == ',';
        return sum;
    }
}

static struct result calculate(struct text text, const struct context *context)
{
    struct scanner scanner = { text.start, text.start + text.length, NULL };
    return calculate_value(&scanner, context, 0, css_next(&scanner));
}

struct size value_size(const struct value *value, const struct context *context)
{
    switch (value->kind) {
    case VALUE_LENGTH:
        return length_size(value->unit, value->number, context);
    case VALUE_MATH: {
        struct result result = calculate(value->text, context);
        if (!result.is_valid || (result.is_number && result.number != 0))
            break;
        return make_size(result.pixels, result.percent);
    }
    default:
        break;
    }
    return (struct size){ .kind = SIZE_AUTO };
}

static fixed value_number(const struct value *value, const struct context *context)
{
    if (value->kind == VALUE_MATH) {
        struct result result = calculate(value->text, context);
        return result.is_valid && result.is_number ? (fixed)scale(result.number, 1, 1) : 0;
    }
    return value->number;
}

struct size size_parse(struct text text, const struct context *context)
{
    struct scanner scanner = { text.start, text.start + text.length, &context->page->layout };
    struct value value;
    bool is_valid;
    if (!next_part(&scanner, &value, &is_valid) || !fit_value(P_WIDTH, &value))
        return (struct size){ .kind = SIZE_AUTO };
    return value_size(&value, context);
}

/* --- Applying values -------------------------------------------------------- */

#define MEDIUM_SIZE (16 * SIZE_UNIT)
#define BORDER_MEDIUM 3

void style_start(struct style *style, const struct style *parent)
{
    static const struct style initial = {
        .colour = 0xFF000000,
        .line_height = { .kind = SIZE_AUTO },
        .font_size = MEDIUM_SIZE,
        .align = ALIGN_START,
        .list_type = LIST_DISC,
        .display = DISPLAY_INLINE,
        .border_colour = { COLOUR_CURRENT, COLOUR_CURRENT, COLOUR_CURRENT, COLOUR_CURRENT },
        .width = { .kind = SIZE_AUTO },
        .height = { .kind = SIZE_AUTO },
        .min_width = { .kind = SIZE_AUTO },
        .min_height = { .kind = SIZE_AUTO },
        .max_width = { .kind = SIZE_AUTO },
        .max_height = { .kind = SIZE_AUTO },
        .border_width = { { .pixels = BORDER_MEDIUM * SIZE_UNIT },
                          { .pixels = BORDER_MEDIUM * SIZE_UNIT },
                          { .pixels = BORDER_MEDIUM * SIZE_UNIT },
                          { .pixels = BORDER_MEDIUM * SIZE_UNIT } },
        .offset = { { .kind = SIZE_AUTO }, { .kind = SIZE_AUTO }, { .kind = SIZE_AUTO },
                    { .kind = SIZE_AUTO } },
        .basis = { .kind = SIZE_AUTO },
        .shrink = FIXED_ONE,
        .z_index = 0,
        .justify = ARRANGE_NORMAL,
        .align_items = ARRANGE_NORMAL,
        .align_content = ARRANGE_NORMAL,
        .picture_width = { .kind = SIZE_AUTO },
        .picture_height = { .kind = SIZE_AUTO },
        .object_x = { .percent = 50 * SIZE_UNIT },
        .object_y = { .percent = 50 * SIZE_UNIT },
        .behind = 0xFFFFFFFF,
    };
    *style = initial;
    if (!parent) {
        style->font_size = MEDIUM_SIZE * zoom / 100;
        return;
    }
    const size_t inherited = offsetof(struct style, display); /* these come first */
    memcpy(style, parent, inherited);
    style->variables = parent->variables;
    style->behind = parent->behind;
}

/* A mark that we know fonts for is looked for in all names, from the first one on. */
static int find_family(struct text text)
{
    static const struct {
        const char *part;
        enum family family;
    } parts[] = {
        { "mono", FAMILY_MONO },    { "courier", FAMILY_MONO }, { "consol", FAMILY_MONO },
        { "menlo", FAMILY_MONO },   { "typewriter", FAMILY_MONO }, { "sans", FAMILY_SANS },
        { "arial", FAMILY_SANS },   { "helvetica", FAMILY_SANS }, { "verdana", FAMILY_SANS },
        { "tahoma", FAMILY_SANS },  { "geneva", FAMILY_SANS },  { "trebuchet", FAMILY_SANS },
        { "segoe", FAMILY_SANS },   { "roboto", FAMILY_SANS },  { "system", FAMILY_SANS },
        { "lucida", FAMILY_SANS },  { "calibri", FAMILY_SANS }, { "ui-", FAMILY_SANS },
        { "serif", FAMILY_SERIF },  { "times", FAMILY_SERIF },  { "georgia", FAMILY_SERIF },
        { "garamond", FAMILY_SERIF }, { "palatino", FAMILY_SERIF }, { "cambria", FAMILY_SERIF },
    };
    while (text.length > 0) {
        size_t length = 0;
        while (length < text.length && text.start[length] != ',')
            length++;
        for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++) {
            if (text_contains((struct text){ text.start, length }, parts[i].part))
                return (int)parts[i].family;
        }
        length += length < text.length;
        text.start += length;
        text.length -= length;
    }
    return -1;
}

static void apply_font_size(struct style *style, const struct style *parent,
                            const struct value *value, const struct context *context)
{
    static const uint8_t sizes[] = { 9, 10, 13, 16, 18, 24, 32 };
    int above = parent ? parent->font_size : MEDIUM_SIZE * zoom / 100;
    if (value->kind == VALUE_WORD) {
        style->font_size = value->number < 7 ? sizes[value->number] * SIZE_UNIT * zoom / 100
                         : value->number == 7 ? above * 5 / 6 : above * 6 / 5;
        return;
    }
    struct context outer = *context;
    outer.font_size = above; /* so an em is one of the element around it */
    struct size size = value_size(value, &outer);
    if (size.kind != SIZE_LENGTH)
        return;
    int64_t result = size.pixels + (int64_t)size.percent * above / (100 * SIZE_UNIT);
    style->font_size = result < 0 ? 0 : result > 1000 * SIZE_UNIT ? 1000 * SIZE_UNIT : (int)result;
}

static void apply_weight(struct style *style, const struct value *value,
                         const struct context *context)
{
    if (value->kind == VALUE_WORD)
        style->bold = value->number == 1 || value->number == 2; /* there is only one kind of it */
    else
        style->bold = value_number(value, context) >= 600 * FIXED_ONE;
}

static void apply_decoration(struct style *style, struct text text)
{
    style->decoration = 0;
    if (text_contains(text, "underline"))
        style->decoration |= DECORATION_UNDERLINE;
    if (text_contains(text, "overline"))
        style->decoration |= DECORATION_OVERLINE;
    if (text_contains(text, "line-through"))
        style->decoration |= DECORATION_THROUGH;
}

/* Where a property is in a style, if it is just a word or a size there. */
static void *find_member(struct style *style, int property, bool *is_word)
{
    *is_word = true;
    switch (property) {
    case P_TEXT_ALIGN: return &style->align;
    case P_TEXT_TRANSFORM: return &style->transform;
    case P_WHITE_SPACE: return &style->white_space;
    case P_VISIBILITY: return &style->visibility;
    case P_LIST_TYPE: return &style->list_type;
    case P_LIST_POSITION: return &style->list_inside;
    case P_BORDER_COLLAPSE: return &style->collapse;
    case P_CAPTION_SIDE: return &style->caption_bottom;
    case P_DISPLAY: return &style->display;
    case P_POSITION: return &style->position;
    case P_OVERFLOW: return &style->overflow;
    case P_BOX_SIZING: return &style->border_box;
    case P_FLEX_DIRECTION: return &style->flex_direction;
    case P_FLEX_WRAP: return &style->flex_wrap;
    case P_JUSTIFY: return &style->justify;
    case P_ALIGN_ITEMS: return &style->align_items;
    case P_ALIGN_SELF: return &style->align_self;
    case P_ALIGN_CONTENT: return &style->align_content;
    case P_JUSTIFY_ITEMS: return &style->justify_items;
    case P_JUSTIFY_SELF: return &style->justify_self;
    case P_PICTURE_REPEAT: return &style->picture_repeat;
    case P_OBJECT_FIT: return &style->object_fit;
    case P_BACKGROUND_CLIP: return &style->background_clip;
    }
    if (property >= P_BORDER_STYLE && property < P_BORDER_STYLE + SIDES)
        return &style->border_style[property - P_BORDER_STYLE];
    *is_word = false;
    if (property >= P_MARGIN && property < P_MARGIN + SIDES)
        return &style->margin[property - P_MARGIN];
    if (property >= P_PADDING && property < P_PADDING + SIDES)
        return &style->padding[property - P_PADDING];
    if (property >= P_OFFSET && property < P_OFFSET + SIDES)
        return &style->offset[property - P_OFFSET];
    if (property >= P_RADIUS && property < P_AFTER_RADIUS)
        return &style->radius[property - P_RADIUS];
    switch (property) {
    case P_TEXT_INDENT: return &style->indent;
    case P_WIDTH: return &style->width;
    case P_HEIGHT: return &style->height;
    case P_MIN_WIDTH: return &style->min_width;
    case P_MIN_HEIGHT: return &style->min_height;
    case P_MAX_WIDTH: return &style->max_width;
    case P_MAX_HEIGHT: return &style->max_height;
    case P_FLEX_BASIS: return &style->basis;
    case P_ROW_GAP: return &style->row_gap;
    case P_COLUMN_GAP: return &style->column_gap;
    }
    return NULL;
}

/* Take the value of a property from another style. */
static void copy_member(struct style *style, const struct style *source, int property)
{
    bool is_word;
    struct style *from = (struct style *)source; /* which is not changed */
    void *target = find_member(style, property, &is_word);
    if (target) {
        const void *other = find_member(from, property, &is_word);
        memcpy(target, other, is_word ? sizeof(uint8_t) : sizeof(struct size));
        return;
    }
    if (property >= P_BORDER_WIDTH && property < P_BORDER_WIDTH + SIDES) {
        style->border_width[property - P_BORDER_WIDTH] =
            source->border_width[property - P_BORDER_WIDTH];
        return;
    }
    if (property >= P_BORDER_COLOUR && property < P_BORDER_COLOUR + SIDES) {
        style->border_colour[property - P_BORDER_COLOUR] =
            source->border_colour[property - P_BORDER_COLOUR];
        return;
    }
    if (property >= P_GRID && property < P_GRID + GRID_PARTS) {
        style->grid[property - P_GRID] = source->grid[property - P_GRID];
        return;
    }
    switch (property) {
    case P_FONT_SIZE: style->font_size = source->font_size; break;
    case P_COLOUR: style->colour = source->colour; break;
    case P_FONT_FAMILY: style->family = source->family; break;
    case P_FONT_WEIGHT: style->bold = source->bold; break;
    case P_FONT_STYLE: style->italic = source->italic; break;
    case P_LINE_HEIGHT: style->line_height = source->line_height; break;
    case P_LETTER_SPACING: style->letter_spacing = source->letter_spacing; break;
    case P_OVERFLOW_WRAP:
    case P_WORD_BREAK: style->break_words = source->break_words; break;
    case P_BORDER_SPACING:
        style->border_spacing_x = source->border_spacing_x;
        style->border_spacing_y = source->border_spacing_y;
        break;
    case P_FLOAT: style->floating = source->floating; break;
    case P_CLEAR: style->clear = source->clear; break;
    case P_VERTICAL_ALIGN:
        style->vertical = source->vertical;
        style->raise = source->raise;
        break;
    case P_DECORATION: style->decoration = source->decoration; break;
    case P_BACKGROUND: style->background = source->background; break;
    case P_CONTENT: style->content = source->content; break;
    case P_Z_INDEX: style->z_index = source->z_index; break;
    case P_OPACITY: style->is_transparent = source->is_transparent; break;
    case P_MASK:
    case P_MASK_IMAGE:
    case P_OLD_MASK:
    case P_OLD_MASK_IMAGE:
        style->is_masked = source->is_masked;
        break;
    case P_FLEX_GROW: style->grow = source->grow; break;
    case P_FLEX_SHRINK: style->shrink = source->shrink; break;
    case P_ORDER: style->order = source->order; break;
    case P_PICTURE: style->picture = source->picture; break;
    case P_VEIL: style->veil = source->veil; break;
    case P_LAYERS: style->layers = source->layers; break;
    case P_SHADOW: style->shadow = source->shadow; break;
    case P_PICTURE_POSITION:
        style->picture_x = source->picture_x;
        style->picture_y = source->picture_y;
        break;
    case P_PICTURE_SIZE:
        style->picture_fit = source->picture_fit;
        style->picture_width = source->picture_width;
        style->picture_height = source->picture_height;
        break;
    case P_OBJECT_POSITION:
        style->object_x = source->object_x;
        style->object_y = source->object_y;
        break;
    case P_ASPECT_RATIO: style->aspect = source->aspect; break;
    }
}

static void apply_line_height(struct style *style, const struct value *value,
                              const struct context *context)
{
    if (value->kind == VALUE_WORD) {
        style->line_height = (struct size){ .kind = SIZE_AUTO };
        return;
    }
    if (value->kind == VALUE_NUMBER) {
        style->line_height = make_size((int64_t)value->number * SIZE_UNIT / FIXED_ONE, 0);
        style->line_height.kind = SIZE_FACTOR;
        return;
    }
    struct size size = value_size(value, context);
    if (size.kind == SIZE_LENGTH) {
        style->line_height = make_size(size.pixels + (int64_t)size.percent * style->font_size /
                                                         (100 * SIZE_UNIT), 0);
    } else if (value->kind == VALUE_MATH) {
        style->line_height = make_size((int64_t)value_number(value, context) * SIZE_UNIT /
                                       FIXED_ONE, 0);
        style->line_height.kind = SIZE_FACTOR;
    }
}

void value_position(struct size *x, struct size *y, struct text text,
                    const struct context *context)
{
    struct scanner scanner = { text.start, text.start + text.length, &context->page->layout };
    struct size sizes[2] = { { .percent = 50 * SIZE_UNIT }, { .percent = 50 * SIZE_UNIT } };
    bool has[2] = { false }, is_valid;
    int last = -1; /* the direction for which there was a word, as a length can follow */
    struct value value;
    while (next_part(&scanner, &value, &is_valid) && !is_text(&value, ",")) {
        int word = value.kind == VALUE_TEXT ? find_word("left right top bottom center", value.text)
                                            : -1;
        if (word >= 0 && word < 4) {
            last = word / 2;
            sizes[last] = (struct size){ .percent = word % 2 ? 100 * SIZE_UNIT : 0 };
            has[last] = true;
            continue;
        }
        if (word == 4) {
            has[has[0]] = true;
            last = -1;
            continue;
        }
        struct size size = value.kind == VALUE_NUMBER ? (struct size){ 0 }
                                                      : value_size(&value, context);
        if (size.kind != SIZE_LENGTH)
            return;
        if (last >= 0 && has[0] && has[1]) { /* this far from the side */
            int sign = sizes[last].percent > 0 ? -1 : 1;
            sizes[last] = make_size(sign * size.pixels, sizes[last].percent + sign * size.percent);
        } else if (last == 0 && !has[1]) {
            /* It is only known by what follows whether it is that or the other direction. */
            struct scanner rest = scanner;
            struct value next;
            bool has_next = next_part(&rest, &next, &is_valid) && !is_text(&next, ",");
            if (has_next)
                sizes[0] = make_size((sizes[0].percent ? -1 : 1) * size.pixels,
                                     sizes[0].percent + (sizes[0].percent ? -1 : 1) * size.percent);
            else
                sizes[1] = size, has[1] = true;
        } else {
            sizes[has[0]] = size;
            has[has[0]] = true;
        }
        last = -1;
    }
    *x = sizes[0];
    *y = sizes[1];
}

static void apply_picture_size(struct style *style, struct text text,
                               const struct context *context)
{
    struct scanner scanner = { text.start, text.start + text.length, &context->page->layout };
    struct size sizes[2] = { { .kind = SIZE_AUTO }, { .kind = SIZE_AUTO } };
    struct value value;
    bool is_valid;
    style->picture_fit = FIT_FILL;
    for (int i = 0; i < 2 && next_part(&scanner, &value, &is_valid) && !is_text(&value, ",");
         i++) {
        if (is_text(&value, "cover"))
            style->picture_fit = FIT_COVER;
        else if (is_text(&value, "contain"))
            style->picture_fit = FIT_CONTAIN;
        else if (value.kind != VALUE_TEXT)
            sizes[i] = value_size(&value, context);
    }
    style->picture_width = sizes[0];
    style->picture_height = sizes[1];
}

/* Such as "16 / 9" or "auto 1.5". */
static void apply_aspect(struct style *style, struct text text, const struct context *context)
{
    struct scanner scanner = { text.start, text.start + text.length, &context->page->layout };
    struct value value;
    bool is_valid;
    int numbers[2] = { 0, FIXED_ONE }, count = 0;
    bool is_auto = false; /* that of the picture itself is better, if there is one */
    while (count < 2 && next_part(&scanner, &value, &is_valid)) {
        is_auto |= is_text(&value, "auto");
        if (value.kind == VALUE_NUMBER || value.kind == VALUE_MATH)
            numbers[count++] = value_number(&value, context);
    }
    int64_t ratio = numbers[0] > 0 && numbers[1] > 0 ? (int64_t)numbers[0] * FIXED_ONE / numbers[1]
                                                     : 0;
    ratio = ratio > 1000 * FIXED_ONE ? 1000 * FIXED_ONE : ratio;
    style->aspect = (int)(is_auto ? -ratio : ratio);
}

/* Take note of something that only matters for a drawing. */
static void add_drawing(struct style *style, int property, struct text value, struct page *page)
{
    struct drawing *drawing = arena_get(&page->layout, sizeof(*drawing));
    *drawing = (struct drawing){ style->drawing, property, property == P_OPACITY, value };
    style->drawing = drawing;
}

void style_apply(struct style *style, const struct style *parent, int property,
                 const struct value *value, const struct context *context)
{
    if (property >= P_DRAWING && property < P_SHORT) {
        static const struct text inherited = { "inherit", 7 };
        if (value->kind == VALUE_TEXT)
            add_drawing(style, property, value->text, context->page);
        else if (value->kind == VALUE_INHERIT)
            add_drawing(style, property, inherited, context->page);
        return;
    }
    if (value->kind == VALUE_INHERIT || value->kind == VALUE_INITIAL ||
        value->kind == VALUE_UNSET) {
        bool inherits = value->kind == VALUE_INHERIT ||
                        (value->kind == VALUE_UNSET && properties[property].flags & IS_INHERITED);
        struct style initial;
        if (!inherits || !parent)
            style_start(&initial, NULL);
        copy_member(style, inherits && parent ? parent : &initial, property);
        return;
    }
    bool is_word;
    void *member = find_member(style, property, &is_word);
    if (member && is_word) {
        if (value->kind == VALUE_WORD)
            *(uint8_t *)member = (uint8_t)value->number;
        return;
    }
    if (member) {
        struct size size = value->kind == VALUE_WORD ? (struct size){ .kind = SIZE_AUTO }
                                                     : value_size(value, context);
        if (value->kind == VALUE_WORD && (property == P_ROW_GAP || property == P_COLUMN_GAP))
            size.kind = SIZE_LENGTH; /* `normal` is 0 */
        if (value->kind != VALUE_MATH || size.kind == SIZE_LENGTH)
            *(struct size *)member = size;
        return;
    }
    if (property >= P_BORDER_WIDTH && property < P_BORDER_WIDTH + SIDES) {
        static const uint8_t widths[] = { 1, BORDER_MEDIUM, 5 };
        struct size size = value->kind == VALUE_WORD ? make_size(widths[value->number] * SIZE_UNIT *
                                                                 zoom / 100, 0)
                                                     : value_size(value, context);
        if (size.pixels > 0 && size.pixels < SIZE_UNIT)
            size.pixels = SIZE_UNIT; /* a thin line is still a line */
        style->border_width[property - P_BORDER_WIDTH] = size;
        return;
    }
    if (property >= P_BORDER_COLOUR && property < P_BORDER_COLOUR + SIDES) {
        style->border_colour[property - P_BORDER_COLOUR] = value->colour;
        return;
    }

    if (property >= P_GRID && property < P_GRID + GRID_PARTS) {
        style->grid[property - P_GRID] = &value->text;
        return;
    }
    static const uint8_t sides[] = { 0, 1, 2, 1, 2 }, clears[] = { 0, 1, 2, 3, 1, 2 };
    switch (property) {
    case P_FONT_SIZE:
        apply_font_size(style, parent, value, context);
        break;
    case P_COLOUR:
        if (value->colour != COLOUR_CURRENT)
            style->colour = value->colour;
        else if (parent)
            style->colour = parent->colour;
        break;
    case P_FONT_FAMILY: {
        int family = find_family(value->text);
        if (family >= 0)
            style->family = (uint8_t)family;
        break;
    }
    case P_FONT_WEIGHT:
        apply_weight(style, value, context);
        break;
    case P_FONT_STYLE:
        style->italic = value->number != 0;
        break;
    case P_LINE_HEIGHT:
        apply_line_height(style, value, context);
        break;
    case P_LETTER_SPACING:
        style->letter_spacing = value->kind == VALUE_WORD ? (struct size){ 0 }
                                                          : value_size(value, context);
        break;
    case P_OVERFLOW_WRAP:
    case P_WORD_BREAK:
        if (value->number != 0 || property == P_OVERFLOW_WRAP)
            style->break_words = value->number == 1 || value->number == 2;
        break;
    case P_BORDER_SPACING:
        style->border_spacing_x = style->border_spacing_y = value_size(value, context);
        if (value->colour)
            style->border_spacing_y = make_size((int64_t)(value->colour - 1) * SIZE_UNIT *
                                                zoom / 100 / FIXED_ONE, 0);
        break;
    case P_FLOAT:
        style->floating = sides[value->number];
        break;
    case P_CLEAR:
        style->clear = clears[value->number];
        break;
    case P_VERTICAL_ALIGN:
        style->vertical = value->kind == VALUE_WORD ? (uint8_t)value->number : VERTICAL_LENGTH;
        if (value->kind != VALUE_WORD)
            style->raise = value_size(value, context);
        break;
    case P_DECORATION:
        apply_decoration(style, value->text);
        break;
    case P_BACKGROUND:
        style->background = value->colour;
        break;
    case P_PICTURE:
        style->picture = page_picture(context->page, value->text);
        break;
    case P_VEIL:
        style->veil = value->colour;
        break;
    case P_LAYERS:
        style->layers = &value->text;
        break;
    case P_SHADOW:
        style->shadow = text_is(value->text, "none") ? NULL : &value->text;
        break;
    case P_PICTURE_POSITION:
        value_position(&style->picture_x, &style->picture_y, value->text, context);
        break;
    case P_PICTURE_SIZE:
        apply_picture_size(style, value->text, context);
        break;
    case P_OBJECT_POSITION:
        value_position(&style->object_x, &style->object_y, value->text, context);
        break;
    case P_ASPECT_RATIO:
        apply_aspect(style, value->text, context);
        break;
    case P_Z_INDEX:
        style->z_index = value->kind == VALUE_WORD ? 0 : value_number(value, context) / FIXED_ONE;
        break;
    case P_MASK:
    case P_MASK_IMAGE:
    case P_OLD_MASK:
    case P_OLD_MASK_IMAGE:
        style->is_masked = !text_is(value->text, "none");
        break;
    case P_OPACITY: /* only all or nothing */
        style->is_transparent = (parent && parent->is_transparent) ||
                                value_number(value, context) < FIXED_ONE / 20;
        if (value_number(value, context) < FIXED_ONE) {
            char text[16];
            int number = (int)(value_number(value, context) * 1000ll / FIXED_ONE);
            snprintf(text, sizeof(text), "0.%03d", number < 0 ? 0 : number);
            add_drawing(style, P_OPACITY, (struct text){ arena_copy(&context->page->layout, text, 5),
                                                         5 }, context->page);
        }
        break;
    case P_FLEX_GROW:
        style->grow = value_number(value, context);
        break;
    case P_FLEX_SHRINK:
        style->shrink = value_number(value, context);
        break;
    case P_ORDER:
        style->order = value_number(value, context) / FIXED_ONE;
        break;
    }
    /* `content` needs the element, so style.c does it. */
}
