#include "browser.h"

/*
 * Drawings in the page itself, with <svg>. Each of them is written out as a file of its own,
 * together with what the style sheets of the page say about its parts. So it can be shown like a
 * picture that the page refers to.
 */

#define MAX_TEXT  (4 << 20) /* larger ones are left out */
#define MAX_PARTS 200       /* of other drawings that one refers to */

static struct {
    struct page *page;
    const struct node *root;
    const struct node *parts[MAX_PARTS];
    int part_count;
} drawing;

static struct output file; /* its memory is kept for the next one */

/* Like put_escaped(), but also for an address, where % has a meaning. */
static void put_safe(const char *text, size_t length)
{
    size_t start = 0;
    for (size_t i = 0; i <= length; i++) {
        if (i < length && text[i] != '%')
            continue;
        put_escaped(&file, text + start, i - start);
        if (i < length)
            put_text(&file, "%25");
        start = i + 1;
    }
}

/* --- Parts of other drawings --------------------------------------------------- */

static bool is_inside(const struct node *node, const struct node *other)
{
    while (node && node != other)
        node = node->parent;
    return node;
}

static void need_part(struct text name)
{
    const struct atom *id = page_atom(drawing.page, name);
    const struct node *node = id->round == drawing.page->round ? id->element : NULL;
    if (!node || is_inside(node, drawing.root) || is_inside(drawing.root, node) ||
        drawing.part_count == MAX_PARTS)
        return;
    for (int i = 0; i < drawing.part_count; i++) {
        if (is_inside(node, drawing.parts[i]))
            return;
    }
    drawing.parts[drawing.part_count++] = node;
}

/* Look for names such as in "#name" and "url(#name)". */
static void find_names(struct text value, bool is_address)
{
    value = text_trim(value);
    if (is_address && value.length > 1 && value.start[0] == '#')
        need_part((struct text){ value.start + 1, value.length - 1 });
    for (size_t i = 4; i < value.length && !is_address; i++) {
        if (value.start[i] != '#' ||
            (value.start[i - 1] != '(' && value.start[i - 1] != '"' && value.start[i - 1] != '\''))
            continue;
        size_t end = ++i;
        while (end < value.length && value.start[end] != ')' && value.start[end] != '"' &&
               value.start[end] != '\'')
            end++;
        if (end > i)
            need_part((struct text){ value.start + i, end - i });
        i = end;
    }
}

/* --- Elements ------------------------------------------------------------------------ */

static void put_declaration(const char *name, const char *value)
{
    put_text(&file, name);
    put_text(&file, ":");
    put_text(&file, value);
    put_text(&file, ";");
}

/* Write what the page says about the element, which counts more than its attributes. `known` is the
 * style that it would have without that, or NULL. */
static void put_style(const struct node *node, const struct style *known)
{
    static const char *const families[] = { [FAMILY_SERIF] = "serif", [FAMILY_SANS] = "sans-serif",
                                            [FAMILY_MONO] = "monospace" };
    const struct style *style = node->style;
    const char *own = node_attribute(node, "style");
    char text[32];
    if (!style && !own)
        return;
    put_text(&file, " style=\"");
    if (own) {
        put_safe(own, strlen(own));
        put_text(&file, ";");
        find_names((struct text){ own, strlen(own) }, false);
    }
    /* The last one of a kind counts, but the first one in the list is that of the innermost element.
     * So they are written in the other direction. */
    const struct drawing *last = known ? known->drawing : NULL, *end = last;
    const struct style *around = known || !node->parent ? NULL : node->parent->style;
    const struct drawing *inherited = around ? around->drawing : NULL; /* the newest one */
    for (; style && style->drawing != end; end = last) {
        for (last = style->drawing; last->next != end; last = last->next)
            ;
        bool is_inherited = inherited; /* then an attribute counts more */
        if (last == inherited)
            inherited = NULL;
        if (is_inherited && node_attribute(node, property_name(last->property)))
            continue;
        if (!known && !property_is_inherited(last->property) &&
            (is_inherited || !last->is_opacity))
            continue;
        put_text(&file, property_name(last->property));
        put_text(&file, ":");
        put_safe(last->value.start, last->value.length);
        put_text(&file, ";");
        find_names(last->value, false);
    }
    if (style && (!known || known->colour != style->colour)) {
        snprintf(text, sizeof(text), "#%06x", style->colour & 0xFFFFFF);
        put_declaration("color", text);
    }
    if (style && (!known || known->font_size != style->font_size)) {
        int size = (int)((int64_t)style->font_size * 10000 / SIZE_UNIT / drawing.page->zoom);
        snprintf(text, sizeof(text), "%d.%02dpx", size / 100, size % 100);
        put_declaration("font-size", text);
    }
    if (style && (!known || known->family != style->family))
        put_declaration("font-family", families[style->family]);
    if (style && (known ? known->bold != style->bold : style->bold))
        put_declaration("font-weight", style->bold ? "bold" : "normal");
    if (style && (known ? known->italic != style->italic : style->italic))
        put_declaration("font-style", style->italic ? "italic" : "normal");
    if (style && known && known->visibility != style->visibility)
        put_declaration("visibility", style->visibility ? "hidden" : "visible");
    put_text(&file, "\"");
}

