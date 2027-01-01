#include "scripts.h"

/*
 * What scripts can do with elements besides changing the tree: properties that stand for
 * attributes, the fields of forms, styles, and where something is on the page.
 */

/* --- Properties for attributes ---------------------------------------------------------------- */

enum reflection {
    REFLECT_TEXT,
    REFLECT_ADDRESS, /* it is completed */
    REFLECT_NUMBER,
    REFLECT_SWITCH,  /* what counts is whether the attribute is there */
};

/* The tag is TAG_OTHER for those that all elements have. */
static const struct {
    enum tag tag;
    const char *property, *attribute;
    enum reflection type;
    const char *other; /* what it is without the attribute, or NULL */
} reflected[] = {
    { TAG_OTHER, "id", "id" }, { TAG_OTHER, "className", "class" }, { TAG_OTHER, "title", "title" },
    { TAG_OTHER, "lang", "lang" }, { TAG_OTHER, "dir", "dir" }, { TAG_OTHER, "role", "role" },
    { TAG_OTHER, "slot", "slot" }, { TAG_OTHER, "nonce", "nonce" },
    { TAG_OTHER, "hidden", "hidden", REFLECT_SWITCH },
    { TAG_OTHER, "tabIndex", "tabindex", REFLECT_NUMBER, "-1" },
    { TAG_OTHER, "ariaLabel", "aria-label" }, { TAG_OTHER, "ariaHidden", "aria-hidden" },
    { TAG_OTHER, "ariaExpanded", "aria-expanded" },
    { TAG_A, "href", "href", REFLECT_ADDRESS }, { TAG_A, "target", "target" },
    { TAG_A, "rel", "rel" }, { TAG_A, "download", "download" }, { TAG_A, "type", "type" },
    { TAG_A, "name", "name" }, { TAG_AREA, "href", "href", REFLECT_ADDRESS },
    { TAG_IMG, "src", "src", REFLECT_ADDRESS }, { TAG_IMG, "srcset", "srcset" },
    { TAG_IMG, "sizes", "sizes" }, { TAG_IMG, "alt", "alt" }, { TAG_IMG, "name", "name" },
    { TAG_IMG, "loading", "loading", REFLECT_TEXT, "eager" },
    { TAG_IMG, "currentSrc", "src", REFLECT_ADDRESS },
    { TAG_IMG, "crossOrigin", "crossorigin" },
    { TAG_INPUT, "type", "type", REFLECT_TEXT, "text" }, { TAG_INPUT, "name", "name" },
    { TAG_INPUT, "placeholder", "placeholder" }, { TAG_INPUT, "min", "min" },
    { TAG_INPUT, "max", "max" }, { TAG_INPUT, "step", "step" }, { TAG_INPUT, "pattern", "pattern" },
    { TAG_INPUT, "accept", "accept" }, { TAG_INPUT, "autocomplete", "autocomplete" },
    { TAG_INPUT, "src", "src", REFLECT_ADDRESS }, { TAG_INPUT, "alt", "alt" },
    { TAG_INPUT, "size", "size", REFLECT_NUMBER, "20" },
    { TAG_INPUT, "maxLength", "maxlength", REFLECT_NUMBER, "-1" },
    { TAG_INPUT, "required", "required", REFLECT_SWITCH },
    { TAG_INPUT, "readOnly", "readonly", REFLECT_SWITCH },
    { TAG_INPUT, "multiple", "multiple", REFLECT_SWITCH },
    { TAG_INPUT, "autofocus", "autofocus", REFLECT_SWITCH },
    { TAG_INPUT, "disabled", "disabled", REFLECT_SWITCH },
    { TAG_INPUT, "defaultValue", "value" },
    { TAG_INPUT, "defaultChecked", "checked", REFLECT_SWITCH },
    { TAG_BUTTON, "type", "type", REFLECT_TEXT, "submit" }, { TAG_BUTTON, "name", "name" },
    { TAG_BUTTON, "disabled", "disabled", REFLECT_SWITCH },
    { TAG_SELECT, "name", "name" }, { TAG_SELECT, "disabled", "disabled", REFLECT_SWITCH },
    { TAG_SELECT, "multiple", "multiple", REFLECT_SWITCH },
    { TAG_SELECT, "required", "required", REFLECT_SWITCH },
    { TAG_SELECT, "size", "size", REFLECT_NUMBER, "0" },
    { TAG_TEXTAREA, "name", "name" }, { TAG_TEXTAREA, "placeholder", "placeholder" },
    { TAG_TEXTAREA, "rows", "rows", REFLECT_NUMBER, "2" },
    { TAG_TEXTAREA, "cols", "cols", REFLECT_NUMBER, "20" },
    { TAG_TEXTAREA, "maxLength", "maxlength", REFLECT_NUMBER, "-1" },
    { TAG_TEXTAREA, "disabled", "disabled", REFLECT_SWITCH },
    { TAG_TEXTAREA, "readOnly", "readonly", REFLECT_SWITCH },
    { TAG_TEXTAREA, "required", "required", REFLECT_SWITCH },
    { TAG_OPTION, "label", "label" }, { TAG_OPTION, "disabled", "disabled", REFLECT_SWITCH },
    { TAG_OPTION, "defaultSelected", "selected", REFLECT_SWITCH },
    { TAG_OPTGROUP, "label", "label" }, { TAG_OPTGROUP, "disabled", "disabled", REFLECT_SWITCH },
    { TAG_FORM, "action", "action", REFLECT_ADDRESS }, { TAG_FORM, "name", "name" },
    { TAG_FORM, "method", "method", REFLECT_TEXT, "get" }, { TAG_FORM, "target", "target" },
    { TAG_FORM, "enctype", "enctype", REFLECT_TEXT, "application/x-www-form-urlencoded" },
    { TAG_FORM, "noValidate", "novalidate", REFLECT_SWITCH },
    { TAG_FIELDSET, "name", "name" }, { TAG_FIELDSET, "disabled", "disabled", REFLECT_SWITCH },
    { TAG_LABEL, "htmlFor", "for" },
    { TAG_LINK, "href", "href", REFLECT_ADDRESS }, { TAG_LINK, "rel", "rel" },
    { TAG_LINK, "media", "media" }, { TAG_LINK, "type", "type" }, { TAG_LINK, "as", "as" },
    { TAG_LINK, "disabled", "disabled", REFLECT_SWITCH },
    { TAG_LINK, "crossOrigin", "crossorigin" },
    { TAG_SCRIPT, "src", "src", REFLECT_ADDRESS }, { TAG_SCRIPT, "type", "type" },
    { TAG_SCRIPT, "async", "async", REFLECT_SWITCH },
    { TAG_SCRIPT, "defer", "defer", REFLECT_SWITCH },
    { TAG_SCRIPT, "noModule", "nomodule", REFLECT_SWITCH },
    { TAG_SCRIPT, "crossOrigin", "crossorigin" }, { TAG_SCRIPT, "charset", "charset" },
    { TAG_STYLE, "media", "media" }, { TAG_STYLE, "type", "type" },
    { TAG_IFRAME, "src", "src", REFLECT_ADDRESS }, { TAG_IFRAME, "name", "name" },
    { TAG_IFRAME, "width", "width" }, { TAG_IFRAME, "height", "height" },
    { TAG_META, "name", "name" }, { TAG_META, "content", "content" },
    { TAG_META, "httpEquiv", "http-equiv" },
    { TAG_TD, "colSpan", "colspan", REFLECT_NUMBER, "1" },
    { TAG_TD, "rowSpan", "rowspan", REFLECT_NUMBER, "1" },
    { TAG_OL, "start", "start", REFLECT_NUMBER, "1" },
    { TAG_OL, "reversed", "reversed", REFLECT_SWITCH },
    { TAG_LI, "value", "value", REFLECT_NUMBER, "0" },
    { TAG_DETAILS, "open", "open", REFLECT_SWITCH }, { TAG_DIALOG, "open", "open", REFLECT_SWITCH },
};

