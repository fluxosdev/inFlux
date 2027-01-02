#include "rules.h"

/* Finding out what each element looks like: the rules that apply to it, in the right order. */

#define MAX_MATCHES 1000 /* rules for one element */
#define MAX_VALUE   16384

/* --- Conditions of style sheets ---------------------------------------------- */

static int compare_size(struct page *page, struct text value, int size)
{
    struct scanner scanner = { value.start, value.start + value.length, &page->layout };
    struct token token = css_next(&scanner);
    int64_t number = token.number;
    if (token.type == TOKEN_DIMENSION && (text_is(token.text, "em") || text_is(token.text, "rem")))
        number *= 16;
    int64_t other = (int64_t)size * FIXED_ONE;
    return other < number ? -1 : other > number;
}

/* A comparison such as "width >= 600px" or "400px < width <= 700px". */
static bool range_matches(struct page *page, struct text text)
{
    struct { struct text value; char operation; bool or_equal; } parts[3];
    int count = 0;
    struct text rest = text;
    while (count < 3) {
        size_t length = 0;
        while (length < rest.length && rest.start[length] != '<' && rest.start[length] != '>' &&
               rest.start[length] != '=')
            length++;
        parts[count].value = text_trim((struct text){ rest.start, length });
        rest.start += length, rest.length -= length;
        parts[count].operation = rest.length > 0 ? rest.start[0] : '\0';
        parts[count].or_equal = rest.length > 1 && rest.start[1] == '=';
        size_t used = parts[count].operation ? 1u + parts[count].or_equal : 0;
        rest.start += used, rest.length -= used;
        if (!parts[count++].operation)
            break;
    }
    bool result = count > 1;
    for (int i = 0; i + 1 < count; i++) {
        bool is_left = is_letter(parts[i].value.length > 0 ? parts[i].value.start[0] : '0');
        struct text name = parts[is_left ? i : i + 1].value;
        struct text value = parts[is_left ? i + 1 : i].value;
        int size = text_is(name, "width") ? unzoomed(page->view_width)
                 : text_is(name, "height") ? unzoomed(page->view_height) : -1;
        if (size < 0)
            return false;
        int order = compare_size(page, value, size);
        if (!is_left)
            order = -order;
        char operation = parts[i].operation;
        result = result && ((operation == '<' && order < 0) || (operation == '>' && order > 0) ||
                            ((operation == '=' || parts[i].or_equal) && order == 0));
    }
    return result;
}

/* What is in brackets, such as "min-width: 600px". */
static bool feature_matches(struct page *page, struct text text)
{
    const struct {
        const char *name, *value; /* that is true here */
    } known[] = {
        { "prefers-color-scheme", "light" }, { "prefers-reduced-motion", "reduce" },
        { "hover", "hover" }, { "any-hover", "hover" }, { "pointer", "fine" },
        { "any-pointer", "fine" }, { "scripting", page->runs_scripts ? "enabled" : "none" }, { "update", "slow" },
        { "display-mode", "browser" }, { "grid", "0" }, { "forced-colors", "none" },
        { "prefers-contrast", "no-preference" }, { "overflow-block", "scroll" },
    };
    size_t colon = 0;
    while (colon < text.length && text.start[colon] != ':')
        colon++;
    struct text name = text_trim((struct text){ text.start, colon });
    if (colon == text.length) {
        if (text_contains(text, "<") || text_contains(text, ">") || text_contains(text, "="))
            return range_matches(page, text);
        return text_is(name, "width") || text_is(name, "height") || text_is(name, "color") ||
               text_is(name, "hover") || text_is(name, "pointer") ||
               text_is(name, "any-hover") || text_is(name, "prefers-reduced-motion") ||
               (text_is(name, "scripting") && page->runs_scripts);
    }
    struct text value = text_trim((struct text){ text.start + colon + 1,
                                                 text.length - colon - 1 });
    int width = unzoomed(page->view_width), height = unzoomed(page->view_height);
    if (text_is(name, "min-width"))
        return compare_size(page, value, width) >= 0;
    if (text_is(name, "max-width"))
        return compare_size(page, value, width) <= 0;
    if (text_is(name, "width"))
        return compare_size(page, value, width) == 0;
    if (text_is(name, "min-height"))
        return compare_size(page, value, height) >= 0;
    if (text_is(name, "max-height"))
        return compare_size(page, value, height) <= 0;
    if (text_is(name, "orientation"))
        return text_is(value, width > height ? "landscape" : "portrait");
    for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
        if (text_is(name, known[i].name))
            return text_is(value, known[i].value);
    }
    return false;
}

/* Conditions with "and", "or" and "not", without commas. */
static bool query_matches(struct page *page, struct text text, int depth)
{
    struct scanner scanner = { text.start, text.start + text.length, &page->layout };
    bool result = true, is_negated = false, is_or = false, negates_all = false, is_first = true;
    if (depth > 8)
        return false;
    for (;;) {
        struct token token = css_next(&scanner);
        bool next;
        if (token.type == TOKEN_END)
            return result != negates_all;
        if (token.type == TOKEN_SPACE)
            continue;
        if (token.type == TOKEN_NAME) {
            if (text_is(token.text, "not"))
                is_negated = true;
            else if (text_is(token.text, "or"))
                is_or = true;
            else if (text_is(token.text, "and"))
                is_or = false;
            if (text_is(token.text, "not") || text_is(token.text, "or") ||
                text_is(token.text, "and") || text_is(token.text, "only"))
                continue;
            next = text_is(token.text, "all") || text_is(token.text, "screen");
            if (is_negated) { /* here it is about all that follows */
                negates_all = true;
                is_negated = false;
            }
        } else if (token.type == TOKEN_OTHER && token.c == '(') {
            struct text inside = text_trim(css_skip_block(&scanner));
            bool is_nested = inside.length > 0 && inside.start[0] == '(';
            is_nested |= inside.length > 4 &&
                         text_is((struct text){ inside.start, 4 }, "not ");
            next = is_nested ? query_matches(page, inside, depth + 1)
                             : feature_matches(page, inside);
        } else {
            return false;
        }
        next = next != is_negated;
        result = is_first ? next : is_or ? result || next : result && next;
        is_first = is_negated = false;
    }
}

