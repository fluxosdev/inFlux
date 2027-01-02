#include "browser.h"

/*
 * Making a tree of elements from the tags and texts of an HTML file. Many files leave out tags or
 * have them in a wrong order. There are rules for what is meant then, which all browsers follow:
 * https://html.spec.whatwg.org/multipage/parsing.html
 */

#define MAX_DEPTH      200  /* of the tree. What is deeper goes next to the one it should be in */
#define MAX_OPEN       2000 /* elements at the same time */
#define MAX_FORMATTING 100

/* What is special about an element. */
#define VOID       0x001 /* there is nothing in it, and no tag that closes it */
#define BLOCK      0x002 /* a paragraph ends where it starts */
#define FORMATTING 0x004 /* it goes on in the next paragraph if it has not been closed */
#define SPECIAL    0x008 /* closing an element that is outside of it has no effect in it */
#define SCOPE      0x010 /* the same, but for other elements */
#define IMPLIED    0x020 /* it does not have to be closed */
#define HEAD       0x040 /* it can be in the head */
#define TABLE_PART 0x080 /* it only makes sense in a table */
#define HEADING    0x100

static const struct {
    const char *name;
    int flags;
} tags[TAG_COUNT] = {
    [TAG_OTHER] = { "", 0 },
    [TAG_A] = { "a", FORMATTING },
    [TAG_ADDRESS] = { "address", BLOCK | SPECIAL },
    [TAG_AREA] = { "area", VOID | SPECIAL },
    [TAG_ARTICLE] = { "article", BLOCK | SPECIAL },
    [TAG_ASIDE] = { "aside", BLOCK | SPECIAL },
    [TAG_B] = { "b", FORMATTING },
    [TAG_BASE] = { "base", VOID | SPECIAL | HEAD },
    [TAG_BIG] = { "big", FORMATTING },
    [TAG_BLOCKQUOTE] = { "blockquote", BLOCK | SPECIAL },
    [TAG_BODY] = { "body", SPECIAL },
    [TAG_BR] = { "br", VOID | SPECIAL },
    [TAG_BUTTON] = { "button", SPECIAL },
    [TAG_CAPTION] = { "caption", SPECIAL | SCOPE | TABLE_PART },
    [TAG_CENTER] = { "center", BLOCK | SPECIAL },
    [TAG_CODE] = { "code", FORMATTING },
    [TAG_COL] = { "col", VOID | SPECIAL | TABLE_PART },
    [TAG_COLGROUP] = { "colgroup", SPECIAL | TABLE_PART },
    [TAG_DD] = { "dd", BLOCK | SPECIAL | IMPLIED },
    [TAG_DETAILS] = { "details", BLOCK | SPECIAL },
    [TAG_DIALOG] = { "dialog", BLOCK },
    [TAG_DIR] = { "dir", BLOCK | SPECIAL },
    [TAG_DIV] = { "div", BLOCK | SPECIAL },
    [TAG_DL] = { "dl", BLOCK | SPECIAL },
    [TAG_DT] = { "dt", BLOCK | SPECIAL | IMPLIED },
    [TAG_EM] = { "em", FORMATTING },
    [TAG_EMBED] = { "embed", VOID | SPECIAL },
    [TAG_FIELDSET] = { "fieldset", BLOCK | SPECIAL },
    [TAG_FIGCAPTION] = { "figcaption", BLOCK | SPECIAL },
    [TAG_FIGURE] = { "figure", BLOCK | SPECIAL },
    [TAG_FONT] = { "font", FORMATTING },
    [TAG_FOOTER] = { "footer", BLOCK | SPECIAL },
    [TAG_FORM] = { "form", BLOCK | SPECIAL },
    [TAG_FRAME] = { "frame", VOID | SPECIAL },
    [TAG_FRAMESET] = { "frameset", SPECIAL },
    [TAG_H1] = { "h1", BLOCK | SPECIAL | HEADING },
    [TAG_H2] = { "h2", BLOCK | SPECIAL | HEADING },
    [TAG_H3] = { "h3", BLOCK | SPECIAL | HEADING },
    [TAG_H4] = { "h4", BLOCK | SPECIAL | HEADING },
    [TAG_H5] = { "h5", BLOCK | SPECIAL | HEADING },
    [TAG_H6] = { "h6", BLOCK | SPECIAL | HEADING },
    [TAG_HEAD] = { "head", SPECIAL },
    [TAG_HEADER] = { "header", BLOCK | SPECIAL },
    [TAG_HGROUP] = { "hgroup", BLOCK | SPECIAL },
    [TAG_HR] = { "hr", VOID | BLOCK | SPECIAL },
    [TAG_HTML] = { "html", SPECIAL | SCOPE },
    [TAG_I] = { "i", FORMATTING },
    [TAG_IFRAME] = { "iframe", SPECIAL },
    [TAG_IMG] = { "img", VOID | SPECIAL },
    [TAG_INPUT] = { "input", VOID | SPECIAL },
    [TAG_LABEL] = { "label", 0 },
    [TAG_LI] = { "li", BLOCK | SPECIAL | IMPLIED },
    [TAG_LINK] = { "link", VOID | SPECIAL | HEAD },
    [TAG_LISTING] = { "listing", BLOCK | SPECIAL },
    [TAG_MAIN] = { "main", BLOCK | SPECIAL },
    [TAG_MARQUEE] = { "marquee", SPECIAL | SCOPE },
    [TAG_MATH] = { "math", 0 },
    [TAG_MENU] = { "menu", BLOCK | SPECIAL },
    [TAG_META] = { "meta", VOID | SPECIAL | HEAD },
    [TAG_NAV] = { "nav", BLOCK | SPECIAL },
    [TAG_NOBR] = { "nobr", FORMATTING },
    [TAG_NOEMBED] = { "noembed", SPECIAL },
    [TAG_NOFRAMES] = { "noframes", SPECIAL | HEAD },
    [TAG_NOSCRIPT] = { "noscript", SPECIAL | HEAD },
    [TAG_OBJECT] = { "object", SPECIAL | SCOPE },
    [TAG_OL] = { "ol", BLOCK | SPECIAL },
    [TAG_OPTGROUP] = { "optgroup", IMPLIED },
    [TAG_OPTION] = { "option", IMPLIED },
    [TAG_P] = { "p", BLOCK | SPECIAL | IMPLIED },
    [TAG_PARAM] = { "param", VOID | SPECIAL },
    [TAG_PLAINTEXT] = { "plaintext", BLOCK | SPECIAL },
    [TAG_PRE] = { "pre", BLOCK | SPECIAL },
    [TAG_S] = { "s", FORMATTING },
    [TAG_SCRIPT] = { "script", SPECIAL | HEAD },
    [TAG_SEARCH] = { "search", BLOCK | SPECIAL },
    [TAG_SECTION] = { "section", BLOCK | SPECIAL },
    [TAG_SELECT] = { "select", SPECIAL },
    [TAG_SMALL] = { "small", FORMATTING },
    [TAG_SOURCE] = { "source", VOID | SPECIAL },
    [TAG_STRIKE] = { "strike", FORMATTING },
    [TAG_STRONG] = { "strong", FORMATTING },
    [TAG_STYLE] = { "style", SPECIAL | HEAD },
    [TAG_SUMMARY] = { "summary", BLOCK | SPECIAL },
    [TAG_SVG] = { "svg", 0 },
    [TAG_TABLE] = { "table", BLOCK | SPECIAL | SCOPE },
    [TAG_TBODY] = { "tbody", SPECIAL | TABLE_PART },
    [TAG_TD] = { "td", SPECIAL | SCOPE | TABLE_PART },
    [TAG_TEMPLATE] = { "template", SPECIAL | SCOPE | HEAD },
    [TAG_TEXTAREA] = { "textarea", SPECIAL },
    [TAG_TFOOT] = { "tfoot", SPECIAL | TABLE_PART },
    [TAG_TH] = { "th", SPECIAL | SCOPE | TABLE_PART },
    [TAG_THEAD] = { "thead", SPECIAL | TABLE_PART },
    [TAG_TITLE] = { "title", SPECIAL | HEAD },
    [TAG_TR] = { "tr", SPECIAL | TABLE_PART },
    [TAG_TRACK] = { "track", VOID | SPECIAL },
    [TAG_TT] = { "tt", FORMATTING },
    [TAG_U] = { "u", FORMATTING },
    [TAG_UL] = { "ul", BLOCK | SPECIAL },
    [TAG_WBR] = { "wbr", VOID | SPECIAL },
    [TAG_XMP] = { "xmp", BLOCK | SPECIAL },
    [TAG_FRAGMENT] = { "#document-fragment", 0 },
};