static js_value resolved(const char *address)
{
    char full[URL_SIZE];
    bool is_valid = url_resolve(script_page()->base, address, full);
    return text_value(is_valid ? full : address);
}

JS_FUNCTION(get_reflected)
{
    const char *value = node_attribute(need_element(self), reflected[option].attribute);
    const char *other = reflected[option].other;
    switch (reflected[option].type) {
    case REFLECT_SWITCH:
        return js_boolean(value);
    case REFLECT_NUMBER:
        return js_number(parse_int(value ? value : other, parse_int(other, 0)));
    case REFLECT_ADDRESS:
        return value ? resolved(value) : text_value("");
    default:
        return text_value(value ? value : other);
    }
}

JS_FUNCTION(set_reflected)
{
    struct node *node = need_element(self);
    const char *name = reflected[option].attribute;
    size_t length;
    if (reflected[option].type == REFLECT_SWITCH) {
        bool is_set = js_to_boolean(arguments[0]);
        if (is_set != (node_attribute(node, name) != NULL))
            change_attribute(node, name, is_set ? "" : NULL);
        return JS_UNDEFINED;
    }
    change_attribute(node, name, js_to_text(arguments[0], &length));
    return JS_UNDEFINED;
}

/* --- Classes ---------------------------------------------------------------------------------- */

static struct output text; /* that is put together. The memory is kept for the next time. */

static void start_text(void)
{
    text.length = 0;
    text.is_partial = false;
}

/* The text with a terminator. */
static const char *finish_text(void)
{
    put(&text, "", 1);
    if (text.is_partial)
        memory_leave();
    return text.text;
}

static struct node *need_data(js_value self, enum object_type type)
{
    struct node *node = js_host_data(self, type);
    if (!node)
        js_throw(JS_TYPE_ERROR, "this function is for another object");
    return node;
}

static const struct atom *class_atom(js_value value)
{
    size_t length;
    const char *name = js_to_text(value, &length);
    for (size_t i = 0; i < length; i++) {
        if (is_blank(name[i]))
            js_throw(JS_ERROR, "there is a blank in the name of the class");
    }
    if (length == 0)
        js_throw(JS_SYNTAX_ERROR, "the name of the class is empty");
    return page_atom(script_page(), (struct text){ name, length });
}

static bool has_class(const struct node *node, const struct atom *name)
{
    for (int i = 0; i < node->class_count; i++) {
        if (node->classes[i] == name)
            return true;
    }
    return false;
}

/* Put `added` in the place of `removed`. Both can be NULL. */
static void change_classes(struct node *node, const struct atom *removed, const struct atom *added)
{
    start_text();
    bool is_done = !added;
    for (int i = 0; i < node->class_count || !is_done; i++) {
        const struct atom *name = i < node->class_count ? node->classes[i] : added;
        if (name == removed && !is_done)
            name = added;
        else if (name == removed)
            continue;
        is_done |= name == added;
        put_text(&text, text.length > 0 ? " " : "");
        put(&text, name->text, name->length);
    }
    change_attribute(node, "class", finish_text());
}

enum { CLASS_ADD, CLASS_REMOVE };

JS_FUNCTION(classes_change)
{
    struct node *node = need_data(self, OBJECT_CLASSES);
    for (int i = 0; i < count; i++) {
        const struct atom *name = class_atom(arguments[i]);
        if (has_class(node, name) == (option == CLASS_REMOVE))
            change_classes(node, option == CLASS_REMOVE ? name : NULL,
                           option == CLASS_REMOVE ? NULL : name);
    }
    return JS_UNDEFINED;
}

JS_FUNCTION(classes_toggle)
{
    struct node *node = need_data(self, OBJECT_CLASSES);
    const struct atom *name = class_atom(arguments[0]);
    bool is_there = has_class(node, name);
    bool wanted = count > 1 && arguments[1] != JS_UNDEFINED ? js_to_boolean(arguments[1])
                                                            : !is_there;
    if (wanted != is_there)
        change_classes(node, wanted ? NULL : name, wanted ? name : NULL);
    return js_boolean(wanted);
}

JS_FUNCTION(classes_contain)
{
    const struct node *node = need_data(self, OBJECT_CLASSES);
    size_t length;
    const char *name = js_to_text(arguments[0], &length);
    return js_boolean(has_class(node, page_atom(script_page(), (struct text){ name, length })));
}

JS_FUNCTION(classes_replace)
{
    struct node *node = need_data(self, OBJECT_CLASSES);
    const struct atom *old = class_atom(arguments[0]), *new = class_atom(arguments[1]);
    if (!has_class(node, old))
        return JS_FALSE;
    change_classes(node, old, has_class(node, new) ? NULL : new);
    return JS_TRUE;
}

JS_FUNCTION(classes_text)
{
    return text_value(node_attribute(need_data(self, OBJECT_CLASSES), "class"));
}

JS_FUNCTION(classes_set_text)
{
    change_attribute(need_data(self, OBJECT_CLASSES), "class", value_text(arguments[0]));
    return JS_UNDEFINED;
}

static bool classes_get(void *data, const char *name, js_value *value)
{
    const struct node *node = data;
    int index = is_digit(name[0]) ? parse_int(name, -1) : -1;
    if (strcmp(name, "length") == 0)
        *value = js_number(node->class_count);
    else if (index >= 0 && index < node->class_count)
        *value = js_word(node->classes[index]->text);
    else
        return false;
    return true;
}

static bool set_nothing(void *data, const char *name, js_value value)
{
    (void)data, (void)name, (void)value;
    return false;
}

/* --- Attributes such as data-name ------------------------------------------------------------- */

/* Make "data-two-words" of "twoWords". Returns false if it is too long. */
static bool data_name(const char *name, char result[128])
{
    size_t length = strlen("data-");
    memcpy(result, "data-", length);
    for (; *name; name++) {
        if (length > 124)
            return false;
        bool is_capital = *name >= 'A' && *name <= 'Z';
        if (is_capital)
            result[length++] = '-';
        result[length++] = to_lower(*name);
    }
    result[length] = '\0';
    return true;
}

static bool dataset_get(void *data, const char *name, js_value *value)
{
    char attribute[128];
    const char *found = data_name(name, attribute) ? node_attribute(data, attribute) : NULL;
    if (found)
        *value = text_value(found);
    return found;
}

static bool dataset_set(void *data, const char *name, js_value value)
{
    char attribute[128];
    size_t length;
    if (!data_name(name, attribute))
        return false;
    change_attribute(data, attribute, value == JS_EMPTY ? NULL : js_to_text(value, &length));
    return true;
}