bool media_matches(struct page *page, struct text text)
{
    for (;;) {
        size_t length = 0;
        while (length < text.length && text.start[length] != ',')
            length++;
        if (query_matches(page, (struct text){ text.start, length }, 0))
            return true;
        if (length == text.length)
            return false;
        text.start += length + 1;
        text.length -= length + 1;
    }
}

/* --- Selectors -------------------------------------------------------------- */

/* When a selector does not match, this tells whether it can match further up. That keeps long
 * selectors from being tried with all combinations of elements. */
enum match { MATCHES, FAILS_HERE, FAILS_FOR_SIBLINGS, FAILS_FOR_ALL };

static const struct node *scope; /* for a script, or NULL */

static bool is_element(const struct node *node)
{
    return node->name;
}

static const struct node *previous_element(const struct node *node)
{
    do {
        node = node->previous;
    } while (node && !is_element(node));
    return node;
}

static const struct node *next_element(const struct node *node)
{
    do {
        node = node->next;
    } while (node && !is_element(node));
    return node;
}

static bool position_matches(const struct node *node, const struct test *test)
{
    bool is_last = test->type == TEST_NTH_LAST || test->type == TEST_NTH_LAST_TYPE;
    bool has_type = test->type == TEST_NTH_TYPE || test->type == TEST_NTH_LAST_TYPE;
    int position = 1;
    for (const struct node *other = node;
         (other = is_last ? next_element(other) : previous_element(other));) {
        position += !has_type || other->name == node->name;
        if (test->step == 0 && position > test->offset)
            return false;
    }
    int distance = position - test->offset;
    if (test->step == 0)
        return distance == 0;
    return distance % test->step == 0 && distance / test->step >= 0;
}

static bool same_character(char a, char b, bool ignores_case)
{
    return ignores_case ? to_lower(a) == to_lower(b) : a == b;
}

static bool has_part(const char *text, struct text part, bool ignores_case)
{
    for (size_t i = 0; i < part.length; i++) {
        if (!text[i] || !same_character(text[i], part.start[i], ignores_case))
            return false;
    }
    return true;
}

static bool attribute_matches(const struct node *node, const struct test *test)
{
    const struct attribute *attribute = node->attributes;
    while (attribute && attribute->name != test->name)
        attribute = attribute->next;
    if (!attribute || test->type == TEST_ATTRIBUTE)
        return attribute;
    const char *value = attribute->value;
    size_t length = strlen(value), wanted = test->value.length;
    bool ignores_case = test->ignores_case;
    if (wanted > length || (wanted == 0 && test->type != TEST_IS))
        return false;
    switch (test->type) {
    case TEST_IS:
        return length == wanted && has_part(value, test->value, ignores_case);
    case TEST_DASH:
        return has_part(value, test->value, ignores_case) &&
               (length == wanted || value[wanted] == '-');
    case TEST_START:
        return has_part(value, test->value, ignores_case);
    case TEST_END:
        return has_part(value + length - wanted, test->value, ignores_case);
    default:
        break;
    }
    for (size_t i = 0; i + wanted <= length; i++) {
        if (!has_part(value + i, test->value, ignores_case))
            continue;
        if (test->type == TEST_CONTAINS ||
            ((i == 0 || is_blank(value[i - 1])) &&
             (i + wanted == length || is_blank(value[i + wanted]))))
            return true;
    }
    return false;
}

static bool list_matches(const struct node *node, const struct selector *list, int depth);

static bool test_matches(const struct node *node, const struct test *test, int depth)
{
    switch (test->type) {
    case TEST_TAG:
        return node->name == test->name;
    case TEST_CLASS:
        for (int i = 0; i < node->class_count; i++) {
            if (node->classes[i] == test->name)
                return true;
        }
        return false;
    case TEST_ID:
        return node->id == test->name;
    case TEST_ATTRIBUTE:
    case TEST_IS:
    case TEST_WORD:
    case TEST_DASH:
    case TEST_START:
    case TEST_END:
    case TEST_CONTAINS:
        return attribute_matches(node, test);
    case TEST_NTH:
    case TEST_NTH_LAST:
    case TEST_NTH_TYPE:
    case TEST_NTH_LAST_TYPE:
        return position_matches(node, test);
    case TEST_SCOPE:
        return scope ? node == scope : !node->parent;
    case TEST_ROOT:
        return !node->parent && node->tag == TAG_HTML;
    case TEST_EMPTY:
        for (const struct node *child = node->first; child; child = child->next) {
            if (is_element(child) || child->length > 0)
                return false;
        }
        return true;
    case TEST_LINK:
        return node->tag == TAG_A && node_attribute(node, "href");
    case TEST_CHECKED:
        return node->control && node->control->is_checked;
    case TEST_DISABLED:
        return node->control && node->control->is_disabled;
    case TEST_ENABLED:
        return node->control && !node->control->is_disabled;
    case TEST_TEXT_ONLY:
        return !picture_is_shown(node);
    case TEST_NOT:
        return !list_matches(node, test->list, depth + 1);
    case TEST_ANY:
        return list_matches(node, test->list, depth + 1);
    case TEST_ALWAYS:
        return true;
    default:
        return false;
    }
}

