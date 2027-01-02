#pragma once

#include <gui.h>
#include <page_font.h>
#include <picture_file.h>
#include <http.h>

/*
 * What the parts of the browser have in common. A page goes through them in this order:
 *
 *   loader.c    gets files, with the help of another process (fetch.c)
 *   html.c      reads the text of an HTML file and splits it into tags and text, for...
 *   tree.c      ...which makes a tree of elements of it
 *   css.c       reads style sheets: rules with selectors and declarations, which...
 *   values.c    ...have values such as lengths and colours
 *   style.c     finds out which rules apply to which elements, and so what those look like
 *   boxes.c     makes boxes for the elements that can be seen
 *   layout.c    decides where the boxes go, with lines.c for text, tables.c, flex.c and grid.c
 *   drawing.c   makes pictures of the drawings in the page itself
 *   picture.c   finds out which pictures are needed, which the library in user/picture reads
 *   effects.c   draws round corners, shadows and gradients for...
 *   paint.c     ...which draws what can be seen of them, and finds out what is at a position
 *
 * script.c runs the scripts of the page with the library in user/javascript, and events.c, dom.c,
 * elements.c, window.c and library.js are what they can use, see scripts.h.
 *
 * controls.c is about the fields and buttons in forms, cookies.c about what servers want to be told
 * again, extract.c about the text of the page, for finding and copying, bookmarks.c and store.c
 * about files that are kept, and main.c about the window.
 */

/* --- memory.c -------------------------------------------------------------- */

/* Something for a time, whose size is not known before. It is kept to be used again. */
struct scratch {
    void *data;
    size_t size;
};

/* Make it at least this large, with what is there already. This never fails, like arena_get(). */
void scratch_need(struct scratch *scratch, size_t size);

/* Memory for many small things that are all freed at the same time. */
struct arena {
    struct chunk *chunks;
    size_t used; /* of the first one */
};

/* Get memory that is filled with zeros. This never returns NULL: if there is not enough memory, it
 * goes back to with_memory(), below which it has to be used. */
void *arena_get(struct arena *arena, size_t size);
/* Copy a text, and add a terminator. */
char *arena_copy(struct arena *arena, const char *text, size_t length);
void arena_clear(struct arena *arena);

/* Call a function. Returns false if it has been left early as there is not enough memory. Then what
 * it was working on is in an unknown state. */
bool with_memory(void (*work)(void *context), void *context);
/* Go back to there, with the same result. */
_Noreturn void memory_leave(void);

/* --- text.c ---------------------------------------------------------------- */

/* A part of a text, which has no terminator. */
struct text {
    const char *start;
    size_t length;
};

char to_lower(char c);
bool is_blank(char c); /* a space, tab or end of a line */
bool is_letter(char c);
bool is_digit(char c);
int hex_value(char c); /* or -1 */

/* Whether they are the same if upper and lower case do not matter. `word` is in lower case. */
bool text_is(struct text text, const char *word);
/* Whether `word`, in lower case, is somewhere in the text. */
bool text_contains(struct text text, const char *word);
struct text text_trim(struct text text);
/* Cut off the next word that ends with a blank, or with `separator`. It is empty at the end. */
struct text text_next(struct text *rest, char separator);

/* Cut off everything up to the next separator, which is left out. */
struct text text_until(struct text *rest, char separator);

/* Read a number at the start of a text. Returns `other` if there is none. */
int parse_int(const char *text, int other);

/* Write a character as UTF-8. Returns how many bytes that were, at most 4. */
size_t utf8_put(char *text, uint32_t character);

/* A text that is put together. What there is no memory for is left out, and then `is_partial` is
 * set. The memory is from malloc(), and there is no terminator. */
struct output {
    char *text;
    size_t length, room;
    bool is_partial;
};

void put(struct output *output, const char *text, size_t length);
void put_text(struct output *output, const char *text);
/* So that nothing in it is taken for a tag. */
void put_escaped(struct output *output, const char *text, size_t length);

/* --- fonts.c --------------------------------------------------------------- */

/* Read the fonts that are always needed. Ends the program if they are not there. */
void fonts_start(void);

/* The text is UTF-8. `spacing` is added after every character. */
int font_width(const struct page_font *font, struct text text, int spacing);
void font_draw(const struct page_font *font, int x, int baseline, struct text text, int spacing,
               uint32_t colour);

/* --- tree.c ---------------------------------------------------------------- */

/* The elements that the browser knows something about. The names are in tree.c. */
enum tag {
    TAG_OTHER,
    TAG_A, TAG_ADDRESS, TAG_AREA, TAG_ARTICLE, TAG_ASIDE, TAG_B, TAG_BASE, TAG_BIG, TAG_BLOCKQUOTE,
    TAG_BODY, TAG_BR, TAG_BUTTON, TAG_CAPTION, TAG_CENTER, TAG_CODE, TAG_COL, TAG_COLGROUP, TAG_DD,
    TAG_DETAILS, TAG_DIALOG, TAG_DIR, TAG_DIV, TAG_DL, TAG_DT, TAG_EM, TAG_EMBED, TAG_FIELDSET,
    TAG_FIGCAPTION, TAG_FIGURE, TAG_FONT, TAG_FOOTER, TAG_FORM, TAG_FRAME, TAG_FRAMESET, TAG_H1,
    TAG_H2, TAG_H3, TAG_H4, TAG_H5, TAG_H6, TAG_HEAD, TAG_HEADER, TAG_HGROUP, TAG_HR, TAG_HTML,
    TAG_I, TAG_IFRAME, TAG_IMG, TAG_INPUT, TAG_LABEL, TAG_LI, TAG_LINK, TAG_LISTING, TAG_MAIN,
    TAG_MARQUEE, TAG_MATH, TAG_MENU, TAG_META, TAG_NAV, TAG_NOBR, TAG_NOEMBED, TAG_NOFRAMES,
    TAG_NOSCRIPT, TAG_OBJECT, TAG_OL, TAG_OPTGROUP, TAG_OPTION, TAG_P, TAG_PARAM, TAG_PLAINTEXT,
    TAG_PRE, TAG_S, TAG_SCRIPT, TAG_SEARCH, TAG_SECTION, TAG_SELECT, TAG_SMALL, TAG_SOURCE,
    TAG_STRIKE, TAG_STRONG, TAG_STYLE, TAG_SUMMARY, TAG_SVG, TAG_TABLE, TAG_TBODY, TAG_TD,
    TAG_TEMPLATE, TAG_TEXTAREA, TAG_TFOOT, TAG_TH, TAG_THEAD, TAG_TITLE, TAG_TR, TAG_TRACK, TAG_TT,
    TAG_U, TAG_UL, TAG_WBR, TAG_XMP,
    TAG_FRAGMENT, /* no element, but several that only scripts know. It is never in the page. */
    TAG_COUNT,
};

/* A name of an element, attribute, class or id. Each is only there once in a page, so two of them
 * are the same if their addresses are. */
struct atom {
    struct atom *next; /* in the same list of the table */
    uint32_t hash;
    enum tag tag;
    struct entry *tag_rules, *class_rules, *id_rules; /* for style.c */
    const struct node *element; /* the first one with this as its id, for drawing.c */
    int round;                  /* when that was found out, see struct page */
    size_t length;
    char text[];
};