static void dataset_list(void *data, js_value array)
{
    const struct node *node = data;
    for (const struct attribute *a = node->attributes; a; a = a->next) {
        char name[128];
        size_t length = 0;
        if (strncmp(a->name->text, "data-", 5) != 0)
            continue;
        for (const char *c = a->name->text + 5; *c && length < sizeof(name) - 1; c++) {
            bool is_word = *c == '-' && c[1] >= 'a' && c[1] <= 'z';
            c += is_word;
            name[length++] = is_word ? (char)(*c - 'a' + 'A') : *c;
        }
        js_append(array, js_text(name, length));
    }
}

/* --- The attribute `style` -------------------------------------------------------------------- */

/* Cut off the next declaration, which ends with a semicolon that is not in quotes or brackets. */
static bool next_declaration(struct text *rest, struct text *name, struct text *value)
{
    while (rest->length > 0) {
        size_t length = 0, colon = 0;
        int depth = 0;
        char quote = '\0';
        for (; length < rest->length; length++) {
            char c = rest->start[length];
            if (quote)
                quote = c == quote ? '\0' : quote;
            else if (c == '"' || c == '\'')
                quote = c;
            else if (c == '(' || c == ')')
                depth += c == '(' ? 1 : -1;
            else if (c == ';' && depth <= 0)
                break;
            else if (c == ':' && !colon)
                colon = length;
        }
        struct text all = { rest->start, length };
        length += length < rest->length;
        rest->start += length, rest->length -= length;
        if (!colon)
            continue;
        *name = text_trim((struct text){ all.start, colon });
        *value = text_trim((struct text){ all.start + colon + 1, all.length - colon - 1 });
        if (name->length > 0)
            return true;
    }
    return false;
}

/* Cut off "!important" at the end. Returns whether it was there. */
static bool cut_important(struct text *value)
{
    static const char word[] = "!important";
    size_t length = strlen(word);
    if (value->length <= length ||
        !text_is((struct text){ value->start + value->length - length, length }, word))
        return false;
    value->length -= length;
    *value = text_trim(*value);
    return true;
}

static struct text own_style(const struct node *node)
{
    const char *style = node_attribute(node, "style");
    return (struct text){ style ? style : "", style ? strlen(style) : 0 };
}

/* The last one counts. Returns false if there is none. */
static bool find_declaration(const struct node *node, const char *wanted, struct text *value,
                             bool *is_important)
{
    struct text rest = own_style(node), name, next;
    bool is_there = false;
    while (next_declaration(&rest, &name, &next)) {
        if (!text_is(name, wanted))
            continue;
        *value = next;
        *is_important = cut_important(value);
        is_there = true;
    }
    return is_there;
}

/* Without a value, the property goes away. */
static void change_style(struct node *node, const char *wanted, const char *value,
                         bool is_important)
{
    struct text rest = own_style(node), name, other;
    start_text();
    while (next_declaration(&rest, &name, &other)) {
        if (text_is(name, wanted))
            continue;
        put(&text, name.start, name.length);
        put_text(&text, ": ");
        put(&text, other.start, other.length);
        put_text(&text, "; ");
    }
    if (value[0]) {
        put_text(&text, wanted);
        put_text(&text, ": ");
        put_text(&text, value);
        put_text(&text, is_important ? " !important; " : "; ");
    }
    text.length -= text.length > 0; /* the last space */
    const char *all = finish_text(), *before = node_attribute(node, "style");
    if (!before || strcmp(all, before) != 0)
        change_attribute(node, "style", all);
}

/* Properties that scripts use, but that have no effect here. */
static bool is_other_property(const char *name)
{
    static const char *const names[] = {
        "transform", "transform-origin", "transition", "transition-duration", "transition-property",
        "transition-delay", "transition-timing-function", "animation", "animation-name",
        "animation-duration", "animation-play-state", "animation-delay", "cursor", "pointer-events",
        "user-select", "will-change", "filter", "backdrop-filter", "touch-action", "perspective",
        "backface-visibility", "clip", "clip-path", "zoom", "resize", "outline", "outline-offset",
        "text-shadow", "text-overflow", "overflow-x", "overflow-y", "scroll-behavior", "contain",
        "mix-blend-mode", "direction", "page-break-after", "column-count", "columns", "appearance",
        "-webkit-transform", "-webkit-transition", "-webkit-animation", "-webkit-user-select",
        "-webkit-transform-origin", "-ms-transform", "-moz-transform", "table-layout", "isolation",
        "overscroll-behavior", "stroke-dasharray", "stroke-dashoffset", "word-spacing", "quotes",
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strcmp(names[i], name) == 0)
            return true;
    }
    return false;
}

/* Make "font-size" of "fontSize". Returns false if there is no such property. */
static bool style_name(const char *name, char result[128])
{
    size_t length = 0;
    if (strcmp(name, "cssFloat") == 0)
        name = "float";
    if (strncmp(name, "webkit", 6) == 0 || strncmp(name, "ms", 2) == 0)
        result[length++] = '-';
    for (; *name; name++) {
        if (length > 124)
            return false;
        bool is_capital = *name >= 'A' && *name <= 'Z';
        if (is_capital)
            result[length++] = '-';
        result[length++] = to_lower(*name);
    }
    result[length] = '\0';
    return (result[0] == '-' && result[1] == '-') || is_other_property(result) ||
           property_find((struct text){ result, length }) >= 0;
}

static js_value style_value(const struct node *node, const char *name)
{
    struct text value;
    bool is_important;
    return find_declaration(node, name, &value, &is_important)
               ? js_text(value.start, value.length) : text_value("");
}

static bool style_get(void *data, const char *name, js_value *value)
{
    char property[128];
    if (is_digit(name[0])) {
        struct text rest = own_style(data), found, other;
        int index = parse_int(name, 0);
        while (index >= 0 && next_declaration(&rest, &found, &other))
            index--;
        *value = index < 0 ? js_text(found.start, found.length) : JS_UNDEFINED;
        return true;
    }
    if (!style_name(name, property))
        return false;
    *value = style_value(data, property);
    return true;
}

static bool style_set(void *data, const char *name, js_value value)
{
    char property[128];
    size_t length;
    if (!style_name(name, property))
        return false;
    const char *new = value == JS_EMPTY || value == JS_NULL ? "" : js_to_text(value, &length);
    /* A number without a unit has no meaning for most of them, so nothing happens then. */
    int known = property_find((struct text){ property, strlen(property) });
    if (known >= 0 && new[0] && !text_contains((struct text){ new, strlen(new) }, "var(")) {
        struct declarations list = { .arena = &script_page()->layout };
        list.end = &list.first;
        if (!value_parse(&list, known, (struct text){ new, strlen(new) }))
            return true;
    }
    change_style(data, property, new, false);
    return true;
}

JS_FUNCTION(style_get_text)
{
    return text_value(node_attribute(need_data(self, OBJECT_STYLE), "style"));
}

JS_FUNCTION(style_set_text)
{
    change_attribute(need_data(self, OBJECT_STYLE), "style", value_text(arguments[0]));
    return JS_UNDEFINED;
}