static enum match compound_matches(const struct node *node, const struct compound *compound,
                                   int depth)
{
    if (node->tag == TAG_FRAGMENT)
        return FAILS_FOR_ALL;
    for (const struct test *test = compound->tests; test; test = test->next) {
        if (!test_matches(node, test, depth))
            return FAILS_HERE;
    }
    const struct compound *left = compound->left;
    if (!left)
        return MATCHES;
    if (depth > 200)
        return FAILS_FOR_ALL;
    enum match match;
    switch (compound->relation) {
    case RELATION_CHILD:
        if (!node->parent)
            return FAILS_FOR_ALL;
        match = compound_matches(node->parent, left, depth + 1);
        return match == FAILS_FOR_SIBLINGS ? FAILS_HERE : match;
    case RELATION_NEXT:
        node = previous_element(node);
        return node ? compound_matches(node, left, depth + 1) : FAILS_FOR_SIBLINGS;
    case RELATION_AFTER:
        while ((node = previous_element(node))) {
            match = compound_matches(node, left, depth + 1);
            if (match != FAILS_HERE)
                return match;
        }
        return FAILS_FOR_SIBLINGS;
    default:
        while ((node = node->parent)) {
            match = compound_matches(node, left, depth + 1);
            if (match == MATCHES || match == FAILS_FOR_ALL)
                return match;
        }
        return FAILS_FOR_ALL;
    }
}

static bool list_matches(const struct node *node, const struct selector *list, int depth)
{
    for (; list; list = list->next) {
        if (list->pseudo == PSEUDO_NONE && compound_matches(node, list->last, depth) == MATCHES)
            return true;
    }
    return false;
}

bool selector_matches(const struct node *node, const struct selector *list,
                      const struct node *of_scope)
{
    scope = of_scope;
    bool result = list_matches(node, list, 0);
    scope = NULL;
    return result;
}

/* --- Rules for an element --------------------------------------------------- */

struct matches {
    const struct entry *entries[MAX_MATCHES];
    const struct entry *important[MAX_MATCHES];
    int count, important_count;
};

static struct matches found[PSEUDO_OTHER]; /* for the element, ::before and ::after */

static void find_matches(const struct node *node, const struct entry *entry)
{
    for (; entry; entry = entry->next) {
        struct matches *matches = &found[entry->selector->pseudo];
        if ((entry->rule->media && !entry->rule->media->matches) ||
            matches->count == MAX_MATCHES ||
            compound_matches(node, entry->selector->last, 0) != MATCHES)
            continue;
        matches->entries[matches->count++] = entry;
        if (entry->rule->has_important)
            matches->important[matches->important_count++] = entry;
    }
}

/* Whether one counts more than the other. */
static bool is_stronger(const struct entry *a, const struct entry *b, bool important)
{
    if (a->rule->is_default != b->rule->is_default)
        return important ? a->rule->is_default : b->rule->is_default;
    int first = a->rule->layer ? a->rule->layer->order : INT32_MAX;
    int second = b->rule->layer ? b->rule->layer->order : INT32_MAX;
    if (first != second)
        return important ? first < second : first > second;
    if (a->selector->specificity != b->selector->specificity)
        return a->selector->specificity > b->selector->specificity;
    return a->order > b->order;
}

/* Shell sort, with the strongest at the end. */
static void sort(const struct entry **entries, int count, bool important)
{
    static const int gaps[] = { 301, 132, 57, 23, 10, 4, 1 };
    for (size_t g = 0; g < sizeof(gaps) / sizeof(gaps[0]); g++) {
        int gap = gaps[g];
        for (int i = gap; i < count; i++) {
            const struct entry *entry = entries[i];
            int j = i;
            for (; j >= gap && is_stronger(entries[j - gap], entry, important); j -= gap)
                entries[j] = entries[j - gap];
            entries[j] = entry;
        }
    }
}

/* --- Old attributes ---------------------------------------------------------- */

static void hint(struct declarations *list, const char *property, const char *value)
{
    value_parse(list, property_find((struct text){ property, strlen(property) }),
                (struct text){ value, strlen(value) });
}

static void colour_hint(struct declarations *list, const char *property, const char *value)
{
    uint32_t colour;
    char text[16];
    if (!value || !parse_colour((struct text){ value, strlen(value) }, &colour))
        return;
    snprintf(text, sizeof(text), "#%06x", colour & 0xFFFFFF);
    hint(list, property, arena_copy(list->arena, text, strlen(text)));
}

/* The address of a picture for the background. */
static void picture_hint(struct declarations *list, const char *address, const char *base)
{
    char text[URL_SIZE + 8];
    size_t length = address ? strlen(address) : 0;
    if (length == 0 || length > URL_SIZE || text_contains((struct text){ address, length }, "\""))
        return;
    snprintf(text, sizeof(text), "url(\"%s\")", address);
    list->base = base;
    hint(list, "background-image", arena_copy(list->arena, text, strlen(text)));
}

