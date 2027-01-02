#include "scripts.h"
#include "lib/unicode.h"

/*
 * The tree of elements as scripts see it. There is an object for a node as long as a script has it,
 * or has added something to it. See https://dom.spec.whatwg.org/.
 */

enum node_type { NODE_ELEMENT = 1, NODE_TEXT = 3, NODE_CDATA = 4, NODE_INSTRUCTION = 7,
                 NODE_COMMENT = 8, NODE_DOCUMENT = 9, NODE_FRAGMENT = 11 };

static struct {
    /* Prototypes. */
    js_value text, comment, fragment, element, html_element, svg_element, node_list, collection;
    js_value instruction;
    js_value document;
    unsigned round; /* of looking for what can be reached */
} dom;

/* --- Nodes and their objects ------------------------------------------------------------ */

static bool is_element(const struct node *node)
{
    return node->name && node->tag != TAG_FRAGMENT;
}

bool node_is_in_page(const struct node *node)
{
    while (node->parent)
        node = node->parent;
    return node == script_page()->root;
}

static js_value prototype_for(const struct node *node)
{
    if (!node->name)
        return node->instruction ? dom.instruction : node->comment ? dom.comment : dom.text;
    if (node->tag == TAG_FRAGMENT)
        return dom.fragment;
    if (node->tag == TAG_SVG || node_above((struct node *)node, TAG_SVG))
        return dom.svg_element;
    js_value special = element_prototype(node->tag);
    return special != JS_UNDEFINED ? special : dom.html_element;
}

js_value node_object(struct node *node)
{
    if (!node)
        return JS_NULL;
    if (node->target)
        return node->target->object;
    js_value object = target_object(TARGET_NODE, node, prototype_for(node));
    if (node->name && node->tag == TAG_FORM)
        js_set_names(object, &form_names);
    return object;
}

static bool is_document(js_value value)
{
    return value == dom.document || js_is_nothing(value);
}

struct node *node_of(js_value value)
{
    const struct target *target = js_host_data(value, OBJECT_TARGET);
    if (!target)
        return NULL;
    return target->kind == TARGET_DOCUMENT ? script_page()->root : target->node;
}

struct node *need_node(js_value value)
{
    struct node *node = node_of(value);
    if (!node)
        js_throw(JS_TYPE_ERROR, "a node is needed here");
    return node;
}

struct node *need_element(js_value value)
{
    struct node *node = need_node(value);
    if (!node->name)
        js_throw(JS_TYPE_ERROR, "an element is needed here");
    return node;
}

void tree_reached(struct node *node)
{
    struct node *top = node;
    while (top->parent)
        top = top->parent;
    if (top->round == dom.round || top == script_page()->root)
        return;
    top->round = dom.round;
    for (struct node *other = top; other; other = node_next(other, top)) {
        if (other->target)
            js_mark(other->target->object);
    }
}

/* --- After a change ------------------------------------------------------------------------- */

static bool has_tag(const struct node *node, enum tag tag)
{
    return node->name && node->tag == tag;
}

static void update_title(void)
{
    struct page *page = script_page();
    page_find_title(page);
    browser_title_changed();
}

/* What is in an element has changed, which matters for some of them. */
static void content_changed(struct node *node)
{
    struct page *page = script_page();
    struct node *control = node_above(node, TAG_SELECT);
    if (!control)
        control = node_above(node, TAG_TEXTAREA);
    if (control)
        control_update(page, control);
    page->version++;
    if (!node_is_in_page(node))
        return;
    if (node->tag == TAG_STYLE)
        page->needs_sheets = true;
    if (node->tag == TAG_TITLE)
        update_title();
    if (node->tag == TAG_SCRIPT && !node->has_run)
        script_found(node);
    browser_changed();
}

/* Whether something about the page as a whole depends on these nodes. */
static void page_changed(const struct node *top)
{
    for (const struct node *node = top; node; node = node_next(node, top)) {
        if (has_tag(node, TAG_STYLE) || has_tag(node, TAG_LINK))
            script_page()->needs_sheets = true;
        else if (has_tag(node, TAG_TITLE) && !node_above(node->parent, TAG_SVG))
            update_title();
    }
    browser_changed();
}

static void remove_from_tree(struct node *node)
{
    struct node *parent = node->parent;
    if (!parent)
        return;
    bool was_in_page = node_is_in_page(node);
    if (was_in_page)
        browser_forget(node);
    node_remove(script_page(), node);
    content_changed(parent);
    if (was_in_page)
        page_changed(node);
}

#define MAX_NEW_SCRIPTS 64 /* that come at once */

static void use_inserted(struct node *node)
{
    struct node *scripts[MAX_NEW_SCRIPTS];
    int count = 0;
    page_use_nodes(script_page(), node);
    events_look_for(node);
    content_changed(node->parent);
    if (!node_is_in_page(node))
        return;
    page_changed(node);
    for (struct node *other = node; other; other = node_next(other, node)) {
        if (has_tag(other, TAG_SCRIPT) && !other->has_run && count < MAX_NEW_SCRIPTS)
            scripts[count++] = other;
    }
    for (int i = 0; i < count; i++)
        script_found(scripts[i]);
}

/* Whether something would be in itself if this was the parent, also by the content of a template. */
static void check_parent(const struct node *parent, const struct node *node)
{
    for (; parent; parent = parent->parent ? parent->parent : parent->owner) {
        if (parent == node)
            js_throw(JS_ERROR, "an element cannot be put into itself");
    }
}

static void insert(struct node *parent, struct node *node, struct node *before)
{
    if (!parent->name)
        js_throw(JS_ERROR, "nothing can be put into a text");
    if (before && before->parent != parent)
        js_throw(JS_ERROR, "the node to insert before is not in this element");
    check_parent(parent, node);
    if (node == script_page()->root)
        js_throw(JS_ERROR, "the whole page cannot be put into an element");
    if (node->tag == TAG_FRAGMENT && node->name) {
        for (struct node *child; (child = node->first);)
            insert(parent, child, before);
        return;
    }
    if (before == node)
        before = node->next;
    while (node->parent) /* that can run a script, which can move all of them */
        remove_from_tree(node);
    check_parent(parent, node);
    if (before && before->parent != parent)
        before = NULL;
    if (!node_insert(script_page(), parent, node, before))
        js_throw(JS_ERROR, "there are too many elements in each other");
    use_inserted(node);
}

static struct node *new_text(const char *text, size_t length)
{
    struct page *page = script_page();
    return node_new_text(page, arena_copy(&page->arena, text, length), length);
}

/* Change a text in its own memory if it fits, as some scripts do this all the time. */
static void set_text(struct node *node, const char *text, size_t length)
{
    struct page *page = script_page();
    if (node->comment) {
        node->comment = arena_copy(&page->arena, text, length);
        node->comment_length = length;
        return;
    }
    if (length > node->room) {
        node->room = length + length / 2 + 16;
        node->text = arena_get(&page->arena, node->room);
    }
    memmove((char *)node->text, text, length);
    node->length = length;
    if (node->parent)
        content_changed(node->parent);
}

static void clear(struct node *node)
{
    while (node->last)
        remove_from_tree(node->last);
}

static void set_content(struct node *node, const char *text, size_t length)
{
    struct node *only = node->first;
    if (only && only == node->last && !only->name && !only->comment && !only->target &&
        length > 0) {
        set_text(only, text, length);
        return;
    }
    clear(node);
    if (length > 0)
        insert(node, new_text(text, length), NULL);
}