JS_FUNCTION(style_length)
{
    struct text rest = own_style(need_data(self, OBJECT_STYLE)), name, value;
    int number = 0;
    while (next_declaration(&rest, &name, &value))
        number++;
    return js_number(number);
}

/* The name of a property as it is written in style sheets. */
static const char *sheet_name(js_value value, char result[128])
{
    const char *name = value_text(value);
    size_t length = 0;
    bool is_own = name[0] == '-' && name[1] == '-'; /* upper and lower case matter for these */
    for (; name[length] && length < 127; length++)
        result[length] = is_own ? name[length] : to_lower(name[length]);
    result[length] = '\0';
    return result;
}

JS_FUNCTION(style_get_property)
{
    char name[128];
    return style_value(need_data(self, OBJECT_STYLE), sheet_name(arguments[0], name));
}

JS_FUNCTION(style_get_priority)
{
    char name[128];
    struct text value;
    bool is_important = false;
    find_declaration(need_data(self, OBJECT_STYLE), sheet_name(arguments[0], name), &value,
                     &is_important);
    return js_word(is_important ? "important" : "");
}

JS_FUNCTION(style_set_property)
{
    char name[128];
    size_t length;
    struct node *node = need_data(self, OBJECT_STYLE);
    sheet_name(arguments[0], name);
    bool is_important = strcmp(value_text(arguments[2]), "important") == 0;
    change_style(node, name, js_is_nothing(arguments[1]) ? "" : js_to_text(arguments[1], &length),
                 is_important);
    return JS_UNDEFINED;
}

JS_FUNCTION(style_remove_property)
{
    char name[128];
    struct node *node = need_data(self, OBJECT_STYLE);
    js_value before = style_value(node, sheet_name(arguments[0], name));
    change_style(node, name, "", false);
    return before;
}

/* --- Where something is ----------------------------------------------------------------------- */

static struct area join(struct area a, struct area b)
{
    if (a.width < 0)
        return b;
    int right = a.x + a.width > b.x + b.width ? a.x + a.width : b.x + b.width;
    int bottom = a.y + a.height > b.y + b.height ? a.y + a.height : b.y + b.height;
    int x = a.x < b.x ? a.x : b.x, y = a.y < b.y ? a.y : b.y;
    return (struct area){ x, y, right - x, bottom - y };
}

/* The area of an element such as <b>, which can be on several lines. */
static struct area inline_area(const struct box *box)
{
    struct area area = { 0, 0, -1, 0 };
    const struct box *around = box;
    while (around && !around->has_lines)
        around = around->parent;
    for (const struct line *line = around ? around->lines : NULL; line; line = line->next) {
        for (const struct fragment *part = line->first; part; part = part->next) {
            const struct box *inside = part->box;
            while (inside && inside != box)
                inside = inside->parent;
            if (!inside)
                continue;
            bool is_text = part->box->type == BOX_TEXT;
            int up = is_text ? part->box->style->font->ascent : 0;
            area = join(area, (struct area){ part->x, part->y - up, part->width, part->height });
        }
    }
    return area.width < 0 ? (struct area){ 0 } : area;
}

/* On the page, in pixels of the screen. Returns false if it cannot be seen. */
static bool find_area(const struct node *node, struct area *area)
{
    browser_layout();
    const struct box *box = node->box;
    *area = (struct area){ 0 };
    if (!box || !node_is_in_page(node))
        return false;
    *area = box->type == BOX_INLINE ? inline_area(box)
                                    : (struct area){ box->x, box->y, box->width, box->height };
    return true;
}

/* From the pixels of the screen to those of the page, where there can be fractions. */
static double scaled(int pixels)
{
    return (double)pixels * 100 / script_page()->zoom;
}

static js_value new_rectangle(struct area area)
{
    js_value object = js_new_object();
    int x, y;
    browser_position(&x, &y);
    double left = scaled(area.x - x), top = scaled(area.y - y);
    double width = scaled(area.width), height = scaled(area.height);
    js_set(object, "x", js_number(left));
    js_set(object, "y", js_number(top));
    js_set(object, "left", js_number(left));
    js_set(object, "top", js_number(top));
    js_set(object, "width", js_number(width));
    js_set(object, "height", js_number(height));
    js_set(object, "right", js_number(left + width));
    js_set(object, "bottom", js_number(top + height));
    return object;
}

JS_FUNCTION(get_rectangle)
{
    struct area area;
    bool is_there = find_area(need_element(self), &area);
    if (!option)
        return is_there ? new_rectangle(area) : new_rectangle((struct area){ 0 });
    js_value array = js_new_array();
    if (is_there)
        js_append(array, new_rectangle(area));
    return array;
}

/* The element that offsetLeft and offsetTop are relative to. */
static struct node *offset_parent(const struct node *node)
{
    struct node *around = node->parent;
    while (around && around->tag != TAG_BODY &&
           (!around->style || around->style->position == POSITION_STATIC) &&
           around->tag != TAG_TD && around->tag != TAG_TH && around->tag != TAG_TABLE)
        around = around->parent;
    return around;
}

enum measure { OFFSET_LEFT, OFFSET_TOP, OFFSET_WIDTH, OFFSET_HEIGHT, CLIENT_WIDTH, CLIENT_HEIGHT,
               CLIENT_LEFT, CLIENT_TOP, SCROLL_WIDTH, SCROLL_HEIGHT, SCROLL_LEFT, SCROLL_TOP };

static bool is_whole_page(const struct node *node)
{
    return node == script_page()->root || (node == script_page()->body && script_page()->is_old);
}

static int measure_page(enum measure measure)
{
    const struct page *page = script_page();
    int x, y;
    browser_position(&x, &y);
    switch (measure) {
    case CLIENT_WIDTH:  return page->view_width;
    case CLIENT_HEIGHT: return page->view_height;
    case SCROLL_WIDTH:  return page->width;
    case SCROLL_HEIGHT: return page->height > page->view_height ? page->height : page->view_height;
    case SCROLL_LEFT:   return x;
    case SCROLL_TOP:    return y;
    default:            return 0;
    }
}

JS_FUNCTION(get_measure)
{
    const struct node *node = need_element(self), *around;
    enum measure measure = (enum measure)option;
    struct area area, outer = { 0 };
    if (!find_area(node, &area))
        return js_number(0);
    const struct box *box = node->box;
    bool is_body = node == script_page()->body &&
                   (measure == SCROLL_TOP || measure == SCROLL_HEIGHT);
    if (measure >= CLIENT_WIDTH && (is_whole_page(node) || is_body))
        return js_number(unzoomed(measure_page(measure)));
    int borders_x = box->type == BOX_INLINE ? 0 : box->border[SIDE_LEFT] + box->border[SIDE_RIGHT];
    int borders_y = box->type == BOX_INLINE ? 0 : box->border[SIDE_TOP] + box->border[SIDE_BOTTOM];
    int inside_x = area.x + borders_x + (area.width - borders_x);
    int value = 0;
    switch (measure) {
    case OFFSET_LEFT:
    case OFFSET_TOP:
        around = offset_parent(node);
        if (around && around->tag != TAG_BODY)
            find_area(around, &outer);
        value = measure == OFFSET_LEFT ? area.x - outer.x : area.y - outer.y;
        break;
    case OFFSET_WIDTH:  value = area.width; break;
    case OFFSET_HEIGHT: value = area.height; break;
    case CLIENT_WIDTH:  value = area.width - borders_x; break;
    case CLIENT_HEIGHT: value = area.height - borders_y; break;
    case CLIENT_LEFT:   value = borders_x ? box->border[SIDE_LEFT] : 0; break;
    case CLIENT_TOP:    value = borders_y ? box->border[SIDE_TOP] : 0; break;
    case SCROLL_WIDTH:
        value = box->bounds.x + box->bounds.width - area.x;
        value = value > inside_x - area.x - borders_x ? value : area.width - borders_x;
        break;
    case SCROLL_HEIGHT:
        value = box->bounds.y + box->bounds.height - area.y;
        value = value > area.height - borders_y ? value : area.height - borders_y;
        break;
    default:
        break; /* only the page as a whole can scroll */
    }
    return js_number(unzoomed(value));
}