/* A number of pixels or a percentage. */
static void length_hint(struct declarations *list, const char *property, const char *value)
{
    int number = value ? parse_int(value, -1) : -1;
    if (number < 0)
        return;
    while (is_blank(*value) || is_digit(*value) || *value == '+' || *value == '.')
        value++;
    char text[24];
    snprintf(text, sizeof(text), "%d%s", number, *value == '%' ? "%" : "px");
    hint(list, property, arena_copy(list->arena, text, strlen(text)));
}

static bool value_is(const char *value, const char *word)
{
    return value && text_is(text_trim((struct text){ value, strlen(value) }), word);
}

static void align_hint(struct declarations *list, const char *value, bool with_blocks)
{
    if (value_is(value, "center") || value_is(value, "middle"))
        hint(list, "text-align", with_blocks ? "-webkit-center" : "center");
    else if (value_is(value, "right"))
        hint(list, "text-align", with_blocks ? "-webkit-right" : "right");
    else if (value_is(value, "left"))
        hint(list, "text-align", with_blocks ? "-webkit-left" : "left");
    else if (value_is(value, "justify"))
        hint(list, "text-align", "justify");
}

static void font_hints(struct declarations *list, const struct node *node)
{
    static const char *const sizes[] = { "x-small", "small", "medium", "large", "x-large",
                                         "xx-large", "300%" };
    const char *size = node_attribute(node, "size"), *face = node_attribute(node, "face");
    colour_hint(list, "color", node_attribute(node, "color"));
    if (face && face[0])
        hint(list, "font-family", face);
    if (!size)
        return;
    while (is_blank(*size))
        size++;
    int number = parse_int(size, 3);
    if (*size == '+' || *size == '-')
        number += 3;
    hint(list, "font-size", sizes[number < 1 ? 0 : number > 7 ? 6 : number - 1]);
}

static void list_hints(struct declarations *list, const struct node *node)
{
    static const struct {
        const char *type, *style;
    } types[] = {
        { "1", "decimal" }, { "a", "lower-alpha" }, { "A", "upper-alpha" },
        { "i", "lower-roman" }, { "I", "upper-roman" },
    };
    const char *type = node_attribute(node, "type");
    if (!type)
        return;
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
        if (strcmp(type, types[i].type) == 0)
            hint(list, "list-style-type", types[i].style);
    }
    if (value_is(type, "disc") || value_is(type, "circle") || value_is(type, "square"))
        hint(list, "list-style-type", type);
}

static void table_hints(struct declarations *list, const struct node *node)
{
    const char *align = node_attribute(node, "align"), *border = node_attribute(node, "border");
    length_hint(list, "border-spacing", node_attribute(node, "cellspacing"));
    if (value_is(align, "center"))
        hint(list, "margin-inline", "auto");
    else if (value_is(align, "left") || value_is(align, "right"))
        hint(list, "float", align);
    if (border && parse_int(border, 1) > 0) {
        length_hint(list, "border-width", border[0] ? border : "1");
        hint(list, "border-style", "outset");
        hint(list, "border-color", "#c0c0c0");
    }
}

static void cell_hints(struct declarations *list, struct node *node)
{
    const struct node *table = node_above(node, TAG_TABLE);
    if (table) {
        const char *border = node_attribute(table, "border");
        length_hint(list, "padding", node_attribute(table, "cellpadding"));
        if (border && parse_int(border, 1) > 0)
            hint(list, "border", "1px inset #c0c0c0");
    }
    if (node_attribute(node, "nowrap"))
        hint(list, "white-space", "nowrap");
}

static void picture_hints(struct declarations *list, const struct node *node)
{
    const char *align = node_attribute(node, "align"), *border = node_attribute(node, "border");
    if (!node->picture)
        return;
    length_hint(list, "width", node_attribute(node, "width"));
    length_hint(list, "height", node_attribute(node, "height"));
    length_hint(list, "margin-inline", node_attribute(node, "hspace"));
    length_hint(list, "margin-block", node_attribute(node, "vspace"));
    if (border && parse_int(border, 0) > 0) {
        length_hint(list, "border-width", border);
        hint(list, "border-style", "solid");
    }
    if (value_is(align, "left") || value_is(align, "right"))
        hint(list, "float", align);
    else if (value_is(align, "middle") || value_is(align, "center") ||
             value_is(align, "absmiddle"))
        hint(list, "vertical-align", "middle");
    else if (value_is(align, "top") || value_is(align, "texttop"))
        hint(list, "vertical-align", "top");
}

/* The size of an <svg>, which can have any unit. */
static void drawing_hint(struct declarations *list, const char *property, const char *value)
{
    char text[32];
    size_t length = value ? strlen(value) : 0;
    if (length == 0 || length > sizeof(text) - 3)
        return;
    bool has_unit = !is_digit(value[length - 1]) && value[length - 1] != '.';
    snprintf(text, sizeof(text), "%s%s", value, has_unit ? "" : "px");
    hint(list, property, arena_copy(list->arena, text, strlen(text)));
}

static void drawing_hints(struct declarations *list, const struct node *node)
{
    const char *width = node_attribute(node, "width"), *height = node_attribute(node, "height");
    bool has_proportions = node_attribute(node, "viewbox");
    if (node_above(node->parent, TAG_SVG))
        return;
    drawing_hint(list, "width", width ? width : height && !has_proportions ? "300" : NULL);
    drawing_hint(list, "height", height ? height : width && !has_proportions ? "150" : NULL);
}

