#include "svg.h"

/* Reading the text of an SVG file, and the memory for what is in it. */

/* --- Memory ------------------------------------------------------------------ */

#define CHUNK_SIZE 0x10000

static struct chunk {
    struct chunk *next, *previous;
    _Alignas(16) char data[];
} *small, *large; /* the first list has chunks for many things, and the second one for one each */

static size_t used; /* of the first small one */
static void *way_out[5];

static _Noreturn void leave(void)
{
    __builtin_longjmp(way_out, 1);
}

static void *add_chunk(struct chunk **list, size_t size)
{
    struct chunk *chunk = memory_get(sizeof(*chunk) + size, true);
    if (!chunk)
        leave();
    *chunk = (struct chunk){ .next = *list };
    if (*list)
        (*list)->previous = chunk;
    *list = chunk;
    memset(chunk->data, 0, size);
    return chunk->data;
}

void *svg_get(size_t size)
{
    size = (size + 15) & ~15ul;
    if (size > CHUNK_SIZE / 4)
        return add_chunk(&large, size);
    if (!small || size > CHUNK_SIZE - used) {
        add_chunk(&small, CHUNK_SIZE);
        used = 0;
    }
    used += size;
    return small->data + used - size;
}

void svg_free(void *data)
{
    if (!data)
        return;
    struct chunk *chunk = (struct chunk *)(void *)((char *)data - offsetof(struct chunk, data));
    if (chunk->next)
        chunk->next->previous = chunk->previous;
    if (chunk->previous)
        chunk->previous->next = chunk->next;
    else
        large = chunk->next;
    free(chunk);
}

void *svg_grow(void *data, size_t before, size_t size)
{
    void *larger = add_chunk(&large, size);
    if (data)
        memcpy(larger, data, before);
    svg_free(data);
    return larger;
}

/* This must not become a part of another function, as the jump changes the registers. */
__attribute__((noinline)) bool svg_with_memory(void (*work)(void))
{
    if (__builtin_setjmp(way_out))
        return false;
    work();
    return true;
}

void svg_forget(void)
{
    struct chunk **lists[] = { &small, &large };
    for (int i = 0; i < 2; i++) {
        while (*lists[i]) {
            struct chunk *chunk = *lists[i];
            *lists[i] = chunk->next;
            free(chunk);
        }
    }
    used = 0;
}

/* --- Texts ------------------------------------------------------------------- */

char svg_lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : c;
}