JS_FUNCTION(set_scroll)
{
    const struct node *node = need_element(self);
    int x, y, value = zoomed(js_to_int32(arguments[0]));
    if (!is_whole_page(node) && node != script_page()->body)
        return JS_UNDEFINED;
    browser_position(&x, &y);
    browser_scroll(option == SCROLL_LEFT ? value : x, option == SCROLL_TOP ? value : y);
    return JS_UNDEFINED;
}

JS_FUNCTION(get_offset_parent)
{
    struct node *node = need_element(self);
    browser_layout();
    return node->box ? node_object(offset_parent(node)) : JS_NULL;
}

JS_FUNCTION(scroll_into_view)
{
    struct area area;
    int x, y;
    js_value options = arguments[0];
    js_value block = js_is(options, JS_OBJECT) ? js_get(options, "block") : JS_UNDEFINED;
    const char *place = value_text(block);
    if (!find_area(need_element(self), &area))
        return JS_UNDEFINED;
    browser_position(&x, &y);
    int height = script_page()->view_height, above = height - area.height;
    if (strcmp(place, "nearest") == 0) {
        if (area.y >= y && area.y + area.height <= y + height)
            return JS_UNDEFINED;
        browser_scroll(x, area.y < y ? area.y : area.y - above);
    } else {
        browser_scroll(x, strcmp(place, "center") == 0 ? area.y - above / 2
                       : strcmp(place, "end") == 0 || options == JS_FALSE ? area.y - above
                                                                          : area.y);
    }
    return JS_UNDEFINED;
}

/* --- What an element looks like --------------------------------------------------------------- */

static js_value pixels(int value)
{
    char result[24];
    int hundredths = (int)(scaled(value) * 100 + (value < 0 ? -0.5 : 0.5));
    int rest = hundredths < 0 ? -hundredths % 100 : hundredths % 100;
    if (rest == 0)
        snprintf(result, sizeof(result), "%dpx", hundredths / 100);
    else
        snprintf(result, sizeof(result), "%s%d.%02dpx", hundredths < 0 ? "-" : "",
                 (hundredths < 0 ? -hundredths : hundredths) / 100, rest);
    return js_word(result);
}

static js_value colour_value(uint32_t colour)
{
    char result[32];
    unsigned red = colour >> 16 & 0xFF, green = colour >> 8 & 0xFF, blue = colour & 0xFF;
    if (colour >> 24 == 0)
        return js_word("rgba(0, 0, 0, 0)");
    snprintf(result, sizeof(result), "rgb(%u, %u, %u)", red, green, blue);
    return js_word(result);
}

static bool starts_with(const char *name, const char *start)
{
    return strncmp(name, start, strlen(start)) == 0;
}

/* The side that the name of a property ends with, or 0. */
static int side_of(const char *name)
{
    static const char *const sides[] = { "top", "right", "bottom", "left" };
    for (int i = 0; i < SIDES; i++) {
        if (text_contains((struct text){ name, strlen(name) }, sides[i]))
            return i;
    }
    return 0;
}

static js_value word_of(const char *property, int index)
{
    struct text word = property_word(property_find((struct text){ property, strlen(property) }),
                                     index);
    return js_text(word.start, word.length);
}

static js_value computed_value(struct node *node, const char *name)
{
    browser_layout();
    const struct style *style = node->style;
    const struct box *box = node->box;
    char result[32];
    if (name[0] == '-' && name[1] == '-') {
        for (const struct variable *v = style ? style->variables : NULL; v; v = v->next) {
            if (strcmp(v->name->text, name) == 0)
                return js_text(v->value.start, v->value.length);
        }
        return text_value("");
    }
    if (!style) /* it is not in the page, or in something that is hidden */
        return strcmp(name, "display") == 0 ? js_word("none") : style_value(node, name);
    const struct { const char *name; int value; } words[] = {
        { "display", style->display }, { "position", style->position }, { "float", style->floating },
        { "clear", style->clear }, { "overflow", style->overflow }, { "text-align", style->align },
        { "white-space", style->white_space }, { "text-transform", style->transform },
        { "visibility", style->visibility }, { "flex-direction", style->flex_direction },
        { "flex-wrap", style->flex_wrap }, { "box-sizing", style->border_box },
        { "list-style-type", style->list_type },
    };
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
        if (strcmp(name, words[i].name) == 0)
            return word_of(name, words[i].value);
    }
    if (strcmp(name, "color") == 0)
        return colour_value(style->colour | 0xFF000000);
    if (strcmp(name, "background-color") == 0)
        return colour_value(style->background);
    if (strcmp(name, "font-size") == 0)
        return pixels(style->font_size / SIZE_UNIT);
    if (strcmp(name, "font-weight") == 0)
        return js_word(style->bold ? "700" : "400");
    if (strcmp(name, "font-style") == 0)
        return js_word(style->italic ? "italic" : "normal");
    if (strcmp(name, "font-family") == 0)
        return js_word(style->family == FAMILY_MONO ? "monospace"
                       : style->family == FAMILY_SANS ? "sans-serif" : "serif");
    if (strcmp(name, "opacity") == 0)
        return js_word(style->is_transparent ? "0" : "1");
    if (strcmp(name, "z-index") == 0) {
        snprintf(result, sizeof(result), "%d", style->z_index);
        return js_word(style->position == POSITION_STATIC ? "auto" : result);
    }
    if (strcmp(name, "width") == 0 || strcmp(name, "height") == 0) {
        bool is_width = name[0] == 'w';
        if (!box || box->type == BOX_INLINE)
            return js_word("auto");
        struct area area = box_content(box);
        if (style->border_box)
            area = (struct area){ 0, 0, box->width, box->height };
        return pixels(is_width ? area.width : area.height);
    }
    int side = side_of(name);
    if (starts_with(name, "margin-"))
        return pixels(box && box->type != BOX_INLINE ? box->margin[side]
                                                     : size_in(style->margin[side], 0));
    if (starts_with(name, "padding-"))
        return pixels(box && box->type != BOX_INLINE ? box->padding[side]
                                                     : size_in(style->padding[side], 0));
    if (starts_with(name, "border-") && text_contains((struct text){ name, strlen(name) }, "-width"))
        return pixels(size_in(style->border_width[side], 0));
    if (starts_with(name, "border-") && text_contains((struct text){ name, strlen(name) }, "-color"))
        return colour_value(style->border_colour[side]);
    static const char *const sides[] = { "top", "right", "bottom", "left" };
    for (int i = 0; i < SIDES; i++) {
        if (strcmp(name, sides[i]) == 0)
            return style->offset[i].kind != SIZE_LENGTH || style->offset[i].percent
                       ? js_word("auto") : pixels(size_in(style->offset[i], 0));
    }
    return style_value(node, name);
}