/* What an element looks like because of attributes from before there was CSS. */
static const struct declaration *find_hints(struct page *page, struct node *node)
{
    struct declarations list = { .arena = &page->layout, .end = &list.first };
    const char *align = node_attribute(node, "align"), *valign = node_attribute(node, "valign");
    switch (node->tag) {
    case TAG_BODY:
        colour_hint(&list, "color", node_attribute(node, "text"));
        colour_hint(&list, "background-color", node_attribute(node, "bgcolor"));
        break;
    case TAG_A:
        if (page->body && node_attribute(node, "href"))
            colour_hint(&list, "color", node_attribute(page->body, "link"));
        break;
    case TAG_FONT:
        font_hints(&list, node);
        break;
    case TAG_UL:
    case TAG_OL:
    case TAG_LI:
        list_hints(&list, node);
        break;
    case TAG_BR:
        if (node_attribute(node, "clear"))
            hint(&list, "clear", value_is(node_attribute(node, "clear"), "all")
                 ? "both" : node_attribute(node, "clear"));
        break;
    case TAG_HR:
        length_hint(&list, "width", node_attribute(node, "width"));
        length_hint(&list, "height", node_attribute(node, "size"));
        colour_hint(&list, "border-color", node_attribute(node, "color"));
        colour_hint(&list, "background-color", node_attribute(node, "color"));
        if (value_is(align, "left"))
            hint(&list, "margin-left", "0");
        else if (value_is(align, "right"))
            hint(&list, "margin-right", "0");
        break;
    case TAG_IMG:
    case TAG_INPUT:
        picture_hints(&list, node);
        break;
    case TAG_SVG:
        drawing_hints(&list, node);
        break;
    case TAG_OTHER: /* in drawings, attributes can have variables */
        for (const struct attribute *a = node->attributes; a; a = a->next) {
            struct text name = { a->name->text, a->name->length };
            if (strncmp(a->value, "var(", 4) == 0 && property_find(name) >= 0 &&
                node_above(node, TAG_SVG))
                hint(&list, a->name->text, a->value);
        }
        break;
    case TAG_P:
    case TAG_H1:
    case TAG_H2:
    case TAG_H3:
    case TAG_H4:
    case TAG_H5:
    case TAG_H6:
        align_hint(&list, align, false);
        break;
    case TAG_DIV:
    case TAG_CAPTION:
        align_hint(&list, align, true);
        break;
    case TAG_TABLE:
        table_hints(&list, node);
        break;
    case TAG_TD:
    case TAG_TH:
        cell_hints(&list, node);
        break;
    default:
        break;
    }
    if (node->tag == TAG_TABLE || node->tag == TAG_TD || node->tag == TAG_TH ||
        node->tag == TAG_TR || node->tag == TAG_COL || node->tag == TAG_COLGROUP ||
        node->tag == TAG_TBODY || node->tag == TAG_THEAD || node->tag == TAG_TFOOT) {
        length_hint(&list, "width", node_attribute(node, "width"));
        length_hint(&list, "height", node_attribute(node, "height"));
        colour_hint(&list, "background-color", node_attribute(node, "bgcolor"));
        if (node->tag != TAG_TABLE)
            align_hint(&list, align, true);
        if (valign)
            hint(&list, "vertical-align", valign);
    }
    if (node->tag == TAG_BODY || node->tag == TAG_TABLE || node->tag == TAG_TD ||
        node->tag == TAG_TH)
        picture_hint(&list, node_attribute(node, "background"), page->base);
    return list.first;
}

/* --- Variables --------------------------------------------------------------- */

struct expansion {
    char text[MAX_VALUE];
    size_t length;
};

static bool expand(struct expansion *output, struct text text)
{
    if (text.length > sizeof(output->text) - output->length)
        return false;
    memcpy(output->text + output->length, text.start, text.length);
    output->length += text.length;
    return true;
}

/* Copy a value, with what the variables in it stand for. Returns false if one is not there. */
static bool substitute(struct expansion *output, struct text text,
                       const struct variable *variables, int depth)
{
    static const char start[] = "var(";
    if (depth > 8)
        return false;
    while (text.length > 0) {
        size_t length = 0;
        while (length < text.length &&
               !(text.length - length >= strlen(start) && text.start[length + 3] == '(' &&
                 text_is((struct text){ text.start + length, strlen(start) }, start)))
            length++;
        if (!expand(output, (struct text){ text.start, length }))
            return false;
        if (length == text.length)
            return true;
        struct scanner scanner = { text.start + length + strlen(start), text.start + text.length,
                                   NULL };
        struct text inside = css_skip_block(&scanner);
        text = (struct text){ scanner.at, (size_t)(scanner.end - scanner.at) };

        size_t comma = 0;
        while (comma < inside.length && inside.start[comma] != ',')
            comma++;
        struct text name = text_trim((struct text){ inside.start, comma });
        const struct variable *variable = variables;
        while (variable && (variable->name->length != name.length ||
                            memcmp(variable->name->text, name.start, name.length) != 0))
            variable = variable->next;
        size_t before = output->length;
        if (variable && !text_is(variable->value, "initial") &&
            substitute(output, variable->value, variables, depth + 1))
            continue;
        output->length = before;
        if (comma == inside.length ||
            !substitute(output, (struct text){ inside.start + comma + 1,
                                               inside.length - comma - 1 }, variables, depth + 1))
            return false;
    }
    return true;
}

static struct expansion output;