bool svg_is_blank(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

bool svg_starts_with(struct svg_text text, const char *word)
{
    size_t length = strlen(word), same = 0;
    while (same < length && same < text.length && svg_lower(text.start[same]) == word[same])
        same++;
    return same == length;
}

bool svg_text_is(struct svg_text text, const char *word)
{
    return text.length == strlen(word) && svg_starts_with(text, word);
}

struct svg_text svg_trim(struct svg_text text)
{
    while (text.length > 0 && svg_is_blank(text.start[0]))
        text.start++, text.length--;
    while (text.length > 0 && svg_is_blank(text.start[text.length - 1]))
        text.length--;
    return text;
}

struct svg_text svg_until(struct svg_text *rest, char separator)
{
    struct svg_text part = { rest->start, 0 };
    while (part.length < rest->length && part.start[part.length] != separator)
        part.length++;
    size_t skipped = part.length + (part.length < rest->length);
    rest->start += skipped;
    rest->length -= skipped;
    return part;
}

bool svg_number(struct svg_text *rest, float *number)
{
    const char *at = rest->start, *end = at + rest->length;
    while (at < end && svg_is_blank(*at))
        at++;
    if (at < end && *at == ',')
        at++;
    while (at < end && svg_is_blank(*at))
        at++;
    bool is_negative = at < end && *at == '-', has_digits = false;
    if (at < end && (*at == '-' || *at == '+'))
        at++;
    double value = 0, place = 1;
    for (; at < end && *at >= '0' && *at <= '9'; at++, has_digits = true)
        value = value * 10 + (*at - '0');
    if (at < end && *at == '.') {
        for (at++; at < end && *at >= '0' && *at <= '9'; at++, has_digits = true)
            value += (*at - '0') * (place /= 10);
    }
    if (!has_digits)
        return false;
    /* An exponent, but not the unit in 2em. */
    const char *digits = at + 1;
    bool is_small = digits < end && *digits == '-';
    if (digits < end && (*digits == '-' || *digits == '+'))
        digits++;
    if (at < end && svg_lower(*at) == 'e' && digits < end && *digits >= '0' && *digits <= '9') {
        int exponent = 0;
        for (at = digits; at < end && *at >= '0' && *at <= '9'; at++)
            exponent = exponent < 100 ? exponent * 10 + (*at - '0') : exponent;
        for (; exponent > 0 && value != 0 && value < 1e30; exponent--)
            value = is_small ? value / 10 : value * 10;
    }
    value = value > 1e9 ? 1e9 : value; /* so that there is no overflow later */
    *number = (float)(is_negative ? -value : value);
    rest->start = at;
    rest->length = (size_t)(end - at);
    return true;
}

/* --- The tree ------------------------------------------------------------------ */

#define ID_LISTS 256
#define MAX_DEPTH 500 /* elements in each other. Those that are deeper are left out. */

static struct svg_node *ids[ID_LISTS];

static const struct {
    const char *name;
    enum svg_tag tag;
} tags[] = {
    { "a", SVG_A }, { "circle", SVG_CIRCLE }, { "clippath", SVG_CLIP_PATH }, { "defs", SVG_DEFS },
    { "ellipse", SVG_ELLIPSE }, { "filter", SVG_FILTER }, { "g", SVG_G }, { "image", SVG_IMAGE },
    { "line", SVG_LINE }, { "lineargradient", SVG_LINEAR_GRADIENT }, { "marker", SVG_MARKER },
    { "mask", SVG_MASK }, { "path", SVG_PATH }, { "pattern", SVG_PATTERN },
    { "polygon", SVG_POLYGON }, { "polyline", SVG_POLYLINE },
    { "radialgradient", SVG_RADIAL_GRADIENT }, { "rect", SVG_RECT }, { "stop", SVG_STOP },
    { "style", SVG_STYLE }, { "svg", SVG_SVG }, { "switch", SVG_SWITCH }, { "symbol", SVG_SYMBOL },
    { "text", SVG_TEXT }, { "textpath", SVG_TEXT_PATH }, { "tspan", SVG_TSPAN }, { "use", SVG_USE },
};

static struct svg_node **id_list(struct svg_text id)
{
    uint32_t hash = 0;
    for (size_t i = 0; i < id.length; i++)
        hash = hash * 31 + (uint8_t)id.start[i];
    return &ids[hash % ID_LISTS];
}

struct svg_node *svg_find(struct svg_text id)
{
    struct svg_node *node = id.length > 0 ? *id_list(id) : NULL;
    while (node && (node->id.length != id.length ||
                    memcmp(node->id.start, id.start, id.length) != 0))
        node = node->next_id;
    return node;
}

struct svg_node *svg_follow(struct svg_text address)
{
    address = svg_trim(address);
    if (svg_starts_with(address, "url(")) {
        address.start += 4;
        address.length -= 4;
        address = svg_trim(svg_until(&address, ')'));
    }
    if (address.length >= 2 && (address.start[0] == '"' || address.start[0] == '\'')) {
        address.start++;
        address.length -= 2;
    }
    svg_until(&address, '#'); /* what is before it would be another file */
    return svg_find(address);
}

struct svg_text svg_attribute(const struct svg_node *node, const char *name)
{
    size_t length = strlen(name);
    for (const struct svg_attribute *a = node->attributes; a; a = a->next) {
        if (a->name.length == length && memcmp(a->name.start, name, length) == 0)
            return a->value;
    }
    return (struct svg_text){ "", 0 };
}

/* --- The file --------------------------------------------------------------------- */

static size_t put_character(char *text, uint32_t code)
{
    if (code < 0x80) {
        text[0] = (char)code;
        return 1;
    }
    if (code > 0x10FFFF || (code >= 0xD800 && code < 0xE000))
        code = 0xFFFD;
    size_t count = code < 0x800 ? 2 : code < 0x10000 ? 3 : 4;
    for (size_t i = count - 1; i > 0; i--, code >>= 6)
        text[i] = (char)(0x80 | (code & 0x3F));
    text[0] = (char)(0xF00 >> count | code);
    return count;
}

/* The character that a name such as amp or #x20 stands for, or 0. */
static uint32_t find_entity(struct svg_text name)
{
    static const struct {
        const char *name;
        uint32_t code;
    } names[] = { { "amp", '&' }, { "lt", '<' }, { "gt", '>' }, { "quot", '"' }, { "apos", '\'' },
                  { "nbsp", 0xA0 } };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (svg_text_is(name, names[i].name))
            return names[i].code;
    }
    if (name.length < 2 || name.start[0] != '#')
        return 0;
    bool is_hex = svg_lower(name.start[1]) == 'x';
    uint32_t code = 0;
    for (size_t i = is_hex ? 2 : 1; i < name.length; i++) {
        char c = svg_lower(name.start[i]);
        uint32_t digit = c >= '0' && c <= '9' ? (uint32_t)(c - '0')
                       : is_hex && c >= 'a' && c <= 'f' ? (uint32_t)(c - 'a' + 10) : 99;
        if (digit == 99 || code > 0x10FFFF)
            return 0;
        code = code * (is_hex ? 16 : 10) + digit;
    }
    return code;
}