struct attribute {
    struct attribute *next;
    const struct atom *name;
    const char *value;
    size_t room; /* for the value, if a script has set it */
};

struct node {
    struct node *parent, *first, *last, *next, *previous;
    struct atom *name; /* of the element, or NULL for a text */
    enum tag tag;
    int depth; /* 0 for the root */

    /* For a text. */
    const char *text;
    size_t length;
    union { size_t room, comment_length; };
    const char *comment; /* data of a comment or processing instruction, or NULL */
    const struct atom *instruction; /* target of a processing instruction, or NULL */

    struct target *target; /* what scripts have added to it, or NULL. See events.c. */
    unsigned round;        /* for dom.c */

    /* For an element. This is also in the memory for a text, but NULL. */
    struct control *control; /* for those that can be used, see controls.c */

    /* What follows is not even there for a text. */
    struct attribute *attributes;
    struct atom *id; /* or NULL */
    struct atom **classes;
    int class_count, class_room;
    bool has_run;         /* for a <script> */
    struct node *content; /* for a <template>, see node_content() */
    struct node *owner;   /* and for that, the <template> */

    struct picture *picture; /* for an <img> or <svg>, or NULL */

    /* What it looks like now. */
    const struct style *style;
    const struct style *before, *after; /* for ::before and ::after, or NULL */
    const struct box *box;              /* or NULL if it cannot be seen */
};

#define TEXT_NODE_SIZE offsetof(struct node, attributes)

#define ATOM_LISTS 1024

#define MAX_SHEETS      2000 /* drawings often have one of their own */
#define MAX_SHEET_FILES 64

/* A style sheet, in the order in which they apply. */
struct sheet {
    struct sheet *next;
    struct sheet *imports, *next_import;
    const char *import_at; /* the @import token in the referring sheet */
    const struct text *import_layer;
    int import_layer_count;
    bool is_layered_import;
    const char *address; /* where it is, or NULL if it is in the page itself */
    const char *base;    /* what addresses in it are relative to */
    const char *text;    /* or NULL if it is not there yet */
    size_t length;
    const char *media; /* a condition for all of it, or NULL */
    int depth;         /* how many sheets import each other */
    const struct node *node; /* the element that it is from */
    bool is_new;             /* it has been loaded, and the element does not know yet */
};

#define PICTURE_LISTS 256

struct page {
    struct arena arena;  /* for all that comes from the files */
    struct arena layout; /* for what depends on the width of the window */
    struct arena rules;  /* for what is in the style sheets */
    struct atom *atoms[ATOM_LISTS];

    char address[URL_SIZE]; /* of the page itself */
    char base[URL_SIZE];    /* what the addresses in it are relative to */
    struct node *root, *head, *body;
    bool is_old; /* it is for browsers from before the standards, as it does not name one */
    bool runs_scripts;
    unsigned version; /* another one after each change of the tree */
    const char *title;
    const char *refresh; /* where to go at once instead, or NULL */
    struct sheet *sheets;
    bool needs_sheets; /* a script has changed something about them */
    int sheet_count, sheet_file_count; /* the latter are not in the page itself */
    struct picture *pictures[PICTURE_LISTS]; /* see picture.c */
    int picture_count;

    /* For style.c. */
    struct media *media;
    struct layer_reference *layer_references;
    struct entry *other_rules;
    int rule_count;
    int round; /* how often the styles have been found out */

    int zoom;  /* in percent */

    /* The result. */
    int view_width, view_height; /* of the part of the window for it */
    struct box *box;
    int width, height;
    uint32_t background;
    const struct style *canvas; /* that of the element whose background is behind all, or NULL */
    int shadow_reach; /* how far shadows can be seen around their boxes */
    struct content *content; /* the text of it, or NULL if nobody has asked for that yet */
};

struct atom *page_atom(struct page *page, struct text name);
struct atom *tag_name(struct page *page, enum tag tag);
/* Whether there is never anything in such an element. */
bool tag_is_void(enum tag tag);

/* The value of an attribute, or NULL if it is not there. */
const char *node_attribute(const struct node *node, const char *name);
/* The value is copied. If it is NULL, the attribute goes away. */
void node_set_attribute(struct page *page, struct node *node, const char *name, const char *value);

/* Make nodes that are not in the page yet. The list of attributes belongs to the new one, and so
 * does the text. */
struct node *node_new_element(struct page *page, struct atom *name, struct attribute *attributes);
struct node *node_new_text(struct page *page, const char *text, size_t length);
struct node *node_new_comment(struct page *page, const char *text, size_t length);
/* Put a node with all that is in it into another one, before one that is there, or at the end if
 * that is NULL. Returns false if the tree would be too deep. */
bool node_insert(struct page *page, struct node *parent, struct node *node, struct node *before);
void node_remove(struct page *page, struct node *node);
/* What is in a <template> is no part of the page, so it goes into a fragment of its own. */
struct node *node_content(struct page *page, struct node *node);

/* The next node in the order of the file, below `top`. It is NULL after the last one. */
struct node *node_next(const struct node *node, const struct node *top);
/* The next one that is not below this one. */
struct node *node_skip(const struct node *node, const struct node *top);

/* The nearest element with this tag: the node itself, or one that it is in. Or NULL. */
struct node *node_above(struct node *node, enum tag tag);

/* All text below a node, with blanks in a row as one space. */
const char *node_text(struct arena *arena, const struct node *node);

/* For html.c, which finds these in the file. `is_closed` is for <like this/>. */
struct builder;
struct builder *builder_start(struct page *page);
void builder_text(struct builder *builder, const char *text, size_t length);
void builder_open(struct builder *builder, struct atom *name, struct attribute *attributes,
                  bool is_closed);
void builder_close(struct builder *builder, struct atom *name);
void builder_comment(struct builder *builder, const char *text, size_t length);
void builder_finish(struct builder *builder);
/* The same for what goes into an element, or a fragment, that is there already. The result is an
 * element with all of it. */
struct builder *builder_start_part(struct page *page, const struct node *around);
struct node *builder_finish_part(struct builder *builder);
/* Whether we are in an <svg> or <math>, where not all is as it is elsewhere. */
bool builder_is_foreign(const struct builder *builder);

/* --- html.c ---------------------------------------------------------------- */

/* Read an HTML file. `type` is the content type from the server, which can be empty. */
void html_parse(struct page *page, const char *text, size_t length, const char *type);

/* Read a text with tags that a script puts into an element. The result is as for
 * builder_finish_part(). */
struct node *html_parse_part(struct page *page, const struct node *around, const char *text,
                             size_t length);

/* Replace codes such as &amp; by the characters that they stand for. */
struct text html_decode(struct arena *arena, struct text text, bool is_attribute);

/* The code for an entity, such as 38 for "amp", or 0. */
uint32_t entity_code(struct text name);

/* --- values.c, css.c and style.c ------------------------------------------- */

/* Fractions are numbers of 1/1024, so there is no need for floating point. */
typedef int fixed;
#define FIXED_ONE 1024