/* Returns a text without a start if there is no value. */
static struct text resolve(struct page *page, struct text text, const struct variable *variables)
{
    output.length = 0;
    if (!substitute(&output, text, variables, 0))
        return (struct text){ 0 };
    return (struct text){ arena_copy(&page->layout, output.text, output.length), output.length };
}

/* --- Putting it together ------------------------------------------------------ */

/* Where declarations come from, from the weakest to the strongest. */
struct sources {
    const struct matches *matches;
    const struct declaration *hints, *own; /* the latter from the attribute `style` */
};

typedef void visit(struct page *page, struct declaration *declaration, void *context);

static void visit_list(struct page *page, const struct declaration *list, bool important,
                       visit *function, void *context)
{
    for (const struct declaration *d = list; d; d = d->next)
        if (d->is_important == important)
            function(page, (struct declaration *)d, context);
}

/* Call a function for all declarations, in the order in which they apply. */
static void visit_all(struct page *page, const struct sources *sources, visit *function,
                      void *context)
{
    const struct matches *matches = sources->matches;
    for (int important = 0; important < 2; important++) {
        const struct entry *const *entries = important ? matches->important : matches->entries;
        int count = important ? matches->important_count : matches->count;
        bool has_hints = important, has_inline = !important;
        for (int i = 0; i <= count; i++) {
            const struct rule *rule = i < count ? entries[i]->rule : NULL;
            if (!has_hints && (!rule || !rule->is_default)) {
                visit_list(page, sources->hints, false, function, context);
                has_hints = true;
            }
            if (!has_inline && (!rule || rule->is_default)) {
                visit_list(page, sources->own, true, function, context);
                has_inline = true;
            }
            if (rule)
                visit_list(page, rule->declarations, important, function, context);
        }
        if (!important)
            visit_list(page, sources->own, false, function, context);
    }
}

/* The variables that an element defines itself, before it is known whether they are new. */
static struct scratch defined;
static int defined_count;

static void add_variable(struct page *page, struct declaration *declaration, void *context)
{
    (void)page, (void)context;
    if (!declaration->custom)
        return;
    scratch_need(&defined, ((size_t)defined_count + 1) * sizeof(struct variable));
    struct variable *variables = defined.data;
    variables[defined_count++] = (struct variable){ NULL, declaration->custom,
                                                    declaration->value.text };
}

static const struct variable *find_variable(const struct variable *variables,
                                            const struct atom *name)
{
    while (variables && variables->name != name)
        variables = variables->next;
    return variables;
}

static bool same_text(struct text a, struct text b)
{
    return a.length == b.length && memcmp(a.start, b.start, a.length) == 0;
}

/* Find out all variables of an element. Those that are the same in the element around it are not
 * added, as many pages define them again for each. */
static const struct variable *find_variables(struct page *page, const struct sources *sources,
                                             const struct variable *outer)
{
    defined_count = 0;
    visit_all(page, sources, add_variable, NULL);
    struct variable *variables = defined.data;
    const struct variable *result = outer, *all = outer;
    for (int i = 0; i < defined_count; i++) { /* they can refer to each other */
        variables[i].next = all;
        all = &variables[i];
    }
    for (int i = 0; i < defined_count; i++) {
        struct variable *variable = &variables[i];
        if (find_variable(all, variable->name) != variable)
            continue; /* another one replaces it */
        struct text value = variable->value;
        bool is_formula = text_contains(value, "var(");
        output.length = 0;
        if (is_formula && substitute(&output, value, all, 0))
            value = (struct text){ output.text, output.length };
        else if (is_formula)
            value = (struct text){ "initial", 7 };
        const struct variable *before = find_variable(outer, variable->name);
        if (before && same_text(before->value, value))
            continue;
        if (is_formula)
            value.start = arena_copy(&page->layout, value.start, value.length);
        struct variable *added = arena_get(&page->layout, sizeof(*added));
        *added = (struct variable){ result, variable->name, value };
        result = added;
    }
    return result;
}

#define MAX_PROPERTIES 160

struct winners {
    const struct variable *variables;
    const struct value *values[MAX_PROPERTIES]; /* for each property */
};

static void choose(struct page *page, struct declaration *declaration, void *context)
{
    struct winners *winners = context;
    if (declaration->custom)
        return;
    if (declaration->value.kind != VALUE_UNPARSED) {
        winners->values[declaration->property] = &declaration->value;
        return;
    }
    if (declaration->round != page->round || declaration->variables != winners->variables) {
        struct declarations list = { .arena = &page->layout, .base = declaration->base,
                                     .end = &list.first };
        struct text text = resolve(page, declaration->value.text, winners->variables);
        declaration->parsed = NULL;
        if (text.start && value_parse(&list, declaration->property, text))
            declaration->parsed = list.first;
        declaration->round = page->round;
        declaration->variables = winners->variables;
    }
    for (const struct declaration *d = declaration->parsed; d; d = d->next) {
        if (d->value.kind != VALUE_UNPARSED)
            winners->values[d->property] = &d->value;
    }
}