void change_attribute(struct node *node, const char *name, const char *value)
{
    struct page *page = script_page();
    enum tag tag = node->tag;
    node_set_attribute(page, node, name, value);
    event_attribute_changed(node, name);
    bool is_source = strcmp(name, "src") == 0 || strcmp(name, "srcset") == 0;
    if (node->control || (tag == TAG_IMG && is_source))
        page_use_node(page, node);
    if (tag == TAG_OPTION)
        content_changed(node);
    if (tag == TAG_IMG && is_source && node->picture) {
        node->picture->is_wanted = true;
        node->picture->is_known = false;
        browser_want_pictures();
    }
    if (!node_is_in_page(node))
        return;
    if (tag == TAG_LINK || tag == TAG_STYLE)
        page->needs_sheets = true;
    if (tag == TAG_SCRIPT && is_source && !node->has_run)
        script_found(node);
    browser_changed();
}

/* --- Tags as text ----------------------------------------------------------------------------- */

#define MOST_KEPT 0x100000

static struct output written; /* its memory is kept for the next time, unless it is that large */

static bool is_raw(const struct node *node)
{
    return has_tag(node, TAG_SCRIPT) || has_tag(node, TAG_STYLE) || has_tag(node, TAG_NOSCRIPT);
}

static void put_attribute(const char *value)
{
    for (const char *start = value;; value++) {
        if (*value && *value != '"' && *value != '&')
            continue;
        put(&written, start, (size_t)(value - start));
        if (!*value)
            return;
        put_text(&written, *value == '"' ? "&quot;" : "&amp;");
        start = value + 1;
    }
}

static void put_plain(const char *text, size_t length)
{
    size_t start = 0;
    for (size_t i = 0; i <= length; i++) {
        if (i < length && text[i] != '<' && text[i] != '>' && text[i] != '&')
            continue;
        put(&written, text + start, i - start);
        if (i < length)
            put_text(&written, text[i] == '<' ? "&lt;" : text[i] == '>' ? "&gt;" : "&amp;");
        start = i + 1;
    }
}

static void open_tag(const struct node *node)
{
    put_text(&written, "<");
    put_text(&written, node->name->text);
    for (const struct attribute *a = node->attributes; a; a = a->next) {
        put_text(&written, " ");
        put_text(&written, a->name->text);
        put_text(&written, "=\"");
        put_attribute(a->value);
        put_text(&written, "\"");
    }
    put_text(&written, ">");
}

static void close_tag(const struct node *node)
{
    if (is_element(node) && !tag_is_void(node->tag)) {
        put_text(&written, "</");
        put_text(&written, node->name->text);
        put_text(&written, ">");
    }
}

static void put_node(const struct node *node)
{
    js_check_stack(); /* the tree is not deep, but templates can be in the content of others */
    if (node->instruction) {
        put_text(&written, "<?");
        put_text(&written, node->instruction->text);
        put_text(&written, " ");
        put(&written, node->comment, node->comment_length);
        put_text(&written, "?>");
    } else if (node->comment) {
        put_text(&written, "<!--");
        put(&written, node->comment, node->comment_length);
        put_text(&written, "-->");
    } else if (!node->name) {
        if (node->parent && is_raw(node->parent))
            put(&written, node->text, node->length);
        else
            put_plain(node->text, node->length);
    } else if (is_element(node)) {
        open_tag(node);
        if (node->content) {
            for (const struct node *child = node->content->first; child; child = child->next)
                put_node(child);
        }
        for (const struct node *child = node->first; child; child = child->next)
            put_node(child);
        close_tag(node);
    }
}

static void start_writing(void)
{
    if (written.room > MOST_KEPT) {
        free(written.text);
        written = (struct output){ 0 };
    }
    written.length = 0;
    written.is_partial = false;
}

static js_value written_value(void)
{
    if (written.is_partial)
        memory_leave();
    js_value value = js_text(written.text ? written.text : "", written.length);
    if (written.room > MOST_KEPT)
        start_writing();
    return value;
}

/* What a <template> has in it is elsewhere. */
static struct node *inside_of(struct node *node)
{
    return has_tag(node, TAG_TEMPLATE) ? node_content(script_page(), node) : node;
}

enum html_part { HTML_INSIDE, HTML_WHOLE };

JS_FUNCTION(get_html)
{
    struct node *node = need_element(self);
    start_writing();
    if (option == HTML_WHOLE) {
        put_node(node);
    } else {
        for (const struct node *child = inside_of(node)->first; child; child = child->next)
            put_node(child);
    }
    return written_value();
}

/* Read tags, and put the result into an element before one that is there, or at the end. */
static void insert_html(struct node *parent, struct node *before, const struct node *around,
                        const char *text, size_t length, bool runs_scripts)
{
    struct page *page = script_page();
    struct node *top = html_parse_part(page, around, text, length);
    for (struct node *node = top; node; node = node_next(node, top)) {
        if (has_tag(node, TAG_SCRIPT))
            node->has_run = !runs_scripts;
        if (has_tag(node, TAG_TEMPLATE) && node != top)
            node_content(page, node);
    }
    while (top->first) {
        struct node *node = top->first;
        node_remove(page, node);
        insert(parent, node, before && before->parent == parent ? before : NULL);
    }
}

static void set_inside(struct node *node, const char *text, size_t length)
{
    bool is_plain = is_raw(node) || has_tag(node, TAG_TEXTAREA) || has_tag(node, TAG_TITLE);
    if (!is_plain) {
        is_plain = true;
        for (size_t i = 0; i < length && is_plain; i++)
            is_plain = text[i] != '<' && text[i] != '&';
    }
    if (is_plain) {
        set_content(node, text, length);
        return;
    }
    clear(node);
    insert_html(node, NULL, node, text, length, false);
}

/* Null is an empty text for most of these properties. */
static const char *text_or_empty(js_value value, size_t *length)
{
    *length = 0;
    return js_is_nothing(value) ? "" : js_to_text(value, length);
}

JS_FUNCTION(set_html)
{
    struct node *node = need_element(self);
    size_t length;
    const char *text = text_or_empty(arguments[0], &length);
    if (option == HTML_INSIDE) {
        set_inside(inside_of(node), text, length);
        return JS_UNDEFINED;
    }
    if (!node->parent)
        js_throw(JS_ERROR, "this element is in no other one");
    insert_html(node->parent, node, node->parent, text, length, false);
    remove_from_tree(node);
    return JS_UNDEFINED;
}

enum place { PLACE_BEFORE, PLACE_START, PLACE_END, PLACE_AFTER };

/* Read where something goes, such as "beforeend". */
static struct node *find_place(struct node *node, js_value value, struct node **before)
{
    static const char *const names[] = { "beforebegin", "afterbegin", "beforeend", "afterend" };
    const char *name = value_text(value);
    int place = 0;
    while (place < 4 && !text_is((struct text){ name, strlen(name) }, names[place]))
        place++;
    bool is_outside = place == PLACE_BEFORE || place == PLACE_AFTER;
    if (place == 4 || (is_outside && !node->parent))
        js_throw(JS_SYNTAX_ERROR, "there is no such place");
    *before = place == PLACE_BEFORE ? node : place == PLACE_START ? node->first
            : place == PLACE_END ? NULL : node->next;
    return is_outside ? node->parent : node;
}

enum inserted { INSERT_HTML, INSERT_ELEMENT, INSERT_TEXT };