/* A length after all that is known about the element has been taken into account: a number of
 * pixels, and a part of the size of what contains the element. Both are in 1/64. */
struct size {
    int32_t pixels;
    int16_t percent;
    uint8_t kind;
    uint8_t unused; /* so that all bytes are the same if two sizes are */
};

enum size_kind {
    SIZE_LENGTH,
    SIZE_AUTO,   /* also for `normal` and `none` */
    SIZE_FACTOR, /* for line-height: `pixels` is a factor for the size of the font */
};

#define SIZE_UNIT 64

/* In pixels, where a percentage is one of `whole`. */
int size_in(struct size size, int whole);

/* These have the same order as the words in values.c. */
enum display {
    DISPLAY_NONE, DISPLAY_INLINE, DISPLAY_BLOCK, DISPLAY_INLINE_BLOCK, DISPLAY_LIST_ITEM,
    DISPLAY_TABLE, DISPLAY_INLINE_TABLE, DISPLAY_ROW_GROUP, DISPLAY_HEADER_GROUP,
    DISPLAY_FOOTER_GROUP, DISPLAY_ROW, DISPLAY_CELL, DISPLAY_CAPTION, DISPLAY_COLUMN,
    DISPLAY_COLUMN_GROUP, DISPLAY_FLEX, DISPLAY_INLINE_FLEX, DISPLAY_GRID, DISPLAY_INLINE_GRID,
    DISPLAY_CONTENTS, DISPLAY_FLOW_ROOT,
};
enum position { POSITION_STATIC, POSITION_RELATIVE, POSITION_ABSOLUTE, POSITION_FIXED,
                POSITION_STICKY };
enum float_side { FLOAT_NONE, FLOAT_LEFT, FLOAT_RIGHT };
enum clear { CLEAR_NONE, CLEAR_LEFT, CLEAR_RIGHT, CLEAR_BOTH };
enum overflow { OVERFLOW_VISIBLE, OVERFLOW_HIDDEN, OVERFLOW_CLIP, OVERFLOW_SCROLL, OVERFLOW_AUTO };
enum align { ALIGN_LEFT, ALIGN_RIGHT, ALIGN_CENTRE, ALIGN_JUSTIFY, ALIGN_START, ALIGN_END,
             ALIGN_BLOCK_CENTRE, ALIGN_BLOCK_RIGHT, ALIGN_BLOCK_LEFT };
enum white_space { SPACE_NORMAL, SPACE_NOWRAP, SPACE_PRE, SPACE_PRE_WRAP, SPACE_PRE_LINE,
                   SPACE_BREAK_SPACES };
enum transform { TRANSFORM_NONE, TRANSFORM_UPPERCASE, TRANSFORM_LOWERCASE, TRANSFORM_CAPITALIZE };
enum vertical { VERTICAL_BASELINE, VERTICAL_TOP, VERTICAL_MIDDLE, VERTICAL_BOTTOM, VERTICAL_SUB,
                VERTICAL_SUPER, VERTICAL_TEXT_TOP, VERTICAL_TEXT_BOTTOM, VERTICAL_LENGTH };
enum list_type { LIST_NONE, LIST_DISC, LIST_CIRCLE, LIST_SQUARE, LIST_DECIMAL,
                 LIST_DECIMAL_LEADING_ZERO, LIST_LOWER_ALPHA, LIST_UPPER_ALPHA, LIST_LOWER_LATIN,
                 LIST_UPPER_LATIN, LIST_LOWER_ROMAN, LIST_UPPER_ROMAN };
enum border_style { BORDER_NONE, BORDER_HIDDEN, BORDER_SOLID, BORDER_DASHED, BORDER_DOTTED,
                    BORDER_DOUBLE, BORDER_GROOVE, BORDER_RIDGE, BORDER_INSET, BORDER_OUTSET };
enum flex_direction { FLEX_ROW, FLEX_ROW_REVERSE, FLEX_COLUMN, FLEX_COLUMN_REVERSE };
enum flex_wrap { FLEX_NOWRAP, FLEX_WRAP, FLEX_WRAP_REVERSE };
/* For all properties that arrange what is in a flexible box. Not each of them has all of these. */
enum arrange { ARRANGE_AUTO, ARRANGE_NORMAL, ARRANGE_START, ARRANGE_END, ARRANGE_CENTRE,
               ARRANGE_BETWEEN, ARRANGE_AROUND, ARRANGE_EVENLY, ARRANGE_STRETCH, ARRANGE_BASELINE,
               ARRANGE_FLEX_START, ARRANGE_FLEX_END, ARRANGE_LEFT, ARRANGE_RIGHT,
               ARRANGE_SELF_START, ARRANGE_SELF_END };
/* The properties of grids. They are kept as text until the layout, see grid.c. */
enum grid_part { GRID_COLUMNS, GRID_ROWS, GRID_AREAS, GRID_AUTO_COLUMNS, GRID_AUTO_ROWS,
                 GRID_AUTO_FLOW, GRID_ROW_START, GRID_ROW_END, GRID_COLUMN_START, GRID_COLUMN_END,
                 GRID_PARTS };
/* How a picture gets the size of what it is in. */
enum fit { FIT_FILL, FIT_CONTAIN, FIT_COVER, FIT_NONE, FIT_SCALE_DOWN };
enum repeat { REPEAT_BOTH, REPEAT_NONE, REPEAT_X, REPEAT_Y, REPEAT_SPACE, REPEAT_ROUND };

#define DECORATION_UNDERLINE 1
#define DECORATION_OVERLINE  2
#define DECORATION_THROUGH   4

enum { SIDE_TOP, SIDE_RIGHT, SIDE_BOTTOM, SIDE_LEFT, SIDES };
enum { CORNER_TOP_LEFT, CORNER_TOP_RIGHT, CORNER_BOTTOM_RIGHT, CORNER_BOTTOM_LEFT, CORNERS };
enum clip { CLIP_BORDER, CLIP_PADDING, CLIP_CONTENT, CLIP_TEXT }; /* where the background is */

/* Colours are 0xAARRGGBB, where AA is the opacity. */
#define COLOUR_NONE    0x00000000u /* transparent */
#define COLOUR_CURRENT 0x00000001u /* that of the text */

/* What an element looks like. */
/* Something that the library for SVG files reads, see drawing.c. */
struct drawing {
    const struct drawing *next; /* an older one, maybe of an element around this one */
    int property;
    bool is_opacity;
    struct text value;
};

struct style {
    /* These are inherited by default. */
    uint32_t colour;
    struct size line_height, indent, letter_spacing;
    struct size border_spacing_x, border_spacing_y;
    int font_size; /* in 1/64 pixels */
    uint8_t family, bold, italic;
    uint8_t align, white_space, transform, visibility, break_words;
    uint8_t list_type, list_inside, collapse, caption_bottom;
    bool is_transparent; /* so much that nothing can be seen */
    const struct drawing *drawing; /* what only matters in an <svg>, or NULL */

