#pragma once

#include <math.h>
#include <page_font.h>
#include <picture_file.h>

/*
 * What the parts of the reader of SVG files have in common: https://www.w3.org/TR/SVG11/.
 *
 *   svg_xml.c     reads the file, which makes a tree of elements
 *   svg_style.c   finds out what each element looks like, from attributes and style sheets
 *   svg_path.c    makes lines of all shapes and their borders
 *   svg_fill.c    fills what is within lines, with colours, gradients or other pictures
 *   svg_filter.c  makes shadows and so on of what has been drawn
 *   svg_text.c    makes shapes of letters
 *   svg.c         goes through the tree and draws
 */

/* --- svg_xml.c -------------------------------------------------------------- */

/* A part of a text, which has no terminator. */
struct svg_text {
    const char *start;
    size_t length;
};

struct svg_attribute {
    struct svg_attribute *next;
    struct svg_text name, value; /* the name is in lower case */
};

enum svg_tag {
    SVG_OTHER, SVG_A, SVG_CIRCLE, SVG_CLIP_PATH, SVG_DEFS, SVG_ELLIPSE, SVG_FILTER, SVG_G,
    SVG_IMAGE, SVG_LINE, SVG_LINEAR_GRADIENT, SVG_MARKER, SVG_MASK, SVG_PATH, SVG_PATTERN,
    SVG_POLYGON, SVG_POLYLINE, SVG_RADIAL_GRADIENT, SVG_RECT, SVG_STOP, SVG_STYLE, SVG_SVG,
    SVG_SWITCH, SVG_SYMBOL, SVG_TEXT, SVG_TEXT_PATH, SVG_TSPAN, SVG_USE,
};

struct svg_node {
    struct svg_node *parent, *first, *last, *next, *previous;
    enum svg_tag tag;
    struct svg_text name; /* in lower case, or empty for a text */
    struct svg_text text;
    struct svg_text id;
    struct svg_node *next_id; /* in the same list */
    struct svg_attribute *attributes;
    bool is_used; /* it is being drawn, so that it does not contain itself */
};

/* Memory that is filled with zeros, and is there until the picture is done. These do not return if
 * there is not enough. */
void *svg_get(size_t size);
/* Make something larger that svg_grow() has returned, or NULL. */
void *svg_grow(void *data, size_t used, size_t size);
void svg_free(void *data); /* of svg_grow() */
/* Call a function that uses these. Returns false if there was not enough memory. */
bool svg_with_memory(void (*work)(void));
/* Free all of it. */
void svg_forget(void);

/* Read a file. Returns the outermost <svg>, or NULL. */
struct svg_node *svg_parse(const char *data, size_t length);
/* The element with an id, or NULL. */
struct svg_node *svg_find(struct svg_text id);
/* The same for an address such as #name or url("#name"). */
struct svg_node *svg_follow(struct svg_text address);
/* The value of an attribute, which is empty if it is not there. */
struct svg_text svg_attribute(const struct svg_node *node, const char *name);

char svg_lower(char c);
bool svg_is_blank(char c);
/* Whether they are the same if upper and lower case do not matter. `word` is in lower case. */
bool svg_text_is(struct svg_text text, const char *word);
bool svg_starts_with(struct svg_text text, const char *word);
struct svg_text svg_trim(struct svg_text text);
/* Cut off everything up to a separator, which is left out. */
struct svg_text svg_until(struct svg_text *rest, char separator);

/* Cut off a number, with the blanks and the comma before it. Returns false if there is none. */
bool svg_number(struct svg_text *rest, float *number);

/* --- svg_style.c ------------------------------------------------------------- */

/* Where a point goes: x = a * x + c * y + e, and y = b * x + d * y + f. */
struct svg_matrix {
    float a, b, c, d, e, f;
};

#define SVG_IDENTITY (struct svg_matrix){ 1, 0, 0, 1, 0, 0 }