JS_FUNCTION(insert_adjacent)
{
    struct node *node = need_element(self), *before;
    struct node *parent = find_place(node, arguments[0], &before);
    size_t length;
    if (option == INSERT_ELEMENT) {
        insert(parent, need_node(arguments[1]), before);
        return arguments[1];
    }
    const char *text = js_to_text(arguments[1], &length);
    if (option == INSERT_TEXT)
        insert(parent, new_text(text, length), before);
    else
        insert_html(parent, before, parent, text, length, false);
    return JS_UNDEFINED;
}

struct node *insert_written(struct node *after, const char *text, size_t length)
{
    struct page *page = script_page();
    struct node *parent = after && after->parent ? after->parent : page->body;
    struct node *next = after && after->parent ? after->next : NULL, *last = after;
    if (!parent)
        return after;
    bool is_in_head = parent->tag == TAG_HEAD && page->body;
    struct node *body = is_in_head ? page->body : parent, *first = is_in_head ? body->first : next;
    struct node *top = html_parse_part(page, body, text, length);
    for (struct node *node; (node = top->first);) {
        /* What cannot be in the head goes to the start of the body. */
        bool is_for_head = is_in_head && (!node->name || node->tag == TAG_SCRIPT ||
                                          node->tag == TAG_STYLE || node->tag == TAG_LINK ||
                                          node->tag == TAG_META);
        node_remove(page, node);
        insert(is_for_head ? parent : body, node, is_for_head ? next : first);
        if (!is_for_head || !last || last->parent == parent)
            last = node;
    }
    return last;
}

/* --- Lists ------------------------------------------------------------------------------------ */

struct list {
    struct node *top;        /* or NULL if it is not needed */
    list_test *fits;         /* or NULL if the list does not change */
    const struct atom *name; /* for the test */
    struct node **nodes;
    int count, room;
    unsigned version; /* of the page when they were found */
};

static bool is_child(const struct node *node, const struct node *top, const struct atom *name)
{
    (void)name;
    return node->parent == top;
}

static bool is_child_element(const struct node *node, const struct node *top,
                             const struct atom *name)
{
    (void)name;
    return node->parent == top && is_element(node);
}

static bool has_name(const struct node *node, const struct node *top, const struct atom *name)
{
    (void)top;
    return is_element(node) && (!name || node->name == name);
}

static bool has_class(const struct node *node, const struct node *top, const struct atom *name)
{
    (void)top;
    for (int i = 0; is_element(node) && i < node->class_count; i++) {
        if (node->classes[i] == name)
            return true;
    }
    return false;
}

static void add_to_list(struct list *list, struct node *node)
{
    if (list->count == list->room) {
        int room = list->room ? 2 * list->room : 16;
        struct node **larger = malloc((size_t)room * sizeof(*larger));
        if (!larger)
            memory_leave();
        if (list->count > 0)
            memcpy(larger, list->nodes, (size_t)list->count * sizeof(*larger));
        free(list->nodes);
        list->nodes = larger;
        list->room = room;
    }
    list->nodes[list->count++] = node;
}

/* Find out again which nodes are in it. */
static struct list *update_list(struct list *list)
{
    unsigned version = script_page()->version;
    if (!list->fits || list->version == version)
        return list;
    list->version = version;
    list->count = 0;
    bool is_flat = list->fits == is_child || list->fits == is_child_element;
    for (struct node *node = list->top->first; node;
         node = is_flat ? node->next : node_next(node, list->top)) {
        if (list->fits(node, list->top, list->name))
            add_to_list(list, node);
    }
    return list;
}

static const struct js_names list_names;

static js_value new_list(struct node *top, list_test *fits, const struct atom *name,
                         struct list **result)
{
    struct list *list = malloc(sizeof(*list));
    if (!list)
        memory_leave();
    *list = (struct list){ .top = top, .fits = fits, .name = name,
                           .version = script_page()->version - 1 };
    *result = list;
    js_value object = js_host_object(!fits || fits == is_child ? dom.node_list : dom.collection,
                                     list, OBJECT_LIST);
    js_set_names(object, &list_names);
    return object;
}

js_value list_object(struct node *top, list_test *fits, const struct atom *name)
{
    struct list *list;
    return new_list(top, fits, name, &list);
}

void list_reached(struct list *list)
{
    if (list->top)
        tree_reached(list->top);
    for (int i = 0; i < list->count && !list->fits; i++) {
        if (list->nodes[i]->target)
            js_mark(list->nodes[i]->target->object);
    }
}

void list_lost(struct list *list)
{
    free(list->nodes);
    free(list);
}

static struct node *find_named(const struct list *list, const char *name)
{
    for (int i = 0; i < list->count; i++) {
        const struct node *node = list->nodes[i];
        const char *other = node->name ? node_attribute(node, "name") : NULL;
        if ((node->name && node->id && strcmp(node->id->text, name) == 0) ||
            (other && strcmp(other, name) == 0))
            return list->nodes[i];
    }
    return NULL;
}

static bool list_get(void *data, const char *name, js_value *value)
{
    const struct list *list = update_list(data);
    if (strcmp(name, "length") == 0) {
        *value = js_number(list->count);
        return true;
    }
    if (is_digit(name[0])) {
        int index = parse_int(name, -1);
        *value = index >= 0 && index < list->count ? node_object(list->nodes[index])
                                                   : JS_UNDEFINED;
        return *value != JS_UNDEFINED;
    }
    struct node *named = list->fits && list->fits != is_child ? find_named(list, name) : NULL;
    if (named)
        *value = node_object(named);
    return named;
}

static bool list_set(void *data, const char *name, js_value value)
{
    (void)data, (void)value;
    return is_digit(name[0]) || strcmp(name, "length") == 0; /* this changes nothing */
}

static void list_names_of(void *data, js_value array)
{
    const struct list *list = update_list(data);
    for (int i = 0; i < list->count; i++) {
        char number[16];
        snprintf(number, sizeof(number), "%d", i);
        js_append(array, js_word(number));
    }
}

static const struct js_names list_names = { list_get, list_set, list_names_of };

JS_FUNCTION(list_item)
{
    struct list *list = js_host_data(self, OBJECT_LIST);
    if (!list)
        js_throw(JS_TYPE_ERROR, "this is no list of nodes");
    update_list(list);
    if (option) {
        struct node *node = find_named(list, value_text(arguments[0]));
        return node_object(node);
    }
    double index = js_to_integer(arguments[0]);
    return index >= 0 && index < list->count ? node_object(list->nodes[(int)index]) : JS_NULL;
}

/* --- Around a node ---------------------------------------------------------------------------- */

enum relative { PARENT, PARENT_ELEMENT, FIRST, LAST, NEXT, PREVIOUS, FIRST_ELEMENT, LAST_ELEMENT,
                NEXT_ELEMENT, PREVIOUS_ELEMENT };

JS_FUNCTION(get_relative)
{
    struct node *node = need_node(self), *found = NULL;
    enum relative relative = (enum relative)option;
    if (is_document(self)) /* there is nothing but the root in the document */
        return relative >= FIRST && relative != NEXT && relative != PREVIOUS &&
                       relative < NEXT_ELEMENT ? node_object(node) : JS_NULL;
    switch (relative) {
    case PARENT:
        return node == script_page()->root ? dom.document : node_object(node->parent);
    case PARENT_ELEMENT:
        found = node->parent && is_element(node->parent) ? node->parent : NULL;
        break;
    case FIRST:            found = node->first; break;
    case LAST:             found = node->last; break;
    case NEXT:             found = node->next; break;
    case PREVIOUS:         found = node->previous; break;
    case FIRST_ELEMENT:    found = node->first; break;
    case LAST_ELEMENT:     found = node->last; break;
    case NEXT_ELEMENT:     found = node->next; break;
    case PREVIOUS_ELEMENT: found = node->previous; break;
    }
    bool is_backwards = relative == LAST_ELEMENT || relative == PREVIOUS_ELEMENT;
    while (relative >= FIRST_ELEMENT && found && !is_element(found))
        found = is_backwards ? found->previous : found->next;
    return node_object(found);
}