    /* These are not. */
    uint8_t display, position, floating, clear, overflow, border_box;
    uint8_t decoration, vertical;
    bool is_masked; /* the background is only for a picture, which we cannot show */
    uint8_t border_style[SIDES];
    uint8_t flex_direction, flex_wrap, justify, align_items, align_self, align_content;
    uint8_t justify_items, justify_self;
    uint8_t picture_repeat, picture_fit; /* for the one in the background */
    uint8_t object_fit;                  /* for the content if that is a picture */
    uint8_t background_clip;
    uint32_t background;
    uint32_t border_colour[SIDES];
    struct size width, height, min_width, min_height, max_width, max_height;
    struct size margin[SIDES], padding[SIDES], border_width[SIDES], offset[SIDES];
    struct size raise; /* for VERTICAL_LENGTH */
    struct size row_gap, column_gap, basis;
    struct size picture_x, picture_y, picture_width, picture_height;
    struct size object_x, object_y;
    int aspect; /* the width divided by the height, a fraction, or 0 if it does not matter. It is
                 * negative if the content can have a better one. */
    fixed grow, shrink;
    int z_index, order;
    const char *content; /* for ::before and ::after, or NULL */
    struct picture *picture; /* in the background, or NULL */
    uint32_t veil;           /* a colour of the gradients in the background, or 0 */
    const struct text *layers; /* all of the background, if there are gradients, or NULL */
    const struct text *shadow; /* or NULL. Both of these are only read when they are drawn. */
    struct size radius[CORNERS];
    const struct text *grid[GRID_PARTS]; /* or NULL */

    /* Found out from the above, and from what the element is in. */
    uint32_t behind; /* the colour of the background that the content is on */
    const struct page_font *font;
    const struct variable *variables;
    const struct style *anonymous; /* for boxes that no element has, but that are in this one */
};

struct oklab {
    float lightness, a, b;
};

/* What a declaration does with a property. */
struct value {
    enum value_kind {
        VALUE_WORD,    /* `number` is its index in the list of the property */
        VALUE_LENGTH,  /* `number` is a fraction in the unit */
        VALUE_NUMBER,  /* also a fraction */
        VALUE_COLOUR,
        VALUE_TEXT,
        VALUE_MATH,    /* such as calc(1em + 2px), in `text` */
        VALUE_INHERIT,
        VALUE_INITIAL,
        VALUE_UNSET,
        VALUE_UNPARSED, /* it has var() in it, so it has to be read again for each element */
    } kind;
    enum unit {
        UNIT_PX, UNIT_EM, UNIT_REM, UNIT_EX, UNIT_CH, UNIT_PERCENT, UNIT_VW, UNIT_VH, UNIT_VMIN,
        UNIT_VMAX,
    } unit;
    union {
        int number;
        bool is_oklab; /* for VALUE_COLOUR, whose original components are in lab */
    };
    uint32_t colour;
    union {
        struct text text;
        struct oklab lab;
    };
};

struct declaration {
    struct declaration *next;
    int property;           /* its number, see values.c */
    struct atom *custom;    /* the name of one that starts with --, or NULL */
    bool is_important;
    const char *base; /* what addresses in it are relative to */
    struct value value;

    /* For VALUE_UNPARSED: what it has been the last time, as most elements have the same
     * variables. */
    const struct variable *variables;
    struct declaration *parsed;
    int round;
};

/* A list of declarations that is being put together. */
struct declarations {
    struct arena *arena;
    const char *base; /* what addresses are relative to, or NULL */
    struct declaration *first, **end;
    bool is_important;
};

/* A property that has been defined by the page itself. */
struct variable {
    const struct variable *next;
    const struct atom *name;
    struct text value;
};

/* What lengths can depend on. */
struct context {
    struct page *page;
    int font_size, root_font_size; /* in 1/64 pixels */
};

/* The number of the property with this name, or -1. */
int property_find(struct text name);
int property_count(void);
const char *property_name(int property);
struct text property_word(int property, int index); /* one that it can be, such as "auto" */
bool property_is_inherited(int property);

/* Read the value of a property, which can be one that stands for several, and add what it means to
 * the list. Returns false if it is not valid. */
bool value_parse(struct declarations *list, int property, struct text text);

/* Read a position such as "center", "right 10px top" or "50% 0". A percentage is one of the room that
 * is left. Nothing changes if it is not valid. */
void value_position(struct size *x, struct size *y, struct text text,
                    const struct context *context);

/* Have all pages in this size from now on, in percent. */
void values_zoom(int percent);
/* From the pixels that a page is about to those on the screen, and back. */
int zoomed(int pixels);
int unzoomed(int pixels);

/* Find out what a length is for an element. */
struct size value_size(const struct value *value, const struct context *context);

/* The same for a text. The kind is SIZE_AUTO if it is no size. */
struct size size_parse(struct text text, const struct context *context);

/* Change a style according to a value. */
void style_apply(struct style *style, const struct style *parent, int property,
                 const struct value *value, const struct context *context);

/* What a style is at first, below another one. That can be NULL for the root. */
void style_start(struct style *style, const struct style *parent);

/* Read a colour as in old attributes. Returns false if it is none. */
bool parse_colour(struct text text, uint32_t *colour);

/* Put a colour on another one that is opaque. */
uint32_t blend(uint32_t above, uint32_t below);
struct oklab srgb_to_oklab(uint32_t colour);
uint32_t oklab_to_srgb(struct oklab lab, double alpha);

/* The parts of which style sheets consist. */
struct token {
    enum token_type {
        TOKEN_END, TOKEN_SPACE, TOKEN_NAME, TOKEN_FUNCTION, TOKEN_AT, TOKEN_HASH, TOKEN_STRING,
        TOKEN_URL, TOKEN_NUMBER, TOKEN_PERCENT, TOKEN_DIMENSION, TOKEN_OTHER,
    } type;
    char c;            /* for TOKEN_OTHER */
    struct text text;  /* the name, the string or the unit */
    fixed number;
    double decimal;    /* original precision, for colour components */
    bool is_integer;
    const char *start; /* where it is */
};

struct scanner {
    const char *at, *end;
    struct arena *arena; /* for names with special characters */
};

struct token css_next(struct scanner *scanner);
/* Go to the end of what has been opened by the last token, which is after the bracket that closes
 * it. Returns what is inside. */
struct text css_skip_block(struct scanner *scanner);

/* Get the next part of a text with several values, such as "2px" in "2px 2px red". Returns false at
 * the end, or if it is none. */
bool value_next(struct scanner *scanner, struct value *value);

/* Read declarations, such as in the attribute `style`. Addresses are relative to `base`. */
struct declaration *css_declarations(struct page *page, struct arena *arena, struct text text,
                                     const char *base);

/* Look for sheets that a sheet imports, and put them before it. */
void css_find_imports(struct page *page, struct sheet *sheet);

/* Put a sheet into the list of the page before another one, or at the end if that is NULL. */
struct sheet *page_add_sheet(struct page *page, struct sheet *before);

/* Read all style sheets, and forget what has been read before. */
void css_parse_sheets(struct page *page);

/* Read a list of selectors that a script looks for. Returns NULL if it is not valid. The result is
 * only there until the next call. */