static bool computed_get(void *data, const char *name, js_value *value)
{
    char property[128];
    if (!style_name(name, property))
        return false;
    *value = computed_value(data, property);
    return true;
}

JS_FUNCTION(computed_get_property)
{
    char name[128];
    return computed_value(need_data(self, OBJECT_COMPUTED_STYLE), sheet_name(arguments[0], name));
}

/* --- Objects for these ------------------------------------------------------------------------ */

static struct {
    js_value classes, style, computed_style; /* prototypes */
    js_value tags[TAG_COUNT];
} elements;

js_value element_prototype(enum tag tag)
{
    return elements.tags[tag];
}

void elements_mark(void)
{
    js_mark(elements.classes);
    js_mark(elements.style);
    js_mark(elements.computed_style);
    for (int i = 0; i < TAG_COUNT; i++)
        js_mark(elements.tags[i]);
}

JS_FUNCTION(get_part_object)
{
    static const struct js_names class_names = { classes_get, set_nothing, NULL };
    static const struct js_names data_names = { dataset_get, dataset_set, dataset_list };
    static const struct js_names style_names = { style_get, style_set, NULL };
    struct node *node = need_element(self);
    enum object_type type = (enum object_type)option;
    js_value object = js_host_object(type == OBJECT_CLASSES ? elements.classes
                                     : type == OBJECT_STYLE ? elements.style
                                     : js_get(js_get(js_global(), "Object"), "prototype"),
                                     node, option);
    js_set_names(object, type == OBJECT_CLASSES ? &class_names
                         : type == OBJECT_STYLE ? &style_names : &data_names);
    return object;
}

/* Setting `style` or `classList` itself means the text of the attribute. */
JS_FUNCTION(set_part_object)
{
    size_t length;
    change_attribute(need_element(self), option == OBJECT_STYLE ? "style" : "class",
                     js_to_text(arguments[0], &length));
    return JS_UNDEFINED;
}

js_value computed_style(struct node *node)
{
    static const struct js_names names = { computed_get, set_nothing, NULL };
    js_value object = js_host_object(elements.computed_style, node, OBJECT_COMPUTED_STYLE);
    js_set_names(object, &names);
    return object;
}

/* --- Forms ------------------------------------------------------------------------------------ */

static struct node *need_control(js_value self)
{
    struct node *node = need_element(self);
    if (!node->control)
        js_throw(JS_TYPE_ERROR, "this is no field of a form");
    return node;
}

JS_FUNCTION(get_value)
{
    struct text value = control_text(script_page(), need_control(self));
    return js_text(value.start, value.length);
}

JS_FUNCTION(set_value)
{
    struct node *node = need_control(self);
    size_t length;
    const char *value = arguments[0] == JS_NULL ? "" : js_to_text(arguments[0], &length);
    control_set_text(script_page(), node, value);
    if (node->control->type == CONTROL_BUTTON)
        browser_changed();
    else
        browser_redraw();
    return JS_UNDEFINED;
}

JS_FUNCTION(get_checked)
{
    return js_boolean(need_control(self)->control->is_checked);
}

JS_FUNCTION(set_checked)
{
    struct node *node = need_control(self);
    bool is_checked = js_to_boolean(arguments[0]);
    if (is_checked && node->control->type == CONTROL_RADIO)
        control_choose(script_page(), node);
    node->control->is_checked = is_checked;
    node->control->is_changed = true;
    browser_changed(); /* the style can depend on it */
    return JS_UNDEFINED;
}

static int option_index(struct node *select, const struct node *option)
{
    const struct node *other;
    for (int i = 0; (other = select_option(select, i)); i++) {
        if (other == option)
            return i;
    }
    return -1;
}

JS_FUNCTION(get_selected_index)
{
    struct node *node = need_control(self);
    return js_number(option_index(node, node->control->chosen));
}

static void choose_option(struct node *select, struct node *option)
{
    select->control->chosen = option;
    select->control->is_changed = true;
    browser_redraw();
}

JS_FUNCTION(set_selected_index)
{
    struct node *node = need_control(self);
    int index = js_to_int32(arguments[0]);
    choose_option(node, index >= 0 ? select_option(node, index) : NULL);
    return JS_UNDEFINED;
}

static bool is_option(const struct node *node, const struct node *top, const struct atom *name)
{
    (void)top, (void)name;
    return node->name && node->tag == TAG_OPTION;
}

JS_FUNCTION(get_options)
{
    return list_object(need_control(self), is_option, NULL);
}

JS_FUNCTION(get_option_value)
{
    const struct node *node = need_element(self);
    const char *value = node_attribute(node, option ? "label" : "value");
    return text_value(value ? value : node_text(&script_page()->layout, node));
}

JS_FUNCTION(set_option_value)
{
    size_t length;
    change_attribute(need_element(self), "value", js_to_text(arguments[0], &length));
    return JS_UNDEFINED;
}

JS_FUNCTION(get_option_text)
{
    return text_value(node_text(&script_page()->layout, need_element(self)));
}

JS_FUNCTION(get_selected)
{
    struct node *node = need_element(self), *select = node_above(node, TAG_SELECT);
    return js_boolean(select && select->control ? select->control->chosen == node
                                                : node_attribute(node, "selected") != NULL);
}

JS_FUNCTION(set_selected)
{
    struct node *node = need_element(self), *select = node_above(node, TAG_SELECT);
    bool is_selected = js_to_boolean(arguments[0]);
    if (!select || !select->control)
        node_set_attribute(script_page(), node, "selected", is_selected ? "" : NULL);
    else if (is_selected || select->control->chosen == node)
        choose_option(select, is_selected ? node : select_option(select, 0));
    return JS_UNDEFINED;
}

JS_FUNCTION(get_option_index)
{
    struct node *node = need_element(self), *select = node_above(node, TAG_SELECT);
    return js_number(select ? option_index(select, node) : 0);
}

JS_FUNCTION(get_form)
{
    return node_object(control_form(script_page(), need_element(self)));
}

static bool is_in_form(const struct node *node, const struct node *top, const struct atom *name)
{
    (void)top, (void)name;
    return node->name && node->control;
}

JS_FUNCTION(get_elements)
{
    return list_object(need_element(self), is_in_form, NULL);
}

/* Of several with one name, this is the one that is chosen. */
static bool form_get(void *data, const char *name, js_value *value)
{
    const struct target *target = data;
    struct node *top = target->node, *found = NULL;
    for (struct node *node = top; node; node = node_next(node, top)) {
        const char *own = node->name && node->control ? node_attribute(node, "name") : NULL;
        if (own && strcmp(own, name) == 0 && (!found || node->control->is_checked))
            found = node;
    }
    if (found)
        *value = node_object(found);
    return found;
}

const struct js_names form_names = { form_get, set_nothing, NULL };