JS_FUNCTION(get_children)
{
    struct node *node = need_node(self);
    struct list *list;
    if (is_document(self)) {
        js_value object = new_list(NULL, NULL, NULL, &list);
        add_to_list(list, node);
        return object;
    }
    return list_object(node, option ? is_child_element : is_child, NULL);
}

JS_FUNCTION(count_children)
{
    const struct node *node = need_node(self);
    int children = 0;
    if (is_document(self))
        return js_number(1);
    for (const struct node *child = node->first; child; child = child->next)
        children += is_element(child);
    return js_number(children);
}

JS_FUNCTION(has_child_nodes)
{
    return js_boolean(need_node(self)->first);
}

static bool contains(const struct node *node, const struct node *other)
{
    while (other && other != node)
        other = other->parent;
    return other;
}

JS_FUNCTION(node_contains)
{
    struct node *node = need_node(self), *other = node_of(arguments[0]);
    return js_boolean(other && contains(node, other));
}

JS_FUNCTION(root_node)
{
    struct node *node = need_node(self);
    while (node->parent)
        node = node->parent;
    return node == script_page()->root ? dom.document : node_object(node);
}

JS_FUNCTION(is_connected)
{
    return js_boolean(node_is_in_page(need_node(self)));
}

JS_FUNCTION(is_same_node)
{
    return js_boolean(self == arguments[0]);
}

JS_FUNCTION(compare_position)
{
    enum { DISCONNECTED = 1, PRECEDING = 2, FOLLOWING = 4, CONTAINS = 8, CONTAINED = 16 };
    struct node *node = need_node(self), *other = need_node(arguments[0]);
    if (node == other)
        return js_number(0);
    if (contains(other, node))
        return js_number(CONTAINS | PRECEDING);
    if (contains(node, other))
        return js_number(CONTAINED | FOLLOWING);
    const struct node *a = node, *b = other;
    while (a->parent != b->parent) {
        const struct node **deeper = a->depth > b->depth ? &a : a->depth < b->depth ? &b : NULL;
        if (!deeper) {
            a = a->parent;
            deeper = &b;
        }
        if (!a || !(*deeper)->parent)
            return js_number(DISCONNECTED | PRECEDING);
        *deeper = (*deeper)->parent;
    }
    if (!a->parent)
        return js_number(DISCONNECTED | PRECEDING);
    while (a && a != b)
        a = a->next;
    return js_number(a ? FOLLOWING : PRECEDING);
}

/* --- What a node is --------------------------------------------------------------------------- */

static enum node_type type_of_node(js_value object, const struct node *node)
{
    return is_document(object) ? NODE_DOCUMENT : node->instruction ? NODE_INSTRUCTION
         : node->comment ? NODE_COMMENT
         : !node->name ? NODE_TEXT : node->tag == TAG_FRAGMENT ? NODE_FRAGMENT : NODE_ELEMENT;
}

JS_FUNCTION(get_node_type)
{
    return js_number(type_of_node(self, need_node(self)));
}

static js_value tag_text(struct node *node)
{
    char name[64];
    if (prototype_for(node) == dom.svg_element || node->name->length >= sizeof(name))
        return js_word(node->name->text); /* it is one of a drawing */
    for (size_t i = 0; i <= node->name->length; i++) {
        char c = node->name->text[i];
        name[i] = c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
    }
    return js_word(name);
}

JS_FUNCTION(get_node_name)
{
    struct node *node = need_node(self);
    switch (type_of_node(self, node)) {
    case NODE_INSTRUCTION: return js_word(node->instruction->text);
    case NODE_DOCUMENT: return js_word("#document");
    case NODE_COMMENT:  return js_word("#comment");
    case NODE_TEXT:     return js_word("#text");
    case NODE_FRAGMENT: return js_word("#document-fragment");
    default:            return tag_text(node);
    }
}

JS_FUNCTION(get_local_name)
{
    return js_word(need_element(self)->name->text);
}

JS_FUNCTION(get_namespace)
{
    bool is_drawing = prototype_for(need_element(self)) == dom.svg_element;
    return js_word(is_drawing ? "http://www.w3.org/2000/svg" : "http://www.w3.org/1999/xhtml");
}

static js_value text_of(const struct node *top)
{
    start_writing();
    for (const struct node *node = top->first; node; node = node_next(node, top))
        put(&written, node->text, node->length);
    return written_value();
}

enum { CONTENT_TEXT, CONTENT_VALUE };

JS_FUNCTION(get_content)
{
    const struct node *node = need_node(self);
    if (node->comment)
        return js_text(node->comment, node->comment_length);
    if (!node->name)
        return js_text(node->text, node->length);
    return option == CONTENT_VALUE || is_document(self) ? JS_NULL
                                                        : text_of(inside_of((struct node *)node));
}

JS_FUNCTION(set_node_content)
{
    struct node *node = need_node(self);
    size_t length;
    const char *text = text_or_empty(arguments[0], &length);
    if (!node->name)
        set_text(node, text, length);
    else if (option == CONTENT_TEXT && !is_document(self))
        set_content(inside_of(node), text, length);
    return JS_UNDEFINED;
}

JS_FUNCTION(get_data_length)
{
    return js_get(get_content(self, arguments, 0, CONTENT_VALUE), "length");
}

/* Cut a text in two at a position, and return the second part. */
JS_FUNCTION(split_text)
{
    struct node *node = need_node(self);
    if (node->name || node->comment)
        js_throw(JS_TYPE_ERROR, "this is no text");
    js_value text = js_text(node->text, node->length), position = arguments[0];
    js_value first = js_call(js_get(text, "slice"), text, (js_value[]){ js_number(0), position }, 2);
    js_value second = js_call(js_get(text, "slice"), text, &position, 1);
    size_t length;
    const char *rest = js_to_text(second, &length);
    struct node *other = new_text(rest, length);
    const char *start = js_to_text(first, &length);
    set_text(node, start, length);
    if (node->parent)
        insert(node->parent, other, node->next);
    return node_object(other);
}

/* --- Changing the tree ------------------------------------------------------------------------ */

/* The document has room for nothing else, so what goes into it goes to the end of the page. */
static struct node *need_parent(js_value self)
{
    struct node *node = need_node(self);
    return is_document(self) && script_page()->body ? script_page()->body : node;
}

JS_FUNCTION(append_child)
{
    insert(need_parent(self), need_node(arguments[0]), NULL);
    return arguments[0];
}

JS_FUNCTION(insert_before)
{
    insert(need_parent(self), need_node(arguments[0]),
           js_is_nothing(arguments[1]) ? NULL : need_node(arguments[1]));
    return arguments[0];
}

JS_FUNCTION(remove_child)
{
    struct node *node = need_parent(self), *child = need_node(arguments[0]);
    if (child->parent != node)
        js_throw(JS_ERROR, "the node to remove is not in this element");
    remove_from_tree(child);
    return arguments[0];
}