/* Replace names such as &amp; by what they stand for. */
static struct svg_text decode(struct svg_text text)
{
    size_t i = 0;
    while (i < text.length && text.start[i] != '&')
        i++;
    if (i == text.length)
        return text;
    char *copy = svg_get(text.length + 4);
    size_t length = 0;
    for (i = 0; i < text.length; i++) {
        size_t end = i + 1;
        while (end < text.length && end < i + 12 && text.start[end] != ';')
            end++;
        uint32_t code = 0;
        if (text.start[i] == '&' && end < text.length && text.start[end] == ';')
            code = find_entity((struct svg_text){ text.start + i + 1, end - i - 1 });
        if (code) {
            length += put_character(copy + length, code);
            i = end;
        } else {
            copy[length++] = text.start[i];
        }
    }
    return (struct svg_text){ copy, length };
}

/* A name in lower case. */
static struct svg_text lower_name(struct svg_text name)
{
    bool is_lower = true;
    for (size_t i = 0; i < name.length; i++)
        is_lower &= svg_lower(name.start[i]) == name.start[i];
    if (is_lower)
        return name;
    char *copy = svg_get(name.length);
    for (size_t i = 0; i < name.length; i++)
        copy[i] = svg_lower(name.start[i]);
    return (struct svg_text){ copy, name.length };
}

/* Find a word. Returns the end if it is not there. */
static const char *find(const char *at, const char *end, const char *word)
{
    size_t length = strlen(word);
    for (; (size_t)(end - at) >= length; at++) {
        if (memcmp(at, word, length) == 0)
            return at;
    }
    return end;
}

static const char *after(const char *at, const char *end, const char *word)
{
    at = find(at, end, word);
    return at < end ? at + strlen(word) : end;
}

/* Go to the end of something that is no element, and starts at `at` with <! or <?. */
static const char *skip_other(const char *at, const char *end)
{
    if (end - at >= 4 && memcmp(at, "<!--", 4) == 0)
        return after(at + 4, end, "-->");
    if (at[1] == '?')
        return after(at, end, "?>");
    bool is_inside = false; /* a document type can have others in brackets */
    for (; at < end && (is_inside || *at != '>'); at++) {
        if (*at == '[' || *at == ']')
            is_inside = *at == '[';
    }
    return at < end ? at + 1 : end;
}

static bool ends_name(char c)
{
    return svg_is_blank(c) || c == '>' || c == '/' || c == '=' || c == '<';
}

static struct svg_text read_name(const char **at, const char *end)
{
    struct svg_text name = { *at, 0 };
    while (*at < end && !ends_name(**at))
        ++*at;
    name.length = (size_t)(*at - name.start);
    return name;
}

static void add_node(struct svg_node *parent, struct svg_node *node)
{
    node->parent = parent;
    node->previous = parent->last;
    if (parent->last)
        parent->last->next = node;
    else
        parent->first = node;
    parent->last = node;
}

static void add_text(struct svg_node *parent, struct svg_text text)
{
    if (text.length == 0)
        return;
    struct svg_node *node = svg_get(sizeof(*node));
    node->text = text;
    add_node(parent, node);
}

/* Read the attributes of an element, up to the end of its tag. Returns whether it is closed by that
 * already. */