const struct selector *css_read_selectors(struct page *page, struct text text);
void css_forget_selectors(void); /* as the page is closed */
/* Whether one of them fits an element. `scope` is where ":scope" is, or NULL. */
bool selector_matches(const struct node *node, const struct selector *list,
                      const struct node *scope);
/* Whether a condition such as "(max-width: 600px)" is true now. */
bool media_matches(struct page *page, struct text text);

/* Find out the style of all elements for the width of the window. */
void style_page(struct page *page);

/* The style sheet for all pages, in defaults.c. */
extern const char default_sheet[];
/* This is added for old pages. */
extern const char old_sheet[];
/* And this for those with scripts. */
extern const char script_sheet[];

/* --- page.c ---------------------------------------------------------------- */

/* Read a page. The style sheets that it needs are in its list, but maybe not loaded yet. Returns
 * NULL if there is not enough memory. */
struct page *page_open(const char *text, size_t length, const char *type, const char *address);
void page_close(struct page *page);

/* A script has put these nodes into the page, with all that is in them, or has changed them. */
void page_use_nodes(struct page *page, struct node *top);
void page_use_node(struct page *page, struct node *node); /* without those in it */
void page_find_title(struct page *page);
/* Look again which style sheets there are. Those that are already known are kept. */
void page_find_sheets(struct page *page);

/* Set the text of a style sheet that has been loaded, and look for others that it needs. */
void page_load_sheet(struct page *page, struct sheet *sheet, const char *text, size_t length);

/* --- boxes.c and layout.c -------------------------------------------------- */

enum box_type {
    BOX_BLOCK,     /* contains blocks, or lines if `has_lines` */
    BOX_INLINE,    /* a part of a line, such as <b> */
    BOX_TEXT,
    BOX_BREAK,     /* <br> */
    BOX_CONTROL,   /* a field in a form */
    BOX_TABLE,     /* contains captions, row groups and rows */
    BOX_ROW_GROUP,
    BOX_ROW,
    BOX_FLEX,
    BOX_GRID,
    BOX_PICTURE,   /* an <img> that has been loaded, or whose size is known */
};

/* A place that something takes up. At first, positions are relative to the box that contains it,
 * but those in lines to the one with the lines. In the end they are positions on the page. */
struct box {
    enum box_type type;
    bool is_inline;   /* it is in a line, but not split, as with inline-block */
    bool is_floating, is_absolute;
    bool is_cell, is_caption, is_header, is_footer;
    bool has_lines;   /* there is text, and not blocks */
    bool is_anonymous;
    bool ignores_size; /* `width` and so on are not for this kind of box */
    bool is_measured, collapses;
    uint8_t marker_type; /* see below */
    const struct style *style;
    struct node *node; /* or NULL if there is no element for just this box */
    struct box *parent, *first, *last, *next;
    struct text text; /* for BOX_TEXT */
    int raise; /* for what is in lines: how far up from the line it is... */
    int drop;  /* ...and how far it is moved down from there, without room for it */

    /* What follows is not even there for a text. */
    int x, y, width, height; /* with padding and borders, but without margins */
    int margin[SIDES], border[SIDES], padding[SIDES];
    int row_span, column_span;
    struct text marker; /* for a list, either a text or `marker_type`, from enum list_type */

    int min_content, max_content; /* the least width with nothing cut off, and the most useful */
    int inner_height; /* of the content if it is known before the layout, or -1 */
    int baseline;     /* of the last line, or -1 if there is none */
    int first_baseline;
    int above, below; /* the margin at the bottom that is left for others, positive and negative */
    int laid_width, laid_height; /* for which the layout has been done, or -1 */

    int item_count;
    struct item *items; /* what the lines are made of */
    struct line *lines;
    struct table *table;
    struct area bounds; /* with all that is in it, for drawing */
};

#define TEXT_BOX_SIZE offsetof(struct box, x)

/* A part of a line. */
struct fragment {
    struct fragment *next;
    struct box *box; /* a text, an inline box, or one that is in the line as a whole */
    struct text text;
    int x, y, width, height; /* for text, y is the baseline */
    bool is_start, is_end;   /* for an inline box that is split up */
    const struct run *run;   /* where it is in the text of the page, or NULL. See extract.c. */
};

struct line {
    struct line *next;
    int y, height, baseline;
    struct fragment *first, *last;
    bool has_break; /* it ends here because the page wants that */
};

struct item {
    enum item_type {
        ITEM_TEXT, ITEM_SPACE, ITEM_BREAK, ITEM_BOX, ITEM_OPEN, ITEM_CLOSE, ITEM_FLOAT,
        ITEM_ABSOLUTE,
    } type : 8;
    bool can_break;   /* a new line can start here */
    bool can_split;   /* it can be split if there is no other way */
    bool is_placed;   /* for a box at the side */
    int width;
    struct box *box;
    struct text text;
};

/* Boxes at the sides, which the text flows around. Positions are relative to `root`. */
struct flow {
    struct floating *first;
    int count;
    int last_top; /* no other can be further up than this */
};

/* Make the boxes for a page. */
void boxes_build(struct page *page);
/* Whether a text is only blanks that have no meaning between blocks. */
bool box_is_blank(const struct box *box);

/* Do all that is needed to draw a page in this size. */
void page_layout(struct page *page, int width, int height);

/* Memory until the next layout. */
void *layout_get(size_t size);
/* What lengths depend on in an element with this style. */
struct context layout_context(const struct style *style);

/* For the parts of the layout. Widths and heights are those of whole boxes, without margins. */

/* Where the content of a box is, on the page. */
struct area box_content(const struct box *box);
/* Find out the margins, borders and padding of a box in something of this width. */
void box_edges(struct box *box, int container);
/* What is on both sides of the content, but not the margins. */
int box_extra_width(const struct box *box);
int box_extra_height(const struct box *box);
/* The width of a box, if there is so much room for it. `available` is without the margins. With
 * `shrink`, it is only as wide as needed. */
int box_choose_width(struct box *box, int container, int available, bool shrink);
/* The width that has been asked for, or -1. */
int box_wanted_width(const struct box *box, int container);
int box_wanted_height(const struct box *box);
int box_limit_width(const struct box *box, int container, int width);
int box_limit_height(const struct box *box, int height);
/* Find out `min_content` and `max_content`, which are without margins. */
void box_measure(struct box *box);
/* What `min_content` would be if the page did not give the box a width. */
int box_least_content(struct box *box);
/* Find out where everything in a box goes, and so its height, unless that is given and not -1. */
void box_layout(struct box *box, int width, int height, struct flow *flow, int flow_x, int flow_y);
/* The same for one with a flow of its own. */
void box_layout_alone(struct box *box, int width, int height);
/* Move everything in a box down. */
void box_shift_content(struct box *box, int distance);
/* Whether it is that of <html> or <body>. What does not fit into it is never cut off below, as one
 * can scroll there. */
bool box_is_page(const struct box *box);
/* Whether boxes at the sides of what is around it have no effect in this one. */
bool box_is_separate(const struct box *box);