JS_FUNCTION(replace_child)
{
    struct node *node = need_parent(self), *child = need_node(arguments[1]);
    if (child->parent != node)
        js_throw(JS_ERROR, "the node to replace is not in this element");
    if (arguments[0] != arguments[1]) {
        insert(node, need_node(arguments[0]), child);
        remove_from_tree(child);
    }
    return arguments[1];
}

/* Nodes, or texts that become some, as one fragment. */
static struct node *read_nodes(js_value *arguments, int count)
{
    struct page *page = script_page();
    struct node *fragment = node_new_element(page, tag_name(page, TAG_FRAGMENT), NULL);
    for (int i = 0; i < count; i++) {
        struct node *node = node_of(arguments[i]);
        size_t length;
        if (!node) {
            const char *text = js_to_text(arguments[i], &length);
            node = new_text(text, length);
        }
        insert(fragment, node, NULL);
    }
    return fragment;
}

enum put { PUT_AT_END, PUT_AT_START, PUT_BEFORE, PUT_AFTER, PUT_INSTEAD, PUT_ALL };

JS_FUNCTION(put_nodes)
{
    struct node *node = option == PUT_AT_END || option == PUT_AT_START ? need_parent(self)
                                                                       : need_node(self);
    struct node *parent = option == PUT_AT_END || option == PUT_AT_START || option == PUT_ALL
                              ? node : node->parent;
    if (!parent)
        return JS_UNDEFINED;
    struct node *before = option == PUT_AT_START ? node->first
                        : option == PUT_BEFORE || option == PUT_INSTEAD ? node
                        : option == PUT_AFTER ? node->next : NULL;
    /* The place must not be one of the new nodes, or in one. */
    for (int i = 0; i < count; i++) {
        const struct node *added = node_of(arguments[i]);
        if (added)
            check_parent(parent, added);
        if (before && before != node && added == before) {
            before = before->next;
            i = -1;
        }
    }
    struct node *fragment = read_nodes(arguments, count);
    if (option == PUT_ALL)
        clear(node);
    if (before && before->parent != parent)
        before = NULL;
    insert(parent, fragment, before);
    if (option == PUT_INSTEAD && node->parent == parent && before == node)
        remove_from_tree(node);
    return JS_UNDEFINED;
}

JS_FUNCTION(remove_node)
{
    remove_from_tree(need_node(self));
    return JS_UNDEFINED;
}

/* Copy a node without what is in it. */
static struct node *copy_node(const struct node *node)
{
    struct page *page = script_page();
    if (node->comment) {
        struct node *copy = node_new_comment(page, node->comment, node->comment_length);
        copy->instruction = node->instruction;
        return copy;
    }
    if (!node->name)
        return new_text(node->text, node->length);
    struct node *copy = node_new_element(page, node->name, NULL);
    for (const struct attribute *a = node->attributes; a; a = a->next)
        node_set_attribute(page, copy, a->name->text, a->value);
    copy->has_run = node->has_run;
    return copy;
}

static struct node *copy_tree(const struct node *top)
{
    js_check_stack();
    struct page *page = script_page();
    struct node *result = copy_node(top), *parent = result;
    if (top->name && top->content) { /* a template in a template is rare enough for this */
        for (const struct node *child = top->content->first; child; child = child->next)
            node_insert(page, node_content(page, result), copy_tree(child), NULL);
    }
    for (const struct node *node = top->first; node;) {
        struct node *copy = node->name && node->content ? copy_tree(node) : copy_node(node);
        node_insert(page, parent, copy, NULL);
        if (node->first) {
            node = node->first;
            parent = copy;
            continue;
        }
        while (node != top && !node->next) {
            node = node->parent;
            parent = parent->parent;
        }
        node = node == top ? NULL : node->next;
    }
    return result;
}

JS_FUNCTION(clone_node)
{
    const struct node *node = need_node(option ? arguments[0] : self);
    struct node *copy = js_to_boolean(arguments[option]) ? copy_tree(node) : copy_node(node);
    page_use_nodes(script_page(), copy);
    return node_object(copy);
}

JS_FUNCTION(normalize)
{
    struct node *top = need_node(self);
    for (struct node *node = top->first; node;) {
        struct node *next = node_next(node, top), *after = node->next;
        bool is_text = !node->name && !node->comment;
        if (is_text && after && !after->name && !after->comment) {
            size_t length = node->length + after->length;
            char *both = arena_get(&script_page()->arena, length + 1);
            memcpy(both, node->text, node->length);
            memcpy(both + node->length, after->text, after->length);
            remove_from_tree(after);
            set_text(node, both, length);
            continue;
        }
        if (is_text && node->length == 0)
            remove_from_tree(node);
        node = next;
    }
    return JS_UNDEFINED;
}

/* --- Attributes ------------------------------------------------------------------------------- */

/* The names of attributes are in lower case. */
static const char *attribute_name(js_value value, char name[128])
{
    const char *text = value_text(value);
    size_t length = strlen(text);
    if (length == 0 || length > 127)
        js_throw(JS_ERROR, "this is no name for an attribute");
    for (size_t i = 0; i <= length; i++)
        name[i] = to_lower(text[i]);
    return name;
}

/* `option` is how many arguments come before the name. */
JS_FUNCTION(get_attribute)
{
    char name[128];
    const char *value = node_attribute(need_element(self), attribute_name(arguments[option], name));
    return value ? text_value(value) : JS_NULL;
}

JS_FUNCTION(has_attribute)
{
    char name[128];
    return js_boolean(node_attribute(need_element(self), attribute_name(arguments[option], name)));
}

JS_FUNCTION(set_attribute)
{
    char name[128];
    struct node *node = need_element(self);
    attribute_name(arguments[option], name);
    size_t length;
    change_attribute(node, name, js_to_text(arguments[option + 1], &length));
    return JS_UNDEFINED;
}

JS_FUNCTION(remove_attribute)
{
    char name[128];
    struct node *node = need_element(self);
    attribute_name(arguments[option], name);
    if (node_attribute(node, name))
        change_attribute(node, name, NULL);
    return JS_UNDEFINED;
}

JS_FUNCTION(toggle_attribute)
{
    char name[128];
    struct node *node = need_element(self);
    bool is_there = node_attribute(node, attribute_name(arguments[0], name));
    bool wanted = count > 1 ? js_to_boolean(arguments[1]) : !is_there;
    if (wanted != is_there)
        change_attribute(node, name, wanted ? "" : NULL);
    return js_boolean(wanted);
}

JS_FUNCTION(attribute_names)
{
    js_value array = js_new_array();
    for (const struct attribute *a = need_element(self)->attributes; a; a = a->next)
        js_append(array, js_word(a->name->text));
    return array;
}

JS_FUNCTION(named_item)
{
    js_value value = js_get(self, value_text(arguments[0]));
    return value == JS_UNDEFINED ? JS_NULL : value;
}

JS_FUNCTION(get_attributes)
{
    js_value array = js_new_array();
    for (const struct attribute *a = need_element(self)->attributes; a; a = a->next) {
        js_value object = js_new_object(), name = js_word(a->name->text);
        js_value value = text_value(a->value);
        js_set(object, "name", name);
        js_set(object, "nodeName", name);
        js_set(object, "localName", name);
        js_set(object, "value", value);
        js_set(object, "nodeValue", value);
        js_append(array, object);
        if (!is_digit(a->name->text[0]) && strcmp(a->name->text, "length") != 0)
            js_set(array, a->name->text, object);
    }
    js_set(array, "getNamedItem", js_new_function("getNamedItem", named_item, 1, 0));
    return array;
}