static struct builder {
    struct page *page;
    bool is_part; /* it is for something that goes into an element of a page later */
    /* The elements that have not been closed. Each is in the one before, as the file says, but not
     * always in the tree. */
    struct node *open[MAX_OPEN];
    int count;
    /* Elements such as <b>, which start again if something else has closed them. NULL is where a
     * cell of a table or so begins, which has its own. */
    struct node *formatting[MAX_FORMATTING];
    int formatting_count;
    struct node *form;     /* that is open, or NULL */
    bool skips_line;       /* the end of a line has no meaning now */
} the_builder; /* there only is one at a time */

/* --- Names ----------------------------------------------------------------- */

struct atom *page_atom(struct page *page, struct text name)
{
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < name.length; i++)
        hash = (hash ^ (uint8_t)name.start[i]) * 16777619u;
    struct atom **link = &page->atoms[hash % ATOM_LISTS];
    for (; *link; link = &(*link)->next) {
        struct atom *atom = *link;
        if (atom->hash == hash && atom->length == name.length &&
            memcmp(atom->text, name.start, name.length) == 0)
            return atom;
    }
    struct atom *atom = arena_get(&page->arena, sizeof(*atom) + name.length + 1);
    atom->hash = hash;
    atom->length = name.length;
    memcpy(atom->text, name.start, name.length);
    *link = atom;
    return atom;
}

struct atom *tag_name(struct page *page, enum tag tag)
{
    return page_atom(page, (struct text){ tags[tag].name, strlen(tags[tag].name) });
}

bool tag_is_void(enum tag tag)
{
    return tags[tag].flags & VOID;
}

/* So that the names of the known elements have their tags. */
static void add_tags(struct page *page)
{
    for (int i = 1; i < TAG_COUNT; i++)
        page_atom(page, (struct text){ tags[i].name, strlen(tags[i].name) })->tag = (enum tag)i;
}

/* --- The tree -------------------------------------------------------------- */

const char *node_attribute(const struct node *node, const char *name)
{
    for (const struct attribute *a = node->attributes; a; a = a->next) {
        if (strcmp(a->name->text, name) == 0)
            return a->value;
    }
    return NULL;
}