JS_FUNCTION(submit)
{
    struct node *form = need_element(self), *button = node_of(arguments[0]);
    if (option && !event_simple("submit", form, EVENT_GOES_UP | EVENT_CAN_BE_PREVENTED))
        return JS_UNDEFINED;
    browser_send(form, button && button->control ? button : NULL);
    return JS_UNDEFINED;
}

JS_FUNCTION(reset_form)
{
    struct node *form = need_element(self);
    if (event_simple("reset", form, EVENT_GOES_UP | EVENT_CAN_BE_PREVENTED)) {
        controls_reset(script_page(), form);
        browser_changed();
    }
    return JS_UNDEFINED;
}

JS_FUNCTION(select_text)
{
    struct node *node = need_control(self);
    browser_set_focus(node);
    if (node->control->field)
        node->control->field->selected = true;
    browser_redraw();
    return JS_UNDEFINED;
}

JS_FUNCTION(get_cursor)
{
    const struct control *control = need_control(self)->control;
    int position = control->field ? control->field->cursor : control->cursor;
    int length = control->field ? control->field->length : control->length;
    if (control->field && control->field->selected)
        position = option ? length : 0;
    return js_number(position);
}

JS_FUNCTION(set_cursor)
{
    struct control *control = need_control(self)->control;
    int position = js_to_int32(arguments[0]);
    double end = count > 1 ? js_to_number(arguments[1]) : 0; /* this can change the text */
    int length = control->field ? control->field->length : control->length;
    position = position < 0 ? 0 : position > length ? length : position;
    if (control->field) {
        control->field->cursor = position;
        control->field->selected = count > 1 && position == 0 && length > 0 && end >= length;
    } else {
        control->cursor = position;
    }
    browser_redraw();
    return JS_UNDEFINED;
}

JS_FUNCTION(get_label_control)
{
    return node_object(control_of_label(script_page(), need_element(self)));
}

/* --- Using an element ------------------------------------------------------------------------- */

JS_FUNCTION(click_element)
{
    browser_click(need_element(self));
    return JS_UNDEFINED;
}

JS_FUNCTION(focus_element)
{
    struct node *node = need_element(self);
    if (option && control_takes_text(node))
        browser_set_focus(node);
    else if (!option && browser_focus() == node)
        browser_set_focus(NULL);
    return JS_UNDEFINED;
}

/* --- Pictures --------------------------------------------------------------------------------- */

enum { PICTURE_NATURAL_WIDTH, PICTURE_NATURAL_HEIGHT, PICTURE_WIDTH, PICTURE_HEIGHT };

JS_FUNCTION(get_picture_size)
{
    const struct node *node = need_element(self);
    const struct picture *picture = node->picture;
    if (option >= PICTURE_WIDTH) {
        struct area area;
        bool is_width = option == PICTURE_WIDTH;
        const char *wanted = node_attribute(node, is_width ? "width" : "height");
        if (find_area(node, &area)) {
            area = box_content(node->box);
            return js_number(unzoomed(is_width ? area.width : area.height));
        }
        if (wanted)
            return js_number(parse_int(wanted, 0));
    }
    bool is_width = option == PICTURE_NATURAL_WIDTH || option == PICTURE_WIDTH;
    return js_number(!picture || picture->state == PICTURE_FAILED ? 0
                     : is_width ? picture->width : picture->height);
}

JS_FUNCTION(set_picture_size)
{
    size_t length;
    change_attribute(need_element(self), option == PICTURE_WIDTH ? "width" : "height",
                     js_to_text(arguments[0], &length));
    return JS_UNDEFINED;
}

JS_FUNCTION(get_complete)
{
    const struct picture *picture = need_element(self)->picture;
    return js_boolean(!picture || picture->state == PICTURE_READY ||
                      picture->state == PICTURE_FAILED);
}

JS_FUNCTION(image_new)
{
    struct page *page = script_page();
    struct node *node = node_new_element(page, tag_name(page, TAG_IMG), NULL);
    size_t length;
    if (arguments[0] != JS_UNDEFINED)
        node_set_attribute(page, node, "width", js_to_text(arguments[0], &length));
    if (arguments[1] != JS_UNDEFINED)
        node_set_attribute(page, node, "height", js_to_text(arguments[1], &length));
    return node_object(node);
}

/* new Option(text, value) */
JS_FUNCTION(option_new)
{
    struct page *page = script_page();
    struct node *node = node_new_element(page, tag_name(page, TAG_OPTION), NULL);
    js_value object = node_object(node);
    size_t length;
    if (arguments[0] != JS_UNDEFINED)
        js_set(object, "textContent", arguments[0]);
    if (arguments[1] != JS_UNDEFINED)
        node_set_attribute(page, node, "value", js_to_text(arguments[1], &length));
    if (js_to_boolean(arguments[2]) || js_to_boolean(arguments[3]))
        node_set_attribute(page, node, "selected", "");
    return object;
}

/* --- At the start ----------------------------------------------------------------------------- */

static void add_objects(void)
{
    static const struct js_member classes[] = {
        { "add", classes_change, 1, CLASS_ADD },
        { "remove", classes_change, 1, CLASS_REMOVE },
        { "toggle", classes_toggle, 2 },
        { "contains", classes_contain, 1 },
        { "replace", classes_replace, 2 },
        { "value", classes_text, -1, 0, classes_set_text },
        { "toString", classes_text, 0 },
    };
    static const struct js_member style[] = {
        { "cssText", style_get_text, -1, 0, style_set_text },
        { "length", style_length, -1 },
        { "getPropertyValue", style_get_property, 1 },
        { "getPropertyPriority", style_get_priority, 1 },
        { "setProperty", style_set_property, 3 },
        { "removeProperty", style_remove_property, 1 },
    };
    static const struct js_member computed[] = {
        { "getPropertyValue", computed_get_property, 1 },
    };
    elements.classes = js_add_class("DOMTokenList", NULL, 0, JS_UNDEFINED);
    JS_ADD_MEMBERS(elements.classes, classes);
    elements.style = js_add_class("CSSStyleDeclaration", NULL, 0, JS_UNDEFINED);
    JS_ADD_MEMBERS(elements.style, style);
    elements.computed_style = js_add_class("ComputedStyle", NULL, 0, JS_UNDEFINED);
    JS_ADD_MEMBERS(elements.computed_style, computed);
}

static void add_general(js_value element)
{
    static const struct js_member members[] = {
        { "classList", get_part_object, -1, OBJECT_CLASSES, set_part_object },
        { "style", get_part_object, -1, OBJECT_STYLE, set_part_object },
        { "dataset", get_part_object, -1, OBJECT_DATASET },
        { "getBoundingClientRect", get_rectangle, 0, false },
        { "getClientRects", get_rectangle, 0, true },
        { "offsetLeft", get_measure, -1, OFFSET_LEFT },
        { "offsetTop", get_measure, -1, OFFSET_TOP },
        { "offsetWidth", get_measure, -1, OFFSET_WIDTH },
        { "offsetHeight", get_measure, -1, OFFSET_HEIGHT },
        { "clientLeft", get_measure, -1, CLIENT_LEFT },
        { "clientTop", get_measure, -1, CLIENT_TOP },
        { "clientWidth", get_measure, -1, CLIENT_WIDTH },
        { "clientHeight", get_measure, -1, CLIENT_HEIGHT },
        { "scrollWidth", get_measure, -1, SCROLL_WIDTH },
        { "scrollHeight", get_measure, -1, SCROLL_HEIGHT },
        { "scrollLeft", get_measure, -1, SCROLL_LEFT, set_scroll },
        { "scrollTop", get_measure, -1, SCROLL_TOP, set_scroll },
        { "offsetParent", get_offset_parent, -1 },
        { "scrollIntoView", scroll_into_view, 1 },
        { "click", click_element, 0 },
        { "focus", focus_element, 0, true },
        { "blur", focus_element, 0, false },
    };
    JS_ADD_MEMBERS(element, members);
    events_add_handlers(element);
}