/* --- Finding elements ------------------------------------------------------------------------- */

static const struct selector *read_selector(js_value value)
{
    size_t length;
    const char *text = js_to_text(value, &length);
    const struct selector *list = css_read_selectors(script_page(), (struct text){ text, length });
    if (!list)
        js_throw(JS_SYNTAX_ERROR, "'%s' is no valid selector", text);
    return list;
}

JS_FUNCTION(query_selector)
{
    script_finish_writing();
    struct node *top = need_node(self);
    const struct selector *selectors = read_selector(arguments[0]);
    const struct node *scope = is_element(top) && !is_document(self) ? top : NULL;
    struct list *list = NULL;
    js_value result = option ? new_list(NULL, NULL, NULL, &list) : JS_NULL;
    struct node *node = is_document(self) ? top : top->first;
    for (; node; node = node_next(node, top)) {
        if (!is_element(node) || !selector_matches(node, selectors, scope))
            continue;
        if (!option)
            return node_object(node);
        add_to_list(list, node);
    }
    return result;
}

JS_FUNCTION(matches)
{
    const struct node *node = need_element(self);
    return js_boolean(selector_matches(node, read_selector(arguments[0]), node));
}

JS_FUNCTION(closest)
{
    struct node *node = need_element(self), *scope = node;
    const struct selector *selectors = read_selector(arguments[0]);
    while (node && !(is_element(node) && selector_matches(node, selectors, scope)))
        node = node->parent;
    return node_object(node);
}

static struct atom *atom_of(js_value value, bool is_tag)
{
    char name[128];
    size_t length;
    const char *text = js_to_text(value, &length);
    length = length < sizeof(name) ? length : sizeof(name) - 1;
    for (size_t i = 0; i < length; i++)
        name[i] = is_tag ? to_lower(text[i]) : text[i];
    return page_atom(script_page(), (struct text){ name, length });
}

struct node *find_id(struct node *top, const struct atom *id)
{
    for (struct node *node = top; node; node = node_next(node, top)) {
        if (is_element(node) && node->id == id)
            return node;
    }
    return NULL;
}

JS_FUNCTION(get_element_by_id)
{
    script_finish_writing();
    size_t length;
    const char *text = js_to_text(arguments[0], &length);
    return length == 0 ? JS_NULL
                       : node_object(find_id(need_node(self),
                                             page_atom(script_page(),
                                                       (struct text){ text, length })));
}

JS_FUNCTION(get_by_tag)
{
    script_finish_writing();
    struct node *top = need_node(self);
    size_t length;
    const char *text = js_to_text(arguments[option], &length);
    bool is_any = strcmp(text, "*") == 0;
    const struct atom *name = is_any ? NULL : atom_of(arguments[option], true);
    if (is_document(self) && (is_any || name->tag == TAG_HTML))
        return query_selector(self, (js_value[]){ arguments[option] }, 1, true);
    return list_object(top, has_name, name);
}

/* Write a class as a part of a selector, where only some characters stand for themselves. */
static void put_class(struct output *output, struct text name)
{
    put_text(output, ".");
    for (size_t i = 0; i < name.length; i++) {
        char c = name.start[i], code[8];
        if (is_digit(c) && (i == 0 || (i == 1 && name.start[0] == '-'))) {
            snprintf(code, sizeof(code), "\\%x ", (unsigned)c);
            put_text(output, code);
            continue;
        }
        bool is_plain = is_letter(c) || is_digit(c) || c == '_' || (uint8_t)c >= 0x80 ||
                        (c == '-' && name.length > 1);
        if (!is_plain)
            put_text(output, "\\");
        put(output, &c, 1);
    }
}

JS_FUNCTION(get_by_class)
{
    static struct output selector; /* its memory is kept for the next time */
    script_finish_writing();
    struct node *top = need_node(self);
    size_t length;
    struct text names = { js_to_text(arguments[0], &length), 0 };
    names.length = length;
    names = text_trim(names);
    struct text rest = names, first = text_next(&rest, ' ');
    if (text_trim(rest).length == 0)
        return list_object(top, has_class, page_atom(script_page(), first));
    selector.length = 0; /* there are several */
    selector.is_partial = false;
    for (struct text name; (name = text_next(&names, ' ')).length > 0;)
        put_class(&selector, name);
    if (selector.is_partial)
        memory_leave();
    return query_selector(self, (js_value[]){ js_text(selector.text, selector.length) }, 1, true);
}

static bool is_called(const struct node *node, const struct node *top, const struct atom *name)
{
    (void)top;
    const char *other = is_element(node) ? node_attribute(node, "name") : NULL;
    return other && strcmp(other, name->text) == 0;
}

JS_FUNCTION(get_by_name)
{
    return list_object(script_page()->root, is_called, atom_of(arguments[0], false));
}

/* --- The document ----------------------------------------------------------------------------- */

JS_FUNCTION(create_element)
{
    struct page *page = script_page();
    struct atom *name = atom_of(arguments[option], true);
    if (!is_letter(name->text[0]))
        js_throw(JS_ERROR, "'%s' is no name for an element", name->text);
    struct node *node = node_new_element(page, name, NULL);
    page_use_nodes(page, node);
    if (option && strcmp(value_text(arguments[0]), "http://www.w3.org/2000/svg") == 0)
        return target_object(TARGET_NODE, node, dom.svg_element);
    return node_object(node);
}

enum created { CREATE_TEXT, CREATE_COMMENT, CREATE_FRAGMENT };

static _Noreturn void dom_exception(const char *name, const char *message)
{
    js_value reflect = js_get(js_global(), "Reflect"), arguments = js_new_array();
    js_append(arguments, js_word(message));
    js_append(arguments, js_word(name));
    js_value constructor = js_get(js_global(), "DOMException");
    js_throw_value(js_call(js_get(reflect, "construct"), reflect,
                          (js_value[]){ constructor, arguments }, 2));
}

JS_FUNCTION(create_cdata)
{
    if (count < 1)
        js_throw(JS_TYPE_ERROR, "createCDATASection requires data");
    size_t length;
    js_to_text(arguments[0], &length);
    dom_exception("NotSupportedError", "an HTML document cannot create a CDATA section");
}

/* XML NameStartChar and the extra NameChar ranges. */
static bool instruction_name_start(uint32_t c)
{
    return (c < 0x80 && (is_letter((char)c) || c == ':' || c == '_')) ||
           (c >= 0xc0 && c <= 0xd6) || (c >= 0xd8 && c <= 0xf6) ||
           (c >= 0xf8 && c <= 0x2ff) || (c >= 0x370 && c <= 0x37d) ||
           (c >= 0x37f && c <= 0x1fff) || (c >= 0x200c && c <= 0x200d) ||
           (c >= 0x2070 && c <= 0x218f) || (c >= 0x2c00 && c <= 0x2fef) ||
           (c >= 0x3001 && c <= 0xd7ff) || (c >= 0xf900 && c <= 0xfdcf) ||
           (c >= 0xfdf0 && c <= 0xfffd) || (c >= 0x10000 && c <= 0xeffff);
}

static bool valid_instruction_name(struct text name)
{
    const char *at = name.start, *end = at + name.length;
    if (at == end || !instruction_name_start(utf8_next(&at)))
        return false;
    while (at < end) {
        uint32_t c = utf8_next(&at);
        if (!instruction_name_start(c) && !(c >= '0' && c <= '9') && c != '.' && c != '-' &&
            c != 0xb7 && !(c >= 0x300 && c <= 0x36f) && !(c >= 0x203f && c <= 0x2040))
            return false;
    }
    return true;
}