static bool read_attributes(struct svg_node *node, const char **at, const char *end)
{
    struct svg_attribute **last = &node->attributes;
    for (;;) {
        while (*at < end && svg_is_blank(**at))
            ++*at;
        if (*at >= end || **at == '<')
            return false;
        if (**at == '>') {
            ++*at;
            return false;
        }
        if (**at == '/' || **at == '=') {
            bool is_closed = **at == '/' && *at + 1 < end && (*at)[1] == '>';
            *at += is_closed ? 2 : 1;
            if (is_closed)
                return true;
            continue;
        }
        struct svg_text name = lower_name(read_name(at, end)), value = { "", 0 };
        while (*at < end && svg_is_blank(**at))
            ++*at;
        if (*at < end && **at == '=') {
            ++*at;
            while (*at < end && svg_is_blank(**at))
                ++*at;
            char quote = *at < end ? **at : ' ';
            bool has_quote = quote == '"' || quote == '\'';
            *at += has_quote;
            value.start = *at;
            while (*at < end && (has_quote ? **at != quote : !svg_is_blank(**at) && **at != '>'))
                ++*at;
            value.length = (size_t)(*at - value.start);
            *at += has_quote && *at < end;
        }
        struct svg_attribute *attribute = svg_get(sizeof(*attribute));
        if (svg_text_is(name, "xlink:href"))
            name = (struct svg_text){ "href", 4 };
        attribute->name = name;
        attribute->value = decode(value);
        *last = attribute;
        last = &attribute->next;
    }
}

/* What an element is, without regard to a prefix such as in svg:path. */
static enum svg_tag find_tag(struct svg_text name)
{
    if (svg_starts_with(name, "svg:"))
        name.start += 4, name.length -= 4;
    for (size_t i = 0; i < sizeof(tags) / sizeof(tags[0]); i++) {
        if (svg_text_is(name, tags[i].name))
            return tags[i].tag;
    }
    return SVG_OTHER;
}

static struct svg_node *read_element(const char **at, const char *end, struct svg_node *parent,
                                     bool *is_closed)
{
    struct svg_node *node = svg_get(sizeof(*node));
    ++*at;
    node->name = lower_name(read_name(at, end));
    node->tag = find_tag(node->name);
    *is_closed = read_attributes(node, at, end);
    node->id = svg_attribute(node, "id");
    if (node->id.length > 0 && !svg_find(node->id)) {
        struct svg_node **list = id_list(node->id);
        node->next_id = *list;
        *list = node;
    }
    add_node(parent, node);
    return node;
}

struct svg_node *svg_parse(const char *data, size_t length)
{
    const char *at = data, *end = data + length;
    struct svg_node *top = svg_get(sizeof(*top)), *current = top, *root = NULL;
    struct svg_node *hidden = svg_get(sizeof(*hidden)); /* what is too deep goes there */
    int depth = 0, skipped = 0; /* so many are open that are too deep */
    memset(ids, 0, sizeof(ids));
    while (at < end) {
        const char *next = find(at, end, "<");
        if (next > at && root)
            add_text(current, decode((struct svg_text){ at, (size_t)(next - at) }));
        at = next;
        if (end - at < 2)
            break;
        if (end - at >= 9 && memcmp(at, "<![CDATA[", 9) == 0) {
            const char *stop = find(at, end, "]]>");
            if (root)
                add_text(current, (struct svg_text){ at + 9, (size_t)(stop - at) - 9 });
            at = stop < end ? stop + 3 : end;
        } else if (at[1] == '!' || at[1] == '?') {
            at = skip_other(at, end);
        } else if (at[1] == '/') {
            at += 2;
            struct svg_text name = lower_name(read_name(&at, end));
            at = after(at, end, ">");
            if (skipped > 0) {
                skipped--;
                continue;
            }
            /* One that was not opened means nothing, and others that are still open end too. */
            struct svg_node *node = current;
            int up = 0;
            while (node != top && (node->name.length != name.length ||
                                   memcmp(node->name.start, name.start, name.length) != 0))
                node = node->parent, up++;
            if (node != top) {
                current = node->parent;
                depth -= up + 1;
            }
            if (root && current == top)
                break;
        } else if (ends_name(at[1])) {
            at++;
        } else {
            bool is_closed, is_deep = depth >= MAX_DEPTH;
            struct svg_node *node = read_element(&at, end, is_deep ? hidden : current, &is_closed);
            if (!root && node->tag == SVG_SVG)
                root = node;
            if (is_closed)
                continue;
            if (is_deep) {
                skipped++;
            } else {
                current = node;
                depth++;
            }
        }
    }
    return root;
}

bool svg_is(const uint8_t *data, size_t length)
{
    const char *at = (const char *)data, *end = at + length;
    if (length > 3 && memcmp(data, "\xEF\xBB\xBF", 3) == 0)
        at += 3;
    for (;;) {
        while (at < end && svg_is_blank(*at))
            at++;
        if (end - at < 5 || *at != '<')
            return false;
        if (at[1] != '!' && at[1] != '?')
            break;
        at = skip_other(at, end);
    }
    at++;
    return find_tag(read_name(&at, end)) == SVG_SVG;
}