static void add_controls(void)
{
    static const struct js_member value = { "value", get_value, -1, 0, set_value };
    static const struct js_member form = { "form", get_form, -1 };
    static const struct js_member input[] = {
        { "checked", get_checked, -1, 0, set_checked },
    };
    static const struct js_member cursor[] = {
        { "select", select_text, 0 },
        { "selectionStart", get_cursor, -1, 0, set_cursor },
        { "selectionEnd", get_cursor, -1, 1, set_cursor },
        { "setSelectionRange", set_cursor, 2 },
    };
    static const struct js_member select[] = {
        { "selectedIndex", get_selected_index, -1, 0, set_selected_index },
        { "options", get_options, -1 },
    };
    static const struct js_member options[] = {
        { "value", get_option_value, -1, 0, set_option_value },
        { "text", get_option_text, -1 },
        { "selected", get_selected, -1, 0, set_selected },
        { "index", get_option_index, -1 },
    };
    static const struct js_member forms[] = {
        { "elements", get_elements, -1 },
        { "submit", submit, 0, false },
        { "requestSubmit", submit, 1, true },
        { "reset", reset_form, 0 },
    };
    static const struct js_member label = { "control", get_label_control, -1 };
    static const enum tag with_value[] = { TAG_INPUT, TAG_BUTTON, TAG_SELECT, TAG_TEXTAREA };
    for (size_t i = 0; i < sizeof(with_value) / sizeof(with_value[0]); i++) {
        js_add_members(elements.tags[with_value[i]], &value, 1);
        js_add_members(elements.tags[with_value[i]], &form, 1);
    }
    js_add_members(elements.tags[TAG_OPTION], &form, 1);
    js_add_members(elements.tags[TAG_LABEL], &form, 1);
    js_add_members(elements.tags[TAG_LABEL], &label, 1);
    JS_ADD_MEMBERS(elements.tags[TAG_INPUT], input);
    JS_ADD_MEMBERS(elements.tags[TAG_INPUT], cursor);
    JS_ADD_MEMBERS(elements.tags[TAG_TEXTAREA], cursor);
    JS_ADD_MEMBERS(elements.tags[TAG_SELECT], select);
    JS_ADD_MEMBERS(elements.tags[TAG_OPTION], options);
    JS_ADD_MEMBERS(elements.tags[TAG_FORM], forms);
}

static void add_pictures(void)
{
    static const struct js_member members[] = {
        { "naturalWidth", get_picture_size, -1, PICTURE_NATURAL_WIDTH },
        { "naturalHeight", get_picture_size, -1, PICTURE_NATURAL_HEIGHT },
        { "width", get_picture_size, -1, PICTURE_WIDTH, set_picture_size },
        { "height", get_picture_size, -1, PICTURE_HEIGHT, set_picture_size },
        { "complete", get_complete, -1 },
    };
    JS_ADD_MEMBERS(elements.tags[TAG_IMG], members);
    js_value image = js_add_class("Image", image_new, 2, JS_UNDEFINED);
    js_value option = js_add_class("Option", option_new, 4, JS_UNDEFINED);
    (void)image, (void)option;
}

void elements_open(js_value element, js_value html_element)
{
    static const struct {
        enum tag tag;
        const char *name; /* or NULL for that of the one before */
    } classes[] = {
        { TAG_A, "HTMLAnchorElement" }, { TAG_AREA, "HTMLAreaElement" },
        { TAG_IMG, "HTMLImageElement" }, { TAG_INPUT, "HTMLInputElement" },
        { TAG_BUTTON, "HTMLButtonElement" }, { TAG_SELECT, "HTMLSelectElement" },
        { TAG_TEXTAREA, "HTMLTextAreaElement" }, { TAG_OPTION, "HTMLOptionElement" },
        { TAG_OPTGROUP, "HTMLOptGroupElement" }, { TAG_FORM, "HTMLFormElement" },
        { TAG_FIELDSET, "HTMLFieldSetElement" }, { TAG_LABEL, "HTMLLabelElement" },
        { TAG_LINK, "HTMLLinkElement" }, { TAG_SCRIPT, "HTMLScriptElement" },
        { TAG_STYLE, "HTMLStyleElement" }, { TAG_IFRAME, "HTMLIFrameElement" },
        { TAG_META, "HTMLMetaElement" }, { TAG_TD, "HTMLTableCellElement" }, { TAG_TH, NULL },
        { TAG_TR, "HTMLTableRowElement" }, { TAG_TABLE, "HTMLTableElement" },
        { TAG_TBODY, "HTMLTableSectionElement" }, { TAG_THEAD, NULL }, { TAG_TFOOT, NULL },
        { TAG_OL, "HTMLOListElement" }, { TAG_UL, "HTMLUListElement" }, { TAG_LI, "HTMLLIElement" },
        { TAG_DETAILS, "HTMLDetailsElement" }, { TAG_DIALOG, "HTMLDialogElement" },
        { TAG_TEMPLATE, "HTMLTemplateElement" }, { TAG_DIV, "HTMLDivElement" },
        { TAG_BODY, "HTMLBodyElement" }, { TAG_HTML, "HTMLHtmlElement" },
        { TAG_HEAD, "HTMLHeadElement" }, { TAG_P, "HTMLParagraphElement" },
        { TAG_H1, "HTMLHeadingElement" }, { TAG_H2, NULL }, { TAG_H3, NULL }, { TAG_H4, NULL },
        { TAG_H5, NULL }, { TAG_H6, NULL }, { TAG_BR, "HTMLBRElement" }, { TAG_HR, "HTMLHRElement" },
        { TAG_PRE, "HTMLPreElement" },
    };
    for (int i = 0; i < TAG_COUNT; i++)
        elements.tags[i] = JS_UNDEFINED;
    js_value last = JS_UNDEFINED;
    for (size_t i = 0; i < sizeof(classes) / sizeof(classes[0]); i++) {
        if (classes[i].name)
            last = js_add_class(classes[i].name, NULL, 0, html_element);
        elements.tags[classes[i].tag] = last;
    }
    add_objects();
    add_general(element);
    add_controls();
    add_pictures();
    for (size_t i = 0; i < sizeof(reflected) / sizeof(reflected[0]); i++) {
        const struct js_member member = { reflected[i].property, get_reflected, -1, (int)i,
                                          set_reflected };
        js_add_members(reflected[i].tag == TAG_OTHER ? element : elements.tags[reflected[i].tag],
                       &member, 1);
    }
}