static struct node *new_instruction(js_value target, js_value data)
{
    struct page *page = script_page();
    size_t length;
    const char *name = js_to_text(target, &length);
    struct text text = { name, length };
    if (!valid_instruction_name(text))
        dom_exception("InvalidCharacterError", "invalid processing instruction target");
    struct atom *instruction = page_atom(page, text);
    const char *value = js_to_text(data, &length);
    if (text_contains((struct text){ value, length }, "?>"))
        dom_exception("InvalidCharacterError", "processing instruction data contains ?>");
    struct node *node = node_new_comment(page, value, length);
    node->instruction = instruction;
    return node;
}

JS_FUNCTION(create_instruction)
{
    if (count < 2)
        js_throw(JS_TYPE_ERROR, "createProcessingInstruction requires a target and data");
    return node_object(new_instruction(arguments[0], arguments[1]));
}

JS_FUNCTION(construct_instruction)
{
    if (count < 1)
        js_throw(JS_TYPE_ERROR, "ProcessingInstruction requires a target");
    struct node *node = new_instruction(arguments[0], arguments[1] == JS_UNDEFINED
                                                       ? js_word("") : arguments[1]);
    return target_object(TARGET_NODE, node, js_made_prototype(dom.instruction));
}

JS_FUNCTION(get_instruction_target)
{
    const struct atom *target = need_node(self)->instruction;
    if (!target)
        js_throw(JS_TYPE_ERROR, "this is no processing instruction");
    return js_word(target->text);
}

JS_FUNCTION(create_node)
{
    struct page *page = script_page();
    size_t length = 0;
    const char *text = option == CREATE_FRAGMENT ? "" : js_to_text(arguments[0], &length);
    struct node *node = option == CREATE_TEXT ? new_text(text, length)
                      : option == CREATE_COMMENT ? node_new_comment(page, text, length)
                                                 : node_new_element(page,
                                                                    tag_name(page, TAG_FRAGMENT),
                                                                    NULL);
    return node_object(node);
}

enum { PART_ROOT, PART_HEAD, PART_BODY, PART_FOCUS };

JS_FUNCTION(get_part)
{
    const struct page *page = script_page();
    struct node *focus = browser_focus();
    return node_object(option == PART_ROOT ? page->root : option == PART_HEAD ? page->head
                       : option == PART_BODY || !focus ? page->body : focus);
}

JS_FUNCTION(get_title)
{
    const char *title = script_page()->title;
    return text_value(title);
}

JS_FUNCTION(set_title)
{
    struct page *page = script_page();
    struct node *node = page->root;
    while (node && !(has_tag(node, TAG_TITLE) && !node_above(node, TAG_SVG)))
        node = node_next(node, page->root);
    size_t length;
    if (!node) {
        node = node_new_element(page, tag_name(page, TAG_TITLE), NULL);
        insert(page->head, node, NULL);
    }
    const char *text = js_to_text(arguments[0], &length);
    set_content(node, text, length);
    return JS_UNDEFINED;
}

static bool is_form(const struct node *node, const struct node *top, const struct atom *name)
{
    (void)top, (void)name;
    return has_tag(node, TAG_FORM);
}

static bool is_image(const struct node *node, const struct node *top, const struct atom *name)
{
    (void)top, (void)name;
    return has_tag(node, TAG_IMG);
}

static bool is_link(const struct node *node, const struct node *top, const struct atom *name)
{
    (void)top, (void)name;
    return (has_tag(node, TAG_A) || has_tag(node, TAG_AREA)) && node_attribute(node, "href");
}

static bool is_script(const struct node *node, const struct node *top, const struct atom *name)
{
    (void)top, (void)name;
    return has_tag(node, TAG_SCRIPT);
}

JS_FUNCTION(get_collection)
{
    static list_test *const tests[] = { is_form, is_image, is_link, is_script };
    return list_object(script_page()->root, tests[option], NULL);
}

JS_FUNCTION(return_argument)
{
    need_node(arguments[0]);
    remove_from_tree(need_node(arguments[0]));
    return arguments[0];
}

JS_FUNCTION(owner_document)
{
    need_node(self);
    return is_document(self) ? JS_NULL : dom.document;
}

JS_FUNCTION(element_from_point)
{
    int x, y;
    browser_layout();
    browser_position(&x, &y);
    double left = js_to_number(arguments[0]), top = js_to_number(arguments[1]);
    const struct page *page = script_page();
    if (!page->box || !(left >= 0 && left < 20000) || !(top >= 0 && top < 20000))
        return JS_NULL;
    struct node *node = page_find(page, x + zoomed((int)left), y + zoomed((int)top));
    while (node && !is_element(node))
        node = node->parent;
    return node_object(node ? node : page->body);
}

JS_FUNCTION(template_content)
{
    return node_object(node_content(script_page(), need_element(self)));
}

/* --- At the start ----------------------------------------------------------------------------- */

static void add_node_members(js_value prototype)
{
    static const struct js_member members[] = {
        { "parentNode", get_relative, -1, PARENT },
        { "parentElement", get_relative, -1, PARENT_ELEMENT },
        { "firstChild", get_relative, -1, FIRST },
        { "lastChild", get_relative, -1, LAST },
        { "nextSibling", get_relative, -1, NEXT },
        { "previousSibling", get_relative, -1, PREVIOUS },
        { "childNodes", get_children, -1, false },
        { "hasChildNodes", has_child_nodes, 0 },
        { "contains", node_contains, 1 },
        { "getRootNode", root_node, 0 },
        { "isConnected", is_connected, -1 },
        { "isSameNode", is_same_node, 1 },
        { "compareDocumentPosition", compare_position, 1 },
        { "ownerDocument", owner_document, -1 },
        { "nodeType", get_node_type, -1 },
        { "nodeName", get_node_name, -1 },
        { "nodeValue", get_content, -1, CONTENT_VALUE, set_node_content },
        { "textContent", get_content, -1, CONTENT_TEXT, set_node_content },
        { "appendChild", append_child, 1 },
        { "insertBefore", insert_before, 2 },
        { "removeChild", remove_child, 1 },
        { "replaceChild", replace_child, 2 },
        { "cloneNode", clone_node, 1, false },
        { "normalize", normalize, 0 },
        /* These are not for all nodes, but that does no harm. */
        { "before", put_nodes, 0, PUT_BEFORE },
        { "after", put_nodes, 0, PUT_AFTER },
        { "replaceWith", put_nodes, 0, PUT_INSTEAD },
        { "remove", remove_node, 0 },
        { "nextElementSibling", get_relative, -1, NEXT_ELEMENT },
        { "previousElementSibling", get_relative, -1, PREVIOUS_ELEMENT },
    };
    static const struct {
        const char *name;
        int number;
    } constants[] = {
        { "ELEMENT_NODE", NODE_ELEMENT }, { "TEXT_NODE", NODE_TEXT },
        { "CDATA_SECTION_NODE", NODE_CDATA }, { "PROCESSING_INSTRUCTION_NODE", NODE_INSTRUCTION },
        { "COMMENT_NODE", NODE_COMMENT }, { "DOCUMENT_NODE", NODE_DOCUMENT },
        { "DOCUMENT_FRAGMENT_NODE", NODE_FRAGMENT }, { "DOCUMENT_POSITION_DISCONNECTED", 1 },
        { "DOCUMENT_POSITION_PRECEDING", 2 }, { "DOCUMENT_POSITION_FOLLOWING", 4 },
        { "DOCUMENT_POSITION_CONTAINS", 8 }, { "DOCUMENT_POSITION_CONTAINED_BY", 16 },
    };
    JS_ADD_MEMBERS(prototype, members);
    for (size_t i = 0; i < sizeof(constants) / sizeof(constants[0]); i++) {
        js_set(prototype, constants[i].name, js_number(constants[i].number));
        js_set(js_get(prototype, "constructor"), constants[i].name,
               js_number(constants[i].number));
    }
}