/* The text for ::before or ::after, or NULL if there is no such element. */
static const char *read_content(struct page *page, const struct node *node,
                                const struct value *value)
{
    if (!value || value->kind != VALUE_TEXT)
        return NULL;
    struct scanner scanner = { value->text.start, value->text.start + value->text.length,
                               &page->layout };
    output.length = 0;
    for (;;) {
        struct token token = css_next(&scanner);
        if (token.type == TOKEN_END)
            break;
        if (token.type == TOKEN_OTHER && token.c == '/')
            break; /* what follows is for screen readers */
        if (token.type == TOKEN_STRING) {
            expand(&output, token.text);
        } else if (token.type == TOKEN_NAME) {
            if (text_is(token.text, "none") || text_is(token.text, "normal"))
                return NULL;
            if (text_is(token.text, "open-quote"))
                expand(&output, (struct text){ "\u201C", 3 });
            else if (text_is(token.text, "close-quote"))
                expand(&output, (struct text){ "\u201D", 3 });
        } else if (token.type == TOKEN_FUNCTION) {
            struct text inside = text_trim(css_skip_block(&scanner));
            if (!text_is(token.text, "attr"))
                continue;
            const char *other = node_attribute(node, arena_copy(&page->layout, inside.start,
                                                                inside.length));
            if (other)
                expand(&output, (struct text){ other, strlen(other) });
        }
    }
    return arena_copy(&page->layout, output.text, output.length);
}

/* Boxes that are not in the text flow, and some others, are never just parts of a line. */
static enum display make_block(enum display display)
{
    switch (display) {
    case DISPLAY_INLINE_TABLE:
        return DISPLAY_TABLE;
    case DISPLAY_INLINE_FLEX:
        return DISPLAY_FLEX;
    case DISPLAY_INLINE_GRID:
        return DISPLAY_GRID;
    case DISPLAY_NONE:
    case DISPLAY_CONTENTS:
    case DISPLAY_BLOCK:
    case DISPLAY_LIST_ITEM:
    case DISPLAY_TABLE:
    case DISPLAY_FLEX:
    case DISPLAY_GRID:
    case DISPLAY_FLOW_ROOT:
        return display;
    default:
        return DISPLAY_BLOCK;
    }
}

/* What follows from the properties, and is the same for all kinds of boxes. */
static void complete(struct style *style, const struct style *parent)
{
    if (style->position == POSITION_ABSOLUTE || style->position == POSITION_FIXED)
        style->floating = FLOAT_NONE;
    if (style->position == POSITION_STICKY) { /* it scrolls with the rest here */
        style->position = POSITION_RELATIVE;
        for (int i = 0; i < SIDES; i++)
            style->offset[i].kind = SIZE_AUTO;
    }
    bool is_out = style->position == POSITION_ABSOLUTE || style->position == POSITION_FIXED ||
                  style->floating;
    if (parent && (parent->display == DISPLAY_FLEX || parent->display == DISPLAY_INLINE_FLEX ||
                   parent->display == DISPLAY_GRID || parent->display == DISPLAY_INLINE_GRID)) {
        style->display = make_block(style->display);
        style->floating = FLOAT_NONE;
    }
    if (is_out || !parent)
        style->display = make_block(style->display);
    if (style->align == ALIGN_START)
        style->align = ALIGN_LEFT;
    else if (style->align == ALIGN_END)
        style->align = ALIGN_RIGHT;
    if (parent && !is_out && style->display != DISPLAY_INLINE_BLOCK &&
        style->display != DISPLAY_INLINE_TABLE && style->display != DISPLAY_INLINE_FLEX)
        style->decoration |= parent->decoration;

    if (style->is_masked) {
        style->background = COLOUR_NONE;
        style->picture = NULL;
        style->layers = NULL;
        style->veil = COLOUR_NONE;
    }
    if (style->background_clip == CLIP_TEXT) { /* the letters get one colour of the background */
        uint32_t colour = style->veil ? style->veil : style->background;
        if (colour >> 24 > 0)
            style->colour = colour;
        style->background = style->veil = COLOUR_NONE;
        style->picture = NULL;
        style->layers = NULL;
    }
    if (style->background >> 24 > 0 && style->background != COLOUR_CURRENT)
        style->behind = blend(style->background, style->behind);
    if (style->veil >> 24 > 0)
        style->behind = blend(style->veil, style->behind);
    style->colour = blend(style->colour, style->behind);
    if (style->background == COLOUR_CURRENT)
        style->background = style->behind = style->colour;
    else if (style->background >> 24 == 0)
        style->background = COLOUR_NONE;
    for (int i = 0; i < SIDES; i++) {
        if (style->border_style[i] <= BORDER_HIDDEN)
            style->border_width[i] = (struct size){ 0 };
        if (style->border_colour[i] == COLOUR_CURRENT)
            style->border_colour[i] = style->colour;
        else if (style->border_colour[i] >> 24 > 0)
            style->border_colour[i] = blend(style->border_colour[i], style->behind);
    }
    style->font = font_get((enum family)style->family, style->bold, style->italic,
                           (style->font_size + SIZE_UNIT / 2) / SIZE_UNIT);
}

/* Styles are large, and most are the same as that of another element. So there is only one of each
 * kind. */
#define SHARED_LISTS 1024

static struct shared_style {
    struct shared_style *next;
    uint64_t hash;
    struct style style;
} *shared[SHARED_LISTS];

static const struct style *share(struct page *page, const struct style *style)
{
    _Static_assert(sizeof(*style) % sizeof(uint64_t) == 0, "it is read in such parts");
    uint64_t hash = 0, part;
    for (size_t i = 0; i < sizeof(*style); i += sizeof(part)) {
        memcpy(&part, (const char *)style + i, sizeof(part));
        hash = (hash ^ part) * 0x9E3779B97F4A7C15u;
        hash ^= hash >> 32;
    }
    struct shared_style **list = &shared[hash % SHARED_LISTS];
    for (const struct shared_style *other = *list; other; other = other->next) {
        if (other->hash == hash && memcmp(&other->style, style, sizeof(*style)) == 0)
            return &other->style;
    }
    struct shared_style *added = arena_get(&page->layout, sizeof(*added));
    *added = (struct shared_style){ *list, hash, *style };
    *list = added;
    return &added->style;
}