/* Take note of the id and the classes, which are needed often. */
static void read_attributes(struct page *page, struct node *node)
{
    const char *id = node_attribute(node, "id"), *classes = node_attribute(node, "class");
    node->id = id && id[0] ? page_atom(page, (struct text){ id, strlen(id) }) : NULL;
    node->class_count = 0;
    if (!classes)
        return;
    int count = 0;
    struct text rest = { classes, strlen(classes) };
    while (text_next(&rest, ' ').length > 0)
        count++;
    if (count > node->class_room) {
        node->classes = arena_get(&page->arena, (size_t)count * sizeof(node->classes[0]));
        node->class_room = count;
    }
    rest = (struct text){ classes, strlen(classes) };
    while (node->class_count < count)
        node->classes[node->class_count++] = page_atom(page, text_next(&rest, ' '));
}

void node_set_attribute(struct page *page, struct node *node, const char *name, const char *value)
{
    const struct atom *atom = page_atom(page, (struct text){ name, strlen(name) });
    struct attribute **link = &node->attributes;
    while (*link && (*link)->name != atom)
        link = &(*link)->next;
    struct attribute *attribute = *link;
    if (!value) {
        if (attribute)
            *link = attribute->next;
    } else {
        /* Scripts can do this many times, so the memory of the last value is used again. */
        size_t length = strlen(value);
        if (!attribute) {
            attribute = *link = arena_get(&page->arena, sizeof(*attribute));
            attribute->name = atom;
        }
        if (length >= attribute->room) {
            size_t room = (attribute->value ? 2 * length : length) + 1;
            char *memory = arena_get(&page->arena, room);
            attribute->value = memory;
            attribute->room = room;
        }
        memmove((char *)attribute->value, value, length + 1);
    }
    page->version++;
    if (strcmp(name, "id") == 0 || strcmp(name, "class") == 0)
        read_attributes(page, node);
}

/* Each element has its own, as a script can change them. */
static struct attribute *copy_attributes(struct page *page, const struct attribute *attributes)
{
    struct attribute *first = NULL, **end = &first;
    for (; attributes; attributes = attributes->next) {
        *end = arena_get(&page->arena, sizeof(**end));
        **end = (struct attribute){ .name = attributes->name, .value = attributes->value };
        end = &(*end)->next;
    }
    return first;
}

static void remove_node(struct node *node)
{
    struct node *parent = node->parent;
    if (!parent)
        return;
    *(node->previous ? &node->previous->next : &parent->first) = node->next;
    *(node->next ? &node->next->previous : &parent->last) = node->previous;
    node->parent = node->previous = node->next = NULL;
}

/* Put a node into a parent, before one that is there, or at the end if that is NULL. */
static void insert_node(struct node *parent, struct node *node, struct node *before)
{
    remove_node(node);
    while (parent->depth >= MAX_DEPTH) {
        before = NULL;
        parent = parent->parent;
    }
    node->parent = parent;
    node->next = before;
    node->previous = before ? before->previous : parent->last;
    *(node->previous ? &node->previous->next : &parent->first) = node;
    *(before ? &before->previous : &parent->last) = node;
    node->depth = parent->depth + 1;
}

/* How many levels are below a node. */
static int height_of(const struct node *top)
{
    int height = 0, level = 0;
    const struct node *node = top;
    for (;;) {
        if (node->first) {
            node = node->first;
            level++;
            height = level > height ? level : height;
            continue;
        }
        for (; node != top && !node->next; level--)
            node = node->parent;
        if (node == top)
            return height;
        node = node->next;
    }
}

bool node_insert(struct page *page, struct node *parent, struct node *node, struct node *before)
{
    if (parent->depth + 1 + height_of(node) > MAX_DEPTH)
        return false;
    insert_node(parent, node, before);
    for (struct node *below = node->first; below; below = node_next(below, node))
        below->depth = below->parent->depth + 1;
    page->version++;
    return true;
}

void node_remove(struct page *page, struct node *node)
{
    remove_node(node);
    for (struct node *below = node; below; below = node_next(below, node)) {
        below->depth = below->parent ? below->parent->depth + 1 : 0;
        if (!below->name)
            continue;
        below->style = below->before = below->after = NULL;
        below->box = NULL;
    }
    page->version++;
}

struct node *node_skip(const struct node *node, const struct node *top)
{
    while (node && node != top && !node->next)
        node = node->parent;
    return node && node != top ? node->next : NULL;
}

struct node *node_next(const struct node *node, const struct node *top)
{
    return node->first ? node->first : node_skip(node, top);
}

struct node *node_above(struct node *node, enum tag tag)
{
    while (node && (!node->name || node->tag != tag))
        node = node->parent;
    return node;
}

const char *node_text(struct arena *arena, const struct node *top)
{
    size_t size = 1, length = 0;
    for (const struct node *node = top->first; node; node = node_next(node, top))
        size += node->length;
    char *text = arena_get(arena, size);
    for (const struct node *node = top->first; node; node = node_next(node, top)) {
        for (size_t i = 0; i < node->length; i++) {
            char c = node->text[i];
            if (!is_blank(c))
                text[length++] = c;
            else if (length > 0 && text[length - 1] != ' ')
                text[length++] = ' ';
        }
    }
    if (length > 0 && text[length - 1] == ' ')
        length--;
    text[length] = '\0';
    return text;
}

struct node *node_new_element(struct page *page, struct atom *name, struct attribute *attributes)
{
    struct node *node = arena_get(&page->arena, sizeof(*node));
    node->name = name;
    node->tag = name->tag;
    node->attributes = attributes;
    read_attributes(page, node);
    return node;
}