/* Do `inner` first. */
struct svg_matrix svg_multiply(struct svg_matrix outer, struct svg_matrix inner);
/* Returns false if that is not possible. */
bool svg_invert(struct svg_matrix matrix, struct svg_matrix *result);
/* How much larger things get, on average. */
float svg_scale(struct svg_matrix matrix);
/* Read something like "translate(1 2) scale(3)". */
struct svg_matrix svg_transform(struct svg_text text);

/* What an area is filled with, or a line is drawn with. */
struct svg_paint {
    enum { SVG_PAINT_NONE, SVG_PAINT_COLOUR, SVG_PAINT_NODE } kind;
    uint32_t colour;              /* also if the node cannot be used, or 0 for none */
    const struct svg_node *node; /* a gradient or pattern */
};

enum svg_cap { SVG_CAP_BUTT, SVG_CAP_ROUND, SVG_CAP_SQUARE };
enum svg_join { SVG_JOIN_MITER, SVG_JOIN_ROUND, SVG_JOIN_BEVEL };
enum svg_anchor { SVG_ANCHOR_START, SVG_ANCHOR_MIDDLE, SVG_ANCHOR_END };
enum svg_baseline { SVG_BASELINE_NORMAL, SVG_BASELINE_MIDDLE, SVG_BASELINE_TOP,
                    SVG_BASELINE_BOTTOM };

/* What an element looks like. */
struct svg_style {
    /* These are inherited. */
    uint32_t colour; /* for currentColor */
    struct svg_paint fill, stroke;
    float fill_opacity, stroke_opacity;
    bool fill_even_odd, clip_even_odd; /* otherwise it depends on the direction of the lines */
    float stroke_width, miter_limit, dash_offset;
    struct svg_text dashes;
    enum svg_cap cap;
    enum svg_join join;
    bool stroke_first;
    bool is_hidden;
    float font_size, letter_spacing;
    enum family family;
    bool bold, italic;
    enum svg_anchor anchor;
    enum svg_baseline baseline;
    struct svg_text marker_start, marker_middle, marker_end;
    bool filters_light; /* filters work with amounts of light, and not with what it looks like */

    /* These are not. */
    bool is_none; /* not even what is in it is there */
    float opacity;
    int blend; /* a number of svg_blend_mode() */
    struct svg_text clip_path, filter, mask, transform;
    uint32_t stop_colour, flood_colour;
    float stop_opacity, flood_opacity;
};

/* The size that percentages are about. */
struct svg_view {
    float width, height;
};

/* Find all style sheets in the file. */
void svg_read_sheets(struct svg_node *root);
/* The style of the element that contains all others. */
struct svg_style svg_first_style(void);
struct svg_style svg_style(const struct svg_node *node, const struct svg_style *parent,
                           struct svg_view view);

enum svg_direction { SVG_ACROSS, SVG_DOWN, SVG_DIAGONAL };

/* Read a length. Returns false if there is none. */
bool svg_length(struct svg_text text, const struct svg_style *style, struct svg_view view,
                enum svg_direction direction, float *length);
/* The same for an attribute, which has this value if it is missing. */
float svg_size(const struct svg_node *node, const char *name, const struct svg_style *style,
               struct svg_view view, enum svg_direction direction, float other);
/* A number or a percentage, as a part of 1. */
float svg_fraction(struct svg_text text, float other);

/* --- svg_path.c ----------------------------------------------------------------- */

struct svg_point {
    float x, y;
};

/* Lines, which also stand for curves. */
struct svg_path {
    struct svg_point *points;
    bool *corners; /* for each point: it was in the file, and is not a part of a curve */
    size_t count, room;
    struct svg_part {
        size_t start; /* it ends where the next one starts */
        bool is_closed;
    } *parts;
    size_t part_count, part_room;
    float scale; /* how much larger it will be drawn, so that curves are smooth */
};

void svg_path_clear(struct svg_path *path, float scale);
void svg_move_to(struct svg_path *path, float x, float y);
void svg_line_to(struct svg_path *path, float x, float y);
void svg_close(struct svg_path *path);
size_t svg_part_end(const struct svg_path *path, size_t part);

/* Add the shape of an element. Returns false if it has none. */
bool svg_shape(struct svg_path *path, const struct svg_node *node, const struct svg_style *style,
               struct svg_view view);