/* The room between the boxes at the sides, for `height` pixels from `y`, in *left and *right. */
void flow_room(const struct flow *flow, int y, int height, int *left, int *right);
/* The next position below `y` where there is more room, or `y`. */
int flow_next(const struct flow *flow, int y);
/* The position below those that `clear` is about, but at least `y`. */
int flow_clear(const struct flow *flow, enum clear clear, int y);
/* Put a box at a side, not above `y`, and do its layout. The position is relative to the flow. */
void flow_add(struct flow *flow, struct box *box, int y, int left, int right);

/* lines.c */
void lines_measure(struct box *box);
/* Returns the height. `x` and `y` are where the lines start in the box. */
int lines_layout(struct box *box, int x, int y, int width, struct flow *flow, int flow_x,
                 int flow_y);

/* tables.c. They also return the height. */
void table_measure(struct box *box);
int table_layout(struct box *box, int width, int height);
/* The part of a table without its captions, relative to the box. */
void table_frame(const struct box *box, int *y, int *height);

/* flex.c */
void flex_measure(struct box *box);
int flex_layout(struct box *box, int width, int height);
/* These are also for grids: the children in the order in which they are shown, */
struct box **box_sorted_children(struct box *box, int *count);
/* how far from the start something is if there is more room than it needs, */
int align_offset(enum arrange align, int free);
/* how much room is at the start of several things, and between them, */
void arrange_room(enum arrange arrange, bool is_reversed, int free, int count, int *start,
                  int *between);
/* and the layout of a box in another height, now that it is known. */
void box_stretch(struct box *box, int width, int height);

/* grid.c */
void grid_measure(struct box *box);
int grid_layout(struct box *box, int width, int height);

/* --- picture.c ------------------------------------------------------------- */

struct picture {
    struct picture *next; /* in the same list of the page */
    uint32_t hash;
    const char *address; /* this can be a data: address with the picture itself */
    enum { PICTURE_NEW, PICTURE_LOADING, PICTURE_READY, PICTURE_FAILED } state;
    int width, height; /* or 0 if they are not known yet */
    bool lacks_size;   /* only the proportions are known, so it gets as wide as possible */

    /* What is kept of it, which can be smaller by `factor`. Colours are 0xAARRGGBB, where the
     * three parts are already multiplied by the opacity. */
    uint32_t *pixels;
    int stored_width, stored_height, factor;
    bool is_opaque;
    bool is_reduced_always; /* it is too large to be kept as it is */
    bool is_drawing;        /* it is loaded again for another size, so that it is always sharp */
    bool is_wanted;         /* a script waits for it, so it does not matter where it is */
    bool is_known;          /* the scripts have been told that it is there, or will not come */

    /* For one that moves: what changes from one frame to the next, as in picture_file.h. This is in
     * the same memory as the pixels, which are always those of the current frame. */
    const uint8_t *changes, *next_change;
    int change_count, rounds;
    int frame, round;     /* the current ones, from 0 on */
    uint64_t change_time; /* when the next change is, or 0 if that is not known yet */
    struct area place;    /* where it can be seen, on the page */

    /* How large it is on the page, and how far away from what can be seen, or INT32_MAX. */
    int used_width, used_height, distance;
};

/* Get the picture with an address. Returns NULL if there are too many. */
struct picture *page_picture(struct page *page, struct text address);
/* Whether we can show files of this type. */
bool is_picture_type(struct text type);
/* Find out which one an element shows. */
void picture_find(struct page *page, struct node *node);
/* Make pictures of all <svg> in the page, for which the styles have to be known. See drawing.c. */
void drawings_find(struct page *page);
/* Whether there is a box for it, and not a text in its place. */
bool picture_is_shown(const struct node *node);

/* The size of the content of a BOX_PICTURE if the page does not give it. */
int picture_width(const struct box *box);
int picture_height(const struct box *box, int content_width);

/* Where a picture of this size goes in an area. It can be larger than that. */
struct area picture_fit(enum fit fit, struct size x, struct size y, int width, int height,
                        struct area area);
/* The same for the first of those in the background. */
struct area picture_tile(const struct style *style, struct area area);
/* The same for a gradient, which has no size of its own. */
struct area gradient_tile(const struct style *style, struct area area);
/* Find out where the tiles are that cover the area that is drawn: the first and the end, in steps of
 * the size of the tile. */
struct area tile_range(struct area tile, enum repeat repeat);

/* Find out which pictures are where, if this part of the page can be seen. */
void pictures_look(struct page *page, int top, int height);
/* The one that should be loaded next, or NULL. */
struct picture *pictures_next(struct page *page, int most_distance);
/* Keep less of those that are shown much smaller than they are. */
void pictures_reduce(struct page *page);
/* Show the next frames of those that move and can be seen, if it is time for that. `moved` is called
 * for each area of the page that has changed. Returns whether there are any that move. */
bool pictures_move(struct page *page, uint64_t now, void (*moved)(struct area area));
/* Use the data of a picture that has been loaded. This takes over the memory. */
void picture_take(struct picture *picture, const struct decoded *decoded, void *data);
/* Forget those that are at least so far away. Returns whether there were any. */
bool pictures_drop(struct page *page, int distance);
/* Keep its size for the next time that a page has it. */
void picture_remember(const struct picture *picture);
void pictures_free(struct page *page);

/* --- effects.c ------------------------------------------------------------- */

/* The radii of round corners, in both directions. */
struct radii {
    float x[CORNERS], y[CORNERS];
};

/* Find out those of a box. Returns false if no corner is round. */
bool radii_find(const struct style *style, struct area area, struct radii *radii);
/* The same inside of its borders. */
struct radii radii_inside(const struct radii *radii, const int borders[SIDES]);

/* While something is drawn that must not be seen outside of round corners: what was there before. */
struct rounding {
    struct area area;
    struct radii radii;
    struct area corners[CORNERS]; /* as far as they can be seen */
    uint32_t *before;             /* or NULL if there is nothing to do */
};

void rounding_start(struct rounding *rounding, struct area area, const struct radii *radii);
void rounding_end(struct rounding *rounding);

/* Draw borders with round corners. The colours are opaque, or 0 for a side that has none. */
void draw_round_borders(struct area area, const struct radii *radii, const int widths[SIDES],
                        const uint32_t colours[SIDES]);

/* Draw the shadows that are around a box, or those inside of the area within its borders. `radii` can
 * be NULL. */
void draw_shadows(const struct style *style, struct area area, const struct radii *radii,
                  bool is_inside);
int shadow_reach(const struct style *style);

/* Cut off the next layer of a background or shadow, which ends with a comma. */
struct text next_layer(struct text *rest);
/* Find a gradient in a layer, such as linear-gradient(...). Returns false if there is none. */
bool gradient_find(struct text layer, struct text *gradient);
/* Fill the area with a gradient, and repeat it in everything that is drawn if it is smaller. */
void draw_gradient(const struct style *style, struct text gradient, struct area tile,
                   enum repeat repeat);

/* --- controls.c ------------------------------------------------------------ */

#define MAX_TEXT_AREA 8192