struct node *node_new_text(struct page *page, const char *text, size_t length)
{
    struct node *node = arena_get(&page->arena, TEXT_NODE_SIZE);
    node->text = text;
    node->length = node->room = length;
    return node;
}

struct node *node_new_comment(struct page *page, const char *text, size_t length)
{
    struct node *node = node_new_text(page, "", 0);
    node->comment = arena_copy(&page->arena, text, length);
    node->comment_length = length;
    return node;
}

struct node *node_content(struct page *page, struct node *node)
{
    if (!node->content) {
        node->content = node_new_element(page, tag_name(page, TAG_FRAGMENT), NULL);
        node->content->owner = node;
        while (node->first)
            node_insert(page, node->content, node->first, NULL);
    }
    return node->content;
}

static struct node *new_element(struct builder *builder, struct atom *name,
                                struct attribute *attributes)
{
    return node_new_element(builder->page, name, attributes);
}

/* --- What is open ----------------------------------------------------------- */

static int flags_of(const struct node *node)
{
    return tags[node->tag].flags;
}

static struct node *current(const struct builder *builder)
{
    return builder->open[builder->count - 1];
}

static void push(struct builder *builder, struct node *node)
{
    if (builder->count < MAX_OPEN)
        builder->open[builder->count++] = node;
}

/* Close elements until only `count` are left. */
static void close_to(struct builder *builder, int count)
{
    while (builder->count > count && builder->count > 1) {
        if (current(builder) == builder->form)
            builder->form = NULL;
        builder->count--;
    }
}

/* The position of an open element, or -1. */
static int find_open(const struct builder *builder, const struct node *node)
{
    for (int i = builder->count - 1; i >= 0; i--) {
        if (builder->open[i] == node)
            return i;
    }
    return -1;
}

/* The position of the innermost open element with this tag, or -1 if there is none, or it is
 * outside of something where that has no effect. */
static int find_tag(const struct builder *builder, enum tag tag)
{
    for (int i = builder->count - 1; i >= 0; i--) {
        const struct node *node = builder->open[i];
        if (node->tag == tag)
            return i;
        if (flags_of(node) & SCOPE)
            return -1;
        if ((tag == TAG_P && node->tag == TAG_BUTTON) ||
            (tag == TAG_LI && (node->tag == TAG_UL || node->tag == TAG_OL)))
            return -1;
    }
    return -1;
}

/* The same for parts of tables, where only the table itself is a limit. */
static int find_in_table(const struct builder *builder, enum tag tag)
{
    for (int i = builder->count - 1; i >= 0; i--) {
        enum tag other = builder->open[i]->tag;
        if (other == tag)
            return i;
        if (other == TAG_TABLE || other == TAG_TEMPLATE)
            return -1;
    }
    return -1;
}

static bool close_tag(struct builder *builder, enum tag tag)
{
    int index = find_tag(builder, tag);
    if (index >= 0)
        close_to(builder, index);
    return index >= 0;
}

/* --- Inserting -------------------------------------------------------------- */

static bool is_table_structure(const struct node *node)
{
    return node->tag == TAG_TABLE || node->tag == TAG_TBODY || node->tag == TAG_THEAD ||
           node->tag == TAG_TFOOT || node->tag == TAG_TR;
}

/* Put a node into an element. What would be in a table, but in no cell, goes before the table. */
static void place(struct builder *builder, struct node *parent, struct node *node,
                  bool fits_in_table)
{
    if (!fits_in_table && is_table_structure(parent)) {
        int index = builder->count - 1;
        while (index > 0 && builder->open[index]->tag != TAG_TABLE)
            index--;
        struct node *table = builder->open[index];
        if (index > 0 && table->parent) {
            insert_node(table->parent, node, table);
            return;
        }
    }
    insert_node(parent, node, NULL);
}

static struct node *insert_element(struct builder *builder, struct atom *name,
                                   struct attribute *attributes)
{
    struct node *node = new_element(builder, name, attributes);
    bool fits = flags_of(node) & (TABLE_PART | HEAD) || node->tag == TAG_FORM;
    const char *type = node->tag == TAG_INPUT ? node_attribute(node, "type") : NULL;
    if (type && text_is((struct text){ type, strlen(type) }, "hidden"))
        fits = true;
    place(builder, current(builder), node, fits);
    return node;
}

/* Insert an element that the file has left out. */
static struct node *insert_implied(struct builder *builder, enum tag tag)
{
    struct node *node = insert_element(builder, tag_name(builder->page, tag), NULL);
    push(builder, node);
    return node;
}

static bool same_attributes(const struct node *a, const struct node *b)
{
    int count = 0;
    for (const struct attribute *own = a->attributes; own; own = own->next, count++) {
        const struct attribute *other = b->attributes;
        while (other && other->name != own->name)
            other = other->next;
        if (!other || strcmp(own->value, other->value) != 0)
            return false;
    }
    for (const struct attribute *other = b->attributes; other; other = other->next)
        count--;
    return count == 0;
}

/* Take note of an element that has an effect until it is closed, or of the start of a cell and the
 * like with NULL. More than three equal ones make no difference, so the first one goes. */