static bool starts_with(const char *text, const char *word)
{
    return strncmp(text, word, strlen(word)) == 0;
}

/* Write a tag without its end. */
static void open_element(const struct node *node, const struct style *known)
{
    bool is_root = node == drawing.root;
    put_text(&file, "<");
    put_text(&file, node->name->text);
    for (const struct attribute *a = node->attributes; a; a = a->next) {
        const char *name = a->name->text;
        if (strcmp(name, "style") == 0 || strcmp(name, "class") == 0 ||
            starts_with(name, "data-") || starts_with(name, "aria-") || starts_with(name, "on") ||
            starts_with(name, "xmlns") || (is_root && strcmp(name, "id") == 0))
            continue;
        put_text(&file, " ");
        put_text(&file, name);
        put_text(&file, "=\"");
        put_safe(a->value, strlen(a->value));
        put_text(&file, "\"");
        find_names((struct text){ a->value, strlen(a->value) },
                   strcmp(name, "href") == 0 || strcmp(name, "xlink:href") == 0);
    }
    if (is_root && !node_attribute(node, "viewbox")) { /* then it is not fitted into the area */
        char zoom[40];
        snprintf(zoom, sizeof(zoom), " data-zoom=\"%d\"", drawing.page->zoom);
        put_text(&file, zoom);
    }
    put_style(node, known);
}

static bool is_needed(const struct node *node)
{
    static const char *const others[] = { "title", "desc", "metadata", "script", "style",
                                          "foreignobject", "animate", "animatetransform", "set" };
    if (!node->name)
        return strcmp(node->parent->name->text, "text") == 0 ||
               strcmp(node->parent->name->text, "tspan") == 0 || node->parent->tag == TAG_A;
    for (size_t i = 0; i < sizeof(others) / sizeof(others[0]); i++) {
        if (strcmp(node->name->text, others[i]) == 0)
            return false;
    }
    return !node->style || node->style->display != DISPLAY_NONE;
}

static void put_end(const struct node *node)
{
    put_text(&file, "</");
    put_text(&file, node->name->text);
    put_text(&file, ">");
}

/* Write an element with all that is in it. That of the drawing itself is not closed. */
static void put_element(const struct node *top)
{
    const struct node *node = top;
    for (;;) {
        bool has_more = false;
        if (node == top || is_needed(node)) {
            if (!node->name) {
                put_safe(node->text, node->length);
            } else {
                const struct style *around = node->parent ? node->parent->style : NULL;
                open_element(node, node == drawing.root ? NULL : node->style ? around : NULL);
                has_more = node->first;
                put_text(&file, has_more || node == drawing.root ? ">" : "/>");
            }
        }
        if (has_more) {
            node = node->first;
            continue;
        }
        while (node != top && !node->next) {
            node = node->parent;
            if (node != drawing.root)
                put_end(node);
        }
        if (node == top)
            return;
        node = node->next;
    }
}

static void make_drawing(struct node *node)
{
    drawing.root = node;
    file.length = 0;
    file.is_partial = false;
    drawing.part_count = 0;
    put_text(&file, "data:image/svg+xml,");
    put_element(node);
    if (drawing.part_count > 0)
        put_text(&file, "<defs>");
    for (int i = 0; i < drawing.part_count; i++) /* they can add others to the list */
        put_element(drawing.parts[i]);
    if (drawing.part_count > 0)
        put_text(&file, "</defs>");
    put_text(&file, "</svg>");
    if (file.length > MAX_TEXT || file.is_partial)
        return;
    struct picture *picture = page_picture(drawing.page, (struct text){ file.text, file.length });
    node->picture = picture;
    if (picture && !picture->width) /* so there is the right room for it from the start */
        svg_natural_size(node_attribute(node, "width"), node_attribute(node, "height"),
                         node_attribute(node, "viewbox"), &picture->width, &picture->height,
                         &picture->lacks_size);
}

void drawings_find(struct page *page)
{
    drawing.page = page;
    for (struct node *node = page->root; node;) {
        if (!node->name || node->tag != TAG_SVG) {
            node = node_next(node, page->root);
            continue;
        }
        node->picture = NULL;
        if (node->style && node->style->display != DISPLAY_NONE)
            make_drawing(node);
        node = node_skip(node, page->root);
    }
}