/* Something in a form that the user can change. */
struct control {
    enum control_type {
        CONTROL_FIELD,
        CONTROL_PASSWORD,
        CONTROL_TEXT_AREA,
        CONTROL_CHECK_BOX,
        CONTROL_RADIO,
        CONTROL_SELECT,
        CONTROL_BUTTON, /* its box is like that of any other element */
        CONTROL_HIDDEN,
    } type;
    bool is_checked;
    bool is_disabled;
    bool is_changed; /* by the user or a script, so the attributes do not matter any more */
    struct text_field *field; /* for a field or password */
    char *text;               /* for a text area, with MAX_TEXT_AREA bytes */
    int length, cursor, scroll;
    struct node *chosen; /* the option of a select */
};

/* Find the controls in a new page. */
void controls_start(struct page *page);
/* The same for one element, if it is one of them, and what follows from its attributes and from
 * what is in it. A script can have changed these. */
void control_update(struct page *page, struct node *node);
/* The text in it, or that of its choice. It is there until the next change or layout. */
struct text control_text(struct page *page, const struct node *node);
void control_set_text(struct page *page, struct node *node, const char *text);
/* Choose one of several, so the others are not. */
void control_choose(struct page *page, struct node *node);
/* Go back to what the page had at first. */
void controls_reset(struct page *page, struct node *form);

/* The size of the content if the page does not say anything else. */
void control_size(const struct node *node, int *width, int *height);
/* Where the line of its text is in this height, or -1 if there is none. */
int control_baseline(const struct node *node, int height);
void control_draw(const struct node *node, struct area area, bool has_focus);
/* Handle a key or a click. Both return whether something has changed. */
bool control_key(struct node *node, const struct key *key);
bool control_click(struct page *page, struct node *node, struct area area,
                   const struct pointer *pointer);
/* Insert a text, such as from the clipboard. */
void control_insert(struct node *node, const char *text, size_t length);

/* The form that it belongs to, or NULL. */
struct node *control_form(struct page *page, struct node *node);

/* Whether keys go to it. */
bool control_takes_text(const struct node *node);
/* The next one that takes text, or the first one after the last. It is NULL if there is none. */
struct node *control_next(struct page *page, struct node *node);
/* The control that a label is for, or NULL. */
struct node *control_of_label(struct page *page, struct node *label);

/* The options of a select, counted from 0. */
struct node *select_option(struct node *select, int index);
void option_text(const struct node *option, char *text, size_t size);

/* What to load when a form is sent. */
struct submission {
    char address[URL_SIZE];
    char *form; /* what the server gets, or NULL if all is in the address */
    size_t form_length;
};

/* Put it together. `button` is the one that was used, or NULL. Returns NULL, or what is wrong. The
 * memory for `form` is from malloc(). */
const char *form_submit(struct page *page, struct node *form, struct node *button,
                        struct submission *submission);

/* --- paint.c --------------------------------------------------------------- */

/* Whether what is in a box cannot be seen outside of it, and where its inside is. */
bool box_clips(const struct box *box);
struct area box_inside(const struct box *box);

/* Draw the page, as far as it is within the area that can be drawn on. `focus` is a control. */
void page_draw(const struct page *page, const struct node *focus);

/* What is at a position. The node is NULL if there is nothing. */
struct node *page_find(const struct page *page, int x, int y);

/* Where the element with this id or name starts, or -1. */
int page_position(const struct page *page, const char *name);
/* An element of what can be seen, or NULL. It should stay where it is if the layout changes. */
struct node *page_anchor(const struct page *page, int top, int height);

/* --- extract.c ------------------------------------------------------------- */

/* Positions in the text of a page, in bytes. */
struct range {
    size_t start, end;
};

/* A piece of the text that is in one place. */
struct run {
    struct fragment *part;
    size_t start;
};

/* All text that can be seen on a page. It is there until the next layout, or until that of another
 * page is needed. */
struct content {
    char *text;
    size_t length;
    uint32_t hash; /* to find out whether it has changed */
    struct run *runs;
    int run_count;

    /* What paint.c shows in other colours. */
    struct range *matches;
    int match_count, current; /* one of them, or -1 */
    struct range selection;
};

/* These two have to be used below with_memory(). Get the text of a page. The result is NULL if there
 * has been no layout. */
struct content *content_get(struct page *page);
/* Look for a text, where upper and lower case do not matter, and set `matches`. */
void content_find(struct page *page, const char *wanted);

/* The position in the text that is closest to one on the page, and the other way round. */
size_t content_position(const struct content *content, int x, int y);
struct area content_area(const struct content *content, size_t position);
/* The word at a position, which can be empty. */
struct range content_word(const struct content *content, size_t position);
/* How wide the first bytes of a part of a line are. */
int fragment_width(const struct fragment *part, size_t length);

/* --- store.c --------------------------------------------------------------- */

/* Read a file of up to `most` bytes. Returns memory from malloc(), with a terminator, or NULL. */
char *file_read(const char *path, size_t most, size_t *length);
/* Write a file, which is never there in part. Returns 0 or an error. */
int file_write(const char *path, const char *data, size_t length);

/* --- bookmarks.c ----------------------------------------------------------- */

/* They are links in a page in the directory of the user. Get its address. */
void bookmarks_address(char address[URL_SIZE]);
/* Make that page if it is not there yet. */
void bookmarks_create(void);
bool bookmarks_have(const char *address);
/* These two return 0 or an error. */
int bookmarks_add(const char *address, const char *title);
int bookmarks_remove(const char *address);
/* Whether the file is another one than the last time. */
bool bookmarks_changed(void);

/* --- cookies.c ------------------------------------------------------------- */

/* For the process with the window. Before they are used: see whether another window has changed
 * them. */
void cookies_update(void);
/* All of them as a text, from malloc(), or NULL. */
char *cookies_write(size_t *length);
/* Take a new one in the same form, which is changed for that, and write it to the files later. */
void cookies_take(char *text);
void cookies_save(void);
int cookies_count(void);
void cookies_clear(void);
/* For the scripts of a page with this address. */
void cookies_for_script(const char *address, char text[MAX_COOKIES_SENT]);
void cookies_from_script(const char *address, const char *text);

/* For the process that gets a file. First take the text with all of them, which is changed for that,
 * and then say what the file is for: a part of this page, or something that it has sent us to, in
 * which case the address can be empty. `changed` gets each new cookie as a text. */
void cookies_read(char *text);
void cookies_start(const char *page, bool is_part, void (*changed)(const char *line));
/* These two are for http.h. */
void cookies_get(const char *address, bool with_form, char text[MAX_COOKIES_SENT]);
void cookies_set(const char *address, const char *text, int64_t server_time);

/* --- loader.c and fetch.c -------------------------------------------------- */

/* The other process writes such parts to a pipe, each followed by `length` bytes. */
struct part {
    enum part_type {
        PART_ADDRESS, /* where the file was in the end */
        PART_TYPE,    /* its content type, which can be empty */
        PART_STATUS,  /* the answer of the server, as a text */
        PART_STATUS_TEXT,
        PART_HEADERS, /* filtered field lines for a script request */
        PART_HTTP_FAILURE, /* the HTTP stage and error detail, for diagnostics */
        PART_COOKIE,  /* a new one, as in cookies.c */
        PART_NO_MEMORY, /* a problem too, but it could work later */
        PART_PICTURE, /* a struct decoded. The data are the colours then, and the changes. */
        PART_DATA,
        PART_PROBLEM, /* what has gone wrong. This is the last one, or... */
        PART_END,     /* ...this one */
    } type;
    uint32_t length;
};