static void add_formatting(struct builder *builder, struct node *node)
{
    int equal = 0, first = 0;
    for (int i = builder->formatting_count - 1; node && i >= 0 && builder->formatting[i]; i--) {
        const struct node *other = builder->formatting[i];
        if (other->name != node->name || !same_attributes(other, node))
            continue;
        equal++;
        first = i;
    }
    if (equal >= 3) {
        memmove(builder->formatting + first, builder->formatting + first + 1,
                (size_t)(builder->formatting_count - first - 1) *
                    sizeof(builder->formatting[0]));
        builder->formatting_count--;
    }
    if (builder->formatting_count == MAX_FORMATTING) {
        memmove(builder->formatting, builder->formatting + 1,
                (MAX_FORMATTING - 1) * sizeof(builder->formatting[0]));
        builder->formatting_count--;
    }
    builder->formatting[builder->formatting_count++] = node;
}

static int find_formatting(const struct builder *builder, const struct node *node)
{
    for (int i = builder->formatting_count - 1; i >= 0; i--) {
        if (builder->formatting[i] == node)
            return i;
    }
    return -1;
}

static void remove_formatting(struct builder *builder, int index)
{
    memmove(builder->formatting + index, builder->formatting + index + 1,
            (size_t)(builder->formatting_count - index - 1) * sizeof(builder->formatting[0]));
    builder->formatting_count--;
}

/* Forget everything since the start of a cell. */
static void end_formatting(struct builder *builder)
{
    while (builder->formatting_count > 0 &&
           builder->formatting[--builder->formatting_count])
        ;
}

/* Start the elements again that are still to have an effect, but are not open any more. */
static void restart_formatting(struct builder *builder)
{
    int first = builder->formatting_count;
    while (first > 0 && builder->formatting[first - 1] &&
           find_open(builder, builder->formatting[first - 1]) < 0)
        first--;
    for (int i = first; i < builder->formatting_count; i++) {
        struct node *old = builder->formatting[i];
        struct node *node = insert_element(builder, old->name,
                                           copy_attributes(builder->page, old->attributes));
        push(builder, node);
        builder->formatting[i] = node;
    }
}

/* --- The parts of a page --------------------------------------------------- */

static struct node *add_part(struct builder *builder, enum tag tag)
{
    struct node *node = new_element(builder, tag_name(builder->page, tag), NULL);
    if (builder->page->root)
        insert_node(builder->page->root, node, NULL);
    return node;
}

struct builder *builder_start(struct page *page)
{
    struct builder *builder = &the_builder;
    *builder = (struct builder){ .page = page };
    add_tags(page);
    page->root = add_part(builder, TAG_HTML);
    page->head = add_part(builder, TAG_HEAD);
    push(builder, page->root);
    push(builder, page->head);
    return builder;
}

struct builder *builder_start_part(struct page *page, const struct node *around)
{
    struct builder *builder = &the_builder;
    *builder = (struct builder){ .page = page, .is_part = true };
    bool is_element = around->tag != TAG_FRAGMENT;
    struct node *top = new_element(builder, is_element ? around->name
                                                       : tag_name(page, TAG_TEMPLATE), NULL);
    top->depth = around->depth;
    push(builder, top);
    return builder;
}

/* Whether we are in a <template>, whose content is not a part of the page. */
static bool is_in_template(const struct builder *builder)
{
    for (int i = builder->count - 1; i > 0; i--) {
        if (builder->open[i]->tag == TAG_TEMPLATE)
            return true;
    }
    return false;
}

/* The head ends when something comes that cannot be in it. */
static void need_body(struct builder *builder)
{
    if (builder->page->body || is_in_template(builder))
        return;
    builder->page->body = add_part(builder, TAG_BODY);
    builder->count = 1;
    push(builder, builder->page->body);
}

/* There can be several of these tags, but only one element. */
static void add_attributes(struct builder *builder, struct node *node,
                           const struct attribute *attributes)
{
    for (; attributes; attributes = attributes->next) {
        if (!node_attribute(node, attributes->name->text))
            node_set_attribute(builder->page, node, attributes->name->text, attributes->value);
    }
    read_attributes(builder->page, node);
}

bool builder_is_foreign(const struct builder *builder)
{
    for (int i = builder->count - 1; i >= 0; i--) {
        enum tag tag = builder->open[i]->tag;
        if (tag == TAG_SVG || tag == TAG_MATH)
            return true;
        if (flags_of(builder->open[i]) & SPECIAL)
            return false;
    }
    return false;
}

/* Some elements cannot be in an <svg> or <math>, so one that is still open ends before them. */
static void leave_foreign(struct builder *builder, enum tag tag)
{
    if (!(tags[tag].flags & BLOCK) && tag != TAG_IMG && tag != TAG_BR)
        return;
    int index = builder->count - 1;
    while (index > 0 && builder->open[index]->tag != TAG_SVG &&
           builder->open[index]->tag != TAG_MATH) {
        if (strcmp(builder->open[index]->name->text, "foreignobject") == 0)
            return;
        index--;
    }
    if (index > 0)
        close_to(builder, index);
}

void builder_text(struct builder *builder, const char *text, size_t length)
{
    if (builder->skips_line && length > 0 && text[0] == '\n')
        text++, length--;
    builder->skips_line = false;
    size_t blanks = 0;
    while (blanks < length && is_blank(text[blanks]))
        blanks++;
    bool is_blank_text = blanks == length;
    if (length == 0 || (is_blank_text && builder->count <= 2 && !builder->page->body))
        return;
    enum tag tag = current(builder)->tag;
    bool is_raw = tag == TAG_NOSCRIPT && builder->page->runs_scripts; /* it is not shown then */
    if (!builder->page->body && !is_blank_text && !is_raw &&
        (tag == TAG_HEAD || tag == TAG_NOSCRIPT))
        need_body(builder);
    if (!is_blank_text && !is_table_structure(current(builder)) && tag != TAG_SCRIPT &&
        tag != TAG_STYLE && tag != TAG_TITLE && tag != TAG_TEXTAREA && !is_raw)
        restart_formatting(builder);
    place(builder, current(builder), node_new_text(builder->page, text, length), is_blank_text);
}