static const struct style *make_style(struct page *page, const struct node *node,
                                      const struct sources *sources, const struct style *parent,
                                      bool is_pseudo)
{
    static struct style made;
    struct style *style = &made;
    style_start(style, parent);
    style->variables = find_variables(page, sources, style->variables);
    static struct winners winners;
    winners = (struct winners){ .variables = style->variables };
    visit_all(page, sources, choose, &winners);

    struct context context = { page, parent ? parent->font_size : style->font_size,
                               page->root->style ? page->root->style->font_size
                                                 : style->font_size };
    static int content = -1;
    if (content < 0)
        content = property_find((struct text){ "content", 7 });
    if (is_pseudo) {
        style->content = read_content(page, node, winners.values[content]);
        if (!style->content)
            return NULL;
    }
    for (int i = 0; i < property_count(); i++) {
        if (winners.values[i])
            style_apply(style, parent, i, winners.values[i], &context);
        if (i == 0) /* that is the size of the font, which the others can depend on */
            context.font_size = style->font_size;
    }
    complete(style, parent);
    /* Pages often change it, but not for a text in place of a picture. */
    if (node->tag == TAG_IMG && !is_pseudo && !picture_is_shown(node))
        style->line_height.kind = SIZE_AUTO;
    return share(page, style);
}

static void style_node(struct page *page, struct node *node)
{
    const struct style *parent = node->parent ? node->parent->style : NULL;
    for (int i = 0; i < PSEUDO_OTHER; i++)
        found[i].count = found[i].important_count = 0;
    find_matches(node, page->other_rules);
    find_matches(node, node->name->tag_rules);
    for (int i = 0; i < node->class_count; i++) {
        bool is_new = true;
        for (int j = 0; j < i; j++)
            is_new &= node->classes[j] != node->classes[i];
        if (is_new)
            find_matches(node, node->classes[i]->class_rules);
    }
    if (node->id)
        find_matches(node, node->id->id_rules);
    for (int i = 0; i < PSEUDO_OTHER; i++) {
        sort(found[i].entries, found[i].count, false);
        sort(found[i].important, found[i].important_count, true);
    }

    struct sources sources = { .matches = &found[PSEUDO_NONE], .hints = find_hints(page, node) };
    const char *own = node_attribute(node, "style");
    if (own)
        sources.own = css_declarations(page, &page->layout, (struct text){ own, strlen(own) },
                                       page->base);
    const struct style *style = make_style(page, node, &sources, parent, false);
    node->style = style;
    if (node->style->display == DISPLAY_NONE)
        return;
    for (int i = PSEUDO_BEFORE; i <= PSEUDO_AFTER; i++) {
        if (found[i].count == 0)
            continue;
        *(i == PSEUDO_BEFORE ? &node->before : &node->after) =
            make_style(page, node, &(struct sources){ &found[i], NULL, NULL }, style, true);
    }
}

/* Rebuild the active tree in declaration order, then number children before their parent. */
static void order_layers(struct page *page)
{
    for (const struct layer_reference *ref = page->layer_references; ref; ref = ref->next) {
        struct cascade_layer *layer = ref->layer;
        layer->order = 0;
        layer->first_active = layer->last_active = layer->next_active = NULL;
    }
    struct cascade_layer root = { 0 };
    for (const struct layer_reference *ref = page->layer_references; ref; ref = ref->next) {
        struct cascade_layer *layer = ref->layer;
        if (layer->order || (ref->media && !ref->media->matches))
            continue;
        struct cascade_layer *parent = layer->parent ? layer->parent : &root;
        if (parent->last_active)
            parent->last_active->next_active = layer;
        else
            parent->first_active = layer;
        parent->last_active = layer;
        layer->order = -1;
    }
    int order = 0;
    for (struct cascade_layer *layer = root.first_active; layer;) {
        while (layer->first_active)
            layer = layer->first_active;
        while (layer && !layer->next_active) {
            layer->order = ++order;
            layer = layer->parent;
        }
        if (layer) {
            layer->order = ++order;
            layer = layer->next_active;
        }
    }
}

void style_page(struct page *page)
{
    values_zoom(page->zoom);
    page->round++;
    for (struct media *media = page->media; media; media = media->next)
        media->matches = (!media->outer || media->outer->matches) &&
                         media_matches(page, media->condition);
    order_layers(page);
    for (struct node *node = page->root; node; node = node_next(node, page->root)) {
        if (!is_element(node))
            continue;
        node->style = node->before = node->after = NULL;
        node->box = NULL;
        if (node->id && node->id->round != page->round) {
            struct atom *id = node->id;
            id->element = node;
            id->round = page->round;
        }
    }
    memset(shared, 0, sizeof(shared)); /* the memory of the last styles is gone */
    for (struct node *node = page->root; node;) {
        if (!is_element(node)) {
            node = node_skip(node, page->root);
            continue;
        }
        style_node(page, node);
        bool is_hidden = node->style->display == DISPLAY_NONE || node->tag == TAG_SELECT ||
                         node->tag == TAG_TEXTAREA;
        node = is_hidden ? node_skip(node, page->root) : node_next(node, page->root);
    }
    drawings_find(page);
}