/* What this process gets as its input: this, the address, that of the page that it is a part of or
 * that has sent us there, which can be empty, the cookies and the form. For a picture, there is no
 * form, but the address can be a data: address of any length. */
struct order {
    uint32_t address_length, page_length, cookies_length, form_length;
    uint32_t method_length, headers_length;
    unsigned request_flags;
    bool has_form;
    bool is_part; /* of the page */
    bool is_picture;
    bool trace;
    int width, height; /* how large the picture will be shown, or 0 */
};

#define SCRIPT_BODY_MAX (1u << 20)
#define SCRIPT_HEADERS_MAX 8192
#define SCRIPT_METHOD_MAX 32

enum request_flags { REQUEST_SAME_ORIGIN = 1, REQUEST_OMIT_COOKIES = 2,
                     REQUEST_INCLUDE_COOKIES = 4, REQUEST_REFUSE_REDIRECT = 8 };

struct script_request {
    const char *method, *headers;
    const void *body;
    size_t length;
    unsigned flags;
};

/* A file that is being loaded, or has been. */
struct transfer {
    int process;
    int fd; /* or -1 if nothing more comes from there */
    char address[URL_SIZE];
    char type[128];
    uint32_t status;
    char problem[512]; /* or empty */
    char *data;
    size_t length, room;
    size_t received;
    size_t body_limit;
    struct decoded picture; /* for a picture. `width` is 0 before it is there. */
    bool lacks_memory;
    bool is_done;

    unsigned trace_id;
    uint64_t trace_started;
    const char *trace_kind;
    char http_failure[256];

    /* What is being read. */
    char *cookie; /* as much as there is of it, or NULL */
    char *headers;
    bool headers_ready;
    char status_text[128];
    struct part part;
    size_t part_read; /* also of the structure itself */
};

/* Start to load a file: http://, https:// or file://. `page` is the address of the page that has
 * sent us there, or NULL if it was the user. */
void transfer_start(struct transfer *transfer, const char *address, const char *form,
                    size_t form_length, const char *page);
/* The same for a part of a page. For a picture, the data are the colours, and then the changes. */
void transfer_start_sheet(struct transfer *transfer, const char *address, const char *page);
void transfer_start_script(struct transfer *transfer, const char *address, const char *page);
void transfer_start_request(struct transfer *transfer, const char *address, const char *page,
                            const struct script_request *request);
void transfer_start_picture(struct transfer *transfer, const char *address, int width, int height,
                            const char *page);
/* Read what there is. This waits if there is nothing yet. */
void transfer_read(struct transfer *transfer);
/* Do not wait for the rest. */
void transfer_stop(struct transfer *transfer);
/* Stop it if it is not done yet, and free the memory. */
void transfer_clear(struct transfer *transfer);

/* The main function of the other process. */
int fetch(void);
bool script_http_open(struct http *http, const char *address, const char *page,
                      const struct script_request *script);
const char *script_http_headers(void);

/* Opt-in diagnostics to stderr. Only the address path is shown for web URLs. */
extern bool browser_trace;
void trace_address(const char *address, char *text, size_t size);

/* --- script.c and events.c ------------------------------------------------- */

/* Whether the user wants that pages can run scripts. */
bool scripts_are_on(void);
void scripts_switch(bool is_on);

/* Scripts can use this part of the stack, which has to end where that of the process starts. */
void scripts_set_stack(char *start, char *end);

/* The page is there, so run those scripts that do not have to be loaded. If there are any, they
 * stay until scripts_close(), which has to come before page_close(). */
void scripts_open(struct page *page);
void scripts_close(void);
/* Whether one is running, so nothing must be closed now. */
bool scripts_are_running(void);

/* A script that is in a file of its own. */
struct script;
/* The next one to load, or NULL. */
struct script *scripts_next(void);
const char *script_address(const struct script *script);
/* It is not being loaded any more, but could be again. */
void script_not_loaded(struct script *script);
/* None of those that are not there yet will come. */
void scripts_load_no_more(void);
/* It is there, or it will not come if the text is NULL. */
/* Takes ownership of the source, or NULL if the load failed. */
void script_loaded(struct script *script, char *text, size_t length);
/* Whether some are still to be loaded or run. */
bool scripts_are_missing(void);

/* To be called many times a second as long as this returns true. */
bool scripts_step(void);
/* Nothing is being loaded any more. */
void scripts_all_loaded(void);

/* Run the text after "javascript:" in an address. */
void script_run_address(const char *address);

/* Tell the scripts that something has happened to an element, or to the window if that is NULL.
 * These return false if a script does not want that what usually follows happens. */
#define EVENT_GOES_UP          1 /* also to what the element is in */
#define EVENT_CAN_BE_PREVENTED 2
#define EVENT_FOR_DOCUMENT     4
bool event_simple(const char *type, struct node *node, int flags);
/* The position is on the page. `related` is the element that the pointer comes from or goes to. */
bool event_pointer(const char *type, struct node *node, int flags, const struct pointer *pointer,
                   int x, int y, struct node *related);
bool event_key(const char *type, struct node *node, const struct key *key);
/* Tell each <img> with this picture that it is there, or will not come. */
void event_picture(const struct picture *picture);
/* Whether any script wants to know where the pointer is. */
bool events_follow_mouse(void);

/* --- main.c ---------------------------------------------------------------- */

/* What scripts can do with the window. None of these closes the page, as scripts are still running:
 * what would do that is done later. */

/* The page looks different now, so there has to be a layout before it is used. */
void browser_changed(void);
/* The same if everything stays where it is. */
void browser_redraw(void);
/* Do the layout if it is needed. */
void browser_layout(void);
void browser_title_changed(void);
/* These nodes are about to leave the page. */
void browser_forget(const struct node *top);

/* Where the page is scrolled to, in pixels of the screen. */
void browser_position(int *x, int *y);
void browser_scroll(int x, int y);

/* Go to an address. With `replaces`, one cannot go back from there to this page. */
void browser_go(const char *address, bool replaces);
void browser_go_by(int steps); /* in the history, where 0 loads the page again */
int browser_history_length(void);
/* A number for where we are in the history. It is the same again after going back there. */
int browser_entry(void);
/* Only show another address for the same page. */
void browser_set_address(const char *address, bool replaces);

struct node *browser_focus(void);
void browser_set_focus(struct node *node); /* or NULL */
/* Do what a click on an element does. */
void browser_click(struct node *node);
void browser_send(struct node *form, struct node *button);

enum question { QUESTION_ALERT, QUESTION_CONFIRM, QUESTION_PROMPT };
/* Ask the user something, and wait for the answer. Returns false if that is no. */
bool browser_ask(enum question question, const char *message, const char *input,
                 char answer[NAME_MAX + 1]);
void browser_tell(const char *text); /* in the status bar */
/* A picture that a script waits for has to be loaded. */
void browser_want_pictures(void);