void builder_comment(struct builder *builder, const char *text, size_t length)
{
    place(builder, current(builder), node_new_comment(builder->page, text, length), true);
}

/* --- Tags that open something ---------------------------------------------- */

/* Close everything in a table up to one of these elements, or the table itself. Returns false if we
 * are in no table. A <template> can have parts of one that will go into a table later. */
static bool clear_to(struct builder *builder, enum tag tag, bool or_group)
{
    int index = builder->count - 1;
    for (; index >= 0; index--) {
        enum tag other = builder->open[index]->tag;
        if (other == TAG_TABLE || other == tag || other == TAG_TEMPLATE ||
            (or_group && (other == TAG_TBODY || other == TAG_THEAD || other == TAG_TFOOT)))
            break;
    }
    if (index < 0)
        return false;
    for (int i = builder->count - 1; i > index; i--) {
        enum tag other = builder->open[i]->tag;
        if (other == TAG_TD || other == TAG_TH || other == TAG_CAPTION)
            end_formatting(builder);
    }
    close_to(builder, index + 1);
    return true;
}

/* Returns false if the tag has no meaning here. */
static bool open_table_part(struct builder *builder, enum tag tag)
{
    switch (tag) {
    case TAG_TD:
    case TAG_TH:
        if (!clear_to(builder, TAG_TR, true))
            return false;
        if (current(builder)->tag == TAG_TEMPLATE)
            return true;
        if (current(builder)->tag == TAG_TABLE)
            insert_implied(builder, TAG_TBODY);
        if (current(builder)->tag != TAG_TR)
            insert_implied(builder, TAG_TR);
        return true;
    case TAG_TR:
        if (!clear_to(builder, TAG_TBODY, true))
            return false;
        if (current(builder)->tag == TAG_TABLE)
            insert_implied(builder, TAG_TBODY);
        return true;
    case TAG_COL:
        if (!clear_to(builder, TAG_COLGROUP, false))
            return false;
        if (current(builder)->tag != TAG_COLGROUP)
            insert_implied(builder, TAG_COLGROUP);
        return true;
    default:
        return clear_to(builder, TAG_TABLE, false);
    }
}

/* A list item and similar ones end where the next one starts. */
static void close_item(struct builder *builder, enum tag tag, enum tag other)
{
    for (int i = builder->count - 1; i > 0; i--) {
        const struct node *node = builder->open[i];
        if (node->tag == tag || node->tag == other) {
            close_to(builder, i);
            return;
        }
        if (flags_of(node) & SPECIAL && node->tag != TAG_ADDRESS && node->tag != TAG_DIV &&
            node->tag != TAG_P)
            return;
    }
}

/* Only a few elements can be in a <select>. Returns whether this is one of them, or we are not in
 * one, maybe not any more. */
static bool fits_in_select(struct builder *builder, enum tag tag)
{
    int index = -1;
    if (builder->is_part && tag == TAG_OPTION && current(builder)->tag == TAG_OPTION)
        close_to(builder, builder->count - 1);
    for (int i = builder->count - 1; i > 0 && index < 0; i--) {
        if (builder->open[i]->tag == TAG_SELECT)
            index = i;
        else if (flags_of(builder->open[i]) & SCOPE)
            break;
    }
    if (index < 0)
        return true;
    if (tag == TAG_OPTION || tag == TAG_OPTGROUP) {
        if (current(builder)->tag == TAG_OPTION)
            close_to(builder, builder->count - 1);
        if (tag == TAG_OPTGROUP && current(builder)->tag == TAG_OPTGROUP)
            close_to(builder, builder->count - 1);
        return true;
    }
    if (tag == TAG_SELECT || tag == TAG_INPUT || tag == TAG_TEXTAREA || tag == TAG_BUTTON ||
        tags[tag].flags & (BLOCK | TABLE_PART)) {
        close_to(builder, index);
        return tag != TAG_SELECT;
    }
    return tags[tag].flags & HEAD;
}

/* We do not show frames, but links to what is in them. */
static void add_frame_link(struct builder *builder, const struct node *frame)
{
    const char *address = node_attribute(frame, "src");
    if (!address || !address[0])
        return;
    const char *name = node_attribute(frame, "title");
    if (!name || !name[0])
        name = node_attribute(frame, "name");
    if (!name || !name[0])
        name = address;
    struct arena *arena = &builder->page->arena;
    struct node *link = new_element(builder, page_atom(builder->page, (struct text){ "a", 1 }),
                                    NULL);
    node_set_attribute(builder->page, link, "href", address);
    insert_node(frame->parent, link, frame->next);
    struct node *text = arena_get(arena, TEXT_NODE_SIZE);
    size_t size = strlen(name) + 16;
    char *shown = arena_get(arena, size);
    text->length = (size_t)snprintf(shown, size, "[Frame: %s] ", name);
    text->text = shown;
    insert_node(link, text, NULL);
}

static void adopt(struct builder *builder, struct atom *name);