/* Get the area in which it is. Returns false if it is empty. */
bool svg_bounds(const struct svg_path *path, float *x, float *y, float *width, float *height);

/* Add the lines of a path, or those of its border, to what is filled next. */
void svg_add_path(const struct svg_path *path, struct svg_matrix matrix);
void svg_add_stroke(const struct svg_path *path, const struct svg_style *style,
                    struct svg_view view, struct svg_matrix matrix);

/* --- svg_fill.c --------------------------------------------------------------------- */

/* Some of the pixels, up to `right` and `bottom`, which are not a part of it any more. */
struct svg_area {
    int left, top, right, bottom;
};

/* Something that is drawn on, with colours as in draw_picture() in gui.h. */
struct svg_layer {
    uint32_t *pixels;
    struct svg_area used; /* all others are transparent */
};

/* What can be seen of what is drawn: an opacity for each pixel. Outside of the area, there is
 * nothing. */
struct svg_mask {
    uint8_t *opacity;
    struct svg_area area;
};

/* What something is drawn with. */
struct svg_source {
    enum { SVG_COLOUR, SVG_LINEAR, SVG_RADIAL, SVG_PICTURE } kind;
    float opacity;
    uint32_t colour;             /* not multiplied by its opacity */
    struct svg_matrix matrix;    /* from the pixels to the gradient or picture */
    const uint32_t *steps;       /* SVG_STEPS colours of a gradient */
    enum { SVG_PAD, SVG_REFLECT, SVG_REPEAT } spread;
    float focus_x, focus_y;      /* for a radial one, whose circle is around 0, 0 with radius 1 */
    const uint32_t *pixels;      /* of a picture */
    int width, height;
    bool repeats;
};

#define SVG_STEPS 512

/* What is drawn on now. */
extern struct svg_canvas {
    int width, height;
    struct svg_layer *layer;
    const struct svg_mask *mask; /* or NULL */
} svg_canvas;

/* Start with a canvas of this size. */
void svg_fill_start(int width, int height);
void svg_add_line(struct svg_point from, struct svg_point to);
/* Fill what is within all lines that have been added, and forget them. */
void svg_fill(bool is_even_odd, const struct svg_source *source);
/* The same, but the result is a mask, which the current one also applies to. */
struct svg_mask *svg_fill_mask(bool is_even_odd);
/* Add another mask, which has been made below the same one. */
void svg_join_masks(struct svg_mask *mask, struct svg_mask *other);

struct svg_layer *svg_layer_new(void);
void svg_layer_free(struct svg_layer *layer);
/* Draw a layer on the current one. */
void svg_layer_draw(const struct svg_layer *layer, float opacity, int mode);
/* The number of a mode such as "multiply", or 0. */
int svg_blend_mode(struct svg_text name);
/* What becomes of two parts of colours from 0 to 1. */
float svg_blend(int mode, float above, float below);
/* Make a mask of how bright a layer is, to which the current one also applies. */
struct svg_mask *svg_mask_from(const struct svg_layer *layer, bool only_opacity);
void svg_mask_free(struct svg_mask *mask);

/* --- svg_filter.c --------------------------------------------------------------------- */

/* Change a layer as a <filter> says. `matrix` is from the coordinates of the element to pixels, and
 * `units` is for a filter that counts in parts of its area, or NULL if it has none. */
void svg_filter(const struct svg_node *node, struct svg_layer *layer, struct svg_view view,
                struct svg_matrix matrix, const struct svg_matrix *units);

/* --- svg_text.c ------------------------------------------------------------------------ */

/* Draws a part of a text. `path` has all letters in the coordinates of the element. */
typedef void svg_draw_letters(const struct svg_path *path, const struct svg_style *style,
                              struct svg_matrix matrix);

void svg_write(const struct svg_node *node, const struct svg_style *style, struct svg_view view,
               struct svg_matrix matrix, svg_draw_letters *draw);

/* --- svg.c ------------------------------------------------------------------------------- */

/* Whether this is taking too long, so that it is time to show what there is. */
bool svg_is_late(void);