/* What the document, fragments and elements have in common. */
static void add_parent_members(js_value prototype)
{
    static const struct js_member members[] = {
        { "children", get_children, -1, true },
        { "childElementCount", count_children, -1 },
        { "firstElementChild", get_relative, -1, FIRST_ELEMENT },
        { "lastElementChild", get_relative, -1, LAST_ELEMENT },
        { "append", put_nodes, 0, PUT_AT_END },
        { "prepend", put_nodes, 0, PUT_AT_START },
        { "replaceChildren", put_nodes, 0, PUT_ALL },
        { "querySelector", query_selector, 1, false },
        { "querySelectorAll", query_selector, 1, true },
    };
    JS_ADD_MEMBERS(prototype, members);
}

static void add_element_members(js_value prototype)
{
    static const struct js_member members[] = {
        { "tagName", get_node_name, -1 },
        { "localName", get_local_name, -1 },
        { "namespaceURI", get_namespace, -1 },
        { "innerHTML", get_html, -1, HTML_INSIDE, set_html },
        { "outerHTML", get_html, -1, HTML_WHOLE, set_html },
        { "insertAdjacentHTML", insert_adjacent, 2, INSERT_HTML },
        { "insertAdjacentElement", insert_adjacent, 2, INSERT_ELEMENT },
        { "insertAdjacentText", insert_adjacent, 2, INSERT_TEXT },
        { "getAttribute", get_attribute, 1, 0 },
        { "getAttributeNS", get_attribute, 2, 1 },
        { "hasAttribute", has_attribute, 1, 0 },
        { "hasAttributeNS", has_attribute, 2, 1 },
        { "setAttribute", set_attribute, 2, 0 },
        { "setAttributeNS", set_attribute, 3, 1 },
        { "removeAttribute", remove_attribute, 1, 0 },
        { "removeAttributeNS", remove_attribute, 2, 1 },
        { "toggleAttribute", toggle_attribute, 2 },
        { "getAttributeNames", attribute_names, 0 },
        { "attributes", get_attributes, -1 },
        { "matches", matches, 1 },
        { "webkitMatchesSelector", matches, 1 },
        { "closest", closest, 1 },
        { "getElementsByTagName", get_by_tag, 1, 0 },
        { "getElementsByTagNameNS", get_by_tag, 2, 1 },
        { "getElementsByClassName", get_by_class, 1 },
    };
    JS_ADD_MEMBERS(prototype, members);
}

static void add_document_members(js_value prototype)
{
    static const struct js_member members[] = {
        { "getElementById", get_element_by_id, 1 },
        { "getElementsByTagName", get_by_tag, 1, 0 },
        { "getElementsByTagNameNS", get_by_tag, 2, 1 },
        { "getElementsByClassName", get_by_class, 1 },
        { "getElementsByName", get_by_name, 1 },
        { "createElement", create_element, 1, 0 },
        { "createElementNS", create_element, 2, 1 },
        { "createTextNode", create_node, 1, CREATE_TEXT },
        { "createCDATASection", create_cdata, 1 },
        { "createProcessingInstruction", create_instruction, 2 },
        { "createComment", create_node, 1, CREATE_COMMENT },
        { "createDocumentFragment", create_node, 0, CREATE_FRAGMENT },
        { "importNode", clone_node, 2, true },
        { "adoptNode", return_argument, 1 },
        { "documentElement", get_part, -1, PART_ROOT },
        { "scrollingElement", get_part, -1, PART_ROOT },
        { "head", get_part, -1, PART_HEAD },
        { "body", get_part, -1, PART_BODY },
        { "activeElement", get_part, -1, PART_FOCUS },
        { "title", get_title, -1, 0, set_title },
        { "forms", get_collection, -1, 0 },
        { "images", get_collection, -1, 1 },
        { "links", get_collection, -1, 2 },
        { "scripts", get_collection, -1, 3 },
        { "elementFromPoint", element_from_point, 2 },
    };
    JS_ADD_MEMBERS(prototype, members);
}

void dom_mark(void)
{
    dom.round++;
    const js_value values[] = { dom.text, dom.comment, dom.instruction, dom.fragment, dom.element,
                                dom.html_element, dom.svg_element, dom.node_list,
                                dom.collection, dom.document };
    for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); i++)
        js_mark(values[i]);
}

void dom_open(void)
{
    static const struct js_member data_members[] = {
        { "data", get_content, -1, CONTENT_VALUE, set_node_content },
        { "length", get_data_length, -1 },
        { "splitText", split_text, 1 },
    };
    static const struct js_member list_members[] = {
        { "item", list_item, 1, false },
        { "namedItem", list_item, 1, true },
    };
    static const struct js_member content = { "content", template_content, -1 };
    static const struct js_member instruction_target = { "target", get_instruction_target, -1 };
    dom.text = dom.comment = dom.fragment = dom.element = dom.html_element = JS_UNDEFINED;
    dom.svg_element = dom.node_list = dom.collection = dom.document = JS_UNDEFINED;
    dom.instruction = JS_UNDEFINED;
    js_value node = js_add_class("Node", NULL, 0, event_target_prototype());
    add_node_members(node);
    js_value data = js_add_class("CharacterData", NULL, 0, node);
    JS_ADD_MEMBERS(data, data_members);
    dom.text = js_add_class("Text", NULL, 0, data);
    js_add_class("CDATASection", NULL, 0, dom.text);
    dom.comment = js_add_class("Comment", NULL, 0, data);
    dom.instruction = js_add_class("ProcessingInstruction", construct_instruction, 2, data);
    js_add_members(dom.instruction, &instruction_target, 1);
    dom.fragment = js_add_class("DocumentFragment", NULL, 0, node);
    add_parent_members(dom.fragment);
    js_set(dom.fragment, "getElementById", js_new_function("getElementById", get_element_by_id,
                                                           1, 0));
    dom.element = js_add_class("Element", NULL, 0, node);
    add_parent_members(dom.element);
    add_element_members(dom.element);
    dom.html_element = js_add_class("HTMLElement", NULL, 0, dom.element);
    dom.svg_element = js_add_class("SVGElement", NULL, 0, dom.element);
    dom.node_list = js_add_class("NodeList", NULL, 0, JS_UNDEFINED);
    JS_ADD_MEMBERS(dom.node_list, list_members);
    dom.collection = js_add_class("HTMLCollection", NULL, 0, JS_UNDEFINED);
    JS_ADD_MEMBERS(dom.collection, list_members);
    elements_open(dom.element, dom.html_element);
    js_add_members(element_prototype(TAG_TEMPLATE), &content, 1);

    js_value document = js_add_class("Document", NULL, 0, node);
    add_parent_members(document);
    add_document_members(document);
    events_add_handlers(document);
    dom.document = target_object(TARGET_DOCUMENT, NULL, document);
    js_set(js_global(), "document", dom.document);
}