static void open_formatting(struct builder *builder, enum tag tag, struct atom *name)
{
    if (tag != TAG_A && tag != TAG_NOBR)
        return;
    for (int i = builder->formatting_count - 1; i >= 0 && builder->formatting[i]; i--) {
        struct node *other = builder->formatting[i];
        if (other->tag != tag)
            continue;
        adopt(builder, name); /* there is no link in a link */
        int index = find_formatting(builder, other);
        if (index >= 0)
            remove_formatting(builder, index);
        index = find_open(builder, other);
        if (index > 0) {
            memmove(builder->open + index, builder->open + index + 1,
                    (size_t)(builder->count - index - 1) * sizeof(builder->open[0]));
            builder->count--;
        }
        return;
    }
}

void builder_open(struct builder *builder, struct atom *name, struct attribute *attributes,
                  bool is_closed)
{
    static const struct text img = { "img", 3 };
    struct page *page = builder->page;
    if (name->tag == TAG_OTHER && strcmp(name->text, "image") == 0)
        name = page_atom(page, img);
    enum tag tag = name->tag;
    int flags = tags[tag].flags;
    builder->skips_line = false;

    if (tag == TAG_HTML || tag == TAG_HEAD) {
        add_attributes(builder, tag == TAG_HTML ? page->root : page->head, attributes);
        return;
    }
    if (tag == TAG_BODY) {
        need_body(builder);
        if (page->body)
            add_attributes(builder, page->body, attributes);
        return;
    }
    if (builder_is_foreign(builder))
        leave_foreign(builder, tag);
    if (builder_is_foreign(builder)) {
        struct node *node = insert_element(builder, name, attributes);
        if (!is_closed && !(flags & VOID))
            push(builder, node);
        return;
    }
    if (!page->body && !(flags & HEAD))
        need_body(builder);
    if (!fits_in_select(builder, tag))
        return;
    if (flags & TABLE_PART) {
        if (!open_table_part(builder, tag))
            return;
        push(builder, insert_element(builder, name, attributes));
        if (tag == TAG_COL)
            builder->count--;
        if (tag == TAG_TD || tag == TAG_TH || tag == TAG_CAPTION)
            add_formatting(builder, NULL);
        return;
    }
    if (tag == TAG_FORM && builder->form)
        return; /* there is no form in a form */
    if (tag == TAG_LI)
        close_item(builder, TAG_LI, TAG_LI);
    else if (tag == TAG_DD || tag == TAG_DT)
        close_item(builder, TAG_DD, TAG_DT);
    else if (tag == TAG_BUTTON)
        close_tag(builder, TAG_BUTTON);
    if (flags & BLOCK)
        close_tag(builder, TAG_P);
    if (flags & HEADING && flags_of(current(builder)) & HEADING)
        close_to(builder, builder->count - 1);
    if (flags & FORMATTING)
        open_formatting(builder, tag, name);
    if (!(flags & (BLOCK | HEAD)))
        restart_formatting(builder);

    struct node *node = insert_element(builder, name, attributes);
    if (tag == TAG_FRAME || tag == TAG_IFRAME)
        add_frame_link(builder, node);
    if (flags & VOID)
        return;
    push(builder, node);
    if (flags & FORMATTING)
        add_formatting(builder, node);
    else if (flags & SCOPE && tag != TAG_TABLE)
        add_formatting(builder, NULL);
    if (tag == TAG_FORM)
        builder->form = node;
    builder->skips_line = tag == TAG_PRE || tag == TAG_LISTING || tag == TAG_TEXTAREA;
}

/* --- Tags that close something ---------------------------------------------- */

/* Close the innermost element with this name, if nothing special is in between. */
static void close_other(struct builder *builder, const struct atom *name)
{
    for (int i = builder->count - 1; i > 0; i--) {
        if (builder->open[i]->name == name) {
            close_to(builder, i);
            return;
        }
        if (flags_of(builder->open[i]) & SPECIAL)
            return;
    }
}

/*
 * Close an element such as <b>, also in <b>one<p>two</b>three</p>, where the paragraph is still
 * open: there, "two" has to be in a <b> of its own that is in the paragraph. This is the "adoption
 * agency algorithm" of the standard.
 */
static void adopt(struct builder *builder, struct atom *name)
{
    if (current(builder)->name == name && find_formatting(builder, current(builder)) < 0) {
        close_to(builder, builder->count - 1);
        return;
    }
    for (int round = 0; round < 8; round++) {
        int entry = builder->formatting_count - 1;
        while (entry >= 0 && builder->formatting[entry] &&
               builder->formatting[entry]->name != name)
            entry--;
        if (entry < 0 || !builder->formatting[entry]) {
            close_other(builder, name);
            return;
        }
        struct node *element = builder->formatting[entry];
        int index = find_open(builder, element);
        if (index < 0) {
            remove_formatting(builder, entry);
            return;
        }
        int block = index + 1; /* the outermost special element in it */
        while (block < builder->count && !(flags_of(builder->open[block]) & SPECIAL))
            block++;
        for (int i = index + 1; i < builder->count; i++) {
            if (flags_of(builder->open[i]) & SCOPE)
                return;
        }
        if (block == builder->count) {
            close_to(builder, index);
            remove_formatting(builder, entry);
            return;
        }

        struct node *furthest = builder->open[block], *last = furthest;
        struct node *above = builder->open[index - 1];
        int bookmark = entry; /* where the new element goes in the list */
        int position = block, steps = 0;
        while (--position > index) {
            struct node *node = builder->open[position];
            int other = find_formatting(builder, node);
            if (++steps > 3 && other >= 0) {
                remove_formatting(builder, other);
                if (other < bookmark)
                    bookmark--;
                other = -1;
            }
            if (other < 0) {
                memmove(builder->open + position, builder->open + position + 1,
                        (size_t)(builder->count - position - 1) * sizeof(builder->open[0]));
                builder->count--;
                continue;
            }
            struct node *copy = new_element(builder, node->name,
                                            copy_attributes(builder->page, node->attributes));
            copy->depth = node->depth;
            builder->open[position] = builder->formatting[other] = copy;
            if (last == furthest)
                bookmark = other + 1;
            insert_node(copy, last, NULL);
            last = copy;
        }
        remove_node(last);
        place(builder, above, last, false);
        struct node *copy = new_element(builder, element->name,
                                        copy_attributes(builder->page, element->attributes));
        while (furthest->first)
            insert_node(copy, furthest->first, NULL);
        insert_node(furthest, copy, NULL);

        entry = find_formatting(builder, element);
        if (entry >= 0) {
            remove_formatting(builder, entry);
            if (entry < bookmark)
                bookmark--;
        }
        memmove(builder->formatting + bookmark + 1, builder->formatting + bookmark,
                (size_t)(builder->formatting_count - bookmark) *
                    sizeof(builder->formatting[0]));
        builder->formatting[bookmark] = copy;
        builder->formatting_count++;
        index = find_open(builder, element);
        memmove(builder->open + index, builder->open + index + 1,
                (size_t)(builder->count - index - 1) * sizeof(builder->open[0]));
        builder->count--;
        block = find_open(builder, furthest);
        if (builder->count < MAX_OPEN) {
            memmove(builder->open + block + 2, builder->open + block + 1,
                    (size_t)(builder->count - block - 1) * sizeof(builder->open[0]));
            builder->open[block + 1] = copy;
            builder->count++;
        }
    }
}

static void close_table_part(struct builder *builder, enum tag tag)
{
    int index = find_in_table(builder, tag);
    if (index < 0)
        return;
    for (int i = builder->count - 1; i >= index; i--) {
        enum tag other = builder->open[i]->tag;
        if (other == TAG_TD || other == TAG_TH || other == TAG_CAPTION)
            end_formatting(builder);
    }
    close_to(builder, index);
}

void builder_close(struct builder *builder, struct atom *name)
{
    enum tag tag = name->tag;
    int flags = tags[tag].flags;
    builder->skips_line = false;
    if (tag == TAG_HTML || tag == TAG_BODY)
        return; /* there can be more, which also belongs to the page */
    if (!builder->page->body) {
        if (tag == TAG_HEAD)
            close_to(builder, 2);
        else if (tag == TAG_BR || tag == TAG_P)
            need_body(builder);
        else if (!(flags & HEAD))
            return;
    }
    if (tag == TAG_BR) { /* this is how some write <br> */
        builder_open(builder, name, NULL, false);
        return;
    }
    if (tag == TAG_P) {
        if (find_tag(builder, TAG_P) < 0)
            insert_implied(builder, TAG_P);
        close_tag(builder, TAG_P);
        return;
    }
    if (flags & VOID)
        return;
    if (flags & HEADING) {
        for (int i = builder->count - 1; i > 0; i--) {
            if (flags_of(builder->open[i]) & HEADING) {
                close_to(builder, i);
                return;
            }
            if (flags_of(builder->open[i]) & SCOPE)
                return;
        }
        return;
    }
    if (flags & TABLE_PART) {
        close_table_part(builder, tag);
        return;
    }
    if (tag == TAG_TABLE) {
        int index = find_in_table(builder, TAG_TABLE);
        if (index < 0)
            return;
        for (int i = builder->count - 1; i > index; i--) {
            enum tag other = builder->open[i]->tag;
            if (other == TAG_TD || other == TAG_TH || other == TAG_CAPTION)
                end_formatting(builder);
        }
        close_to(builder, index);
        return;
    }
    if (tag == TAG_FORM) {
        struct node *form = builder->form;
        builder->form = NULL;
        int index = form ? find_open(builder, form) : -1;
        if (index < 0)
            return;
        /* What is still open stays so, only the form does not. */
        while (flags_of(current(builder)) & IMPLIED && builder->count - 1 > index)
            builder->count--;
        memmove(builder->open + index, builder->open + index + 1,
                (size_t)(builder->count - index - 1) * sizeof(builder->open[0]));
        builder->count--;
        return;
    }
    if (flags & FORMATTING) {
        adopt(builder, name);
        return;
    }
    if (flags & SCOPE) { /* <object> and similar ones */
        if (close_tag(builder, tag))
            end_formatting(builder);
        return;
    }
    if (flags & (BLOCK | SPECIAL))
        close_tag(builder, tag);
    else
        close_other(builder, name);
}

/* When elements have moved, the tree can be deeper than it should be. The other parts rely on the
 * limit, as they call themselves for what is in an element. */
static void limit_depth(struct node *top)
{
    for (struct node *node = top; node; node = node_next(node, top)) {
        node->depth = node->parent ? node->parent->depth + 1 : node->depth;
        for (struct node *after = node->next; node->depth == MAX_DEPTH && node->first;)
            insert_node(node->parent, node->first, after);
    }
}

void builder_finish(struct builder *builder)
{
    builder->count = 1;
    need_body(builder);
    limit_depth(builder->page->root);
}

struct node *builder_finish_part(struct builder *builder)
{
    limit_depth(builder->open[0]);
    return builder->open[0];
}
