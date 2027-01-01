#include "browser.h"
#include "lib/unicode.h"

/*
 * Reading HTML: a file is split into tags, text and comments. As every file is shown somehow, there
 * are no errors.
 */

struct reader {
    struct page *page;
    struct builder *builder;
    const char *at, *end;
};

/* --- Encodings ------------------------------------------------------------- */

/* What the bytes from 0x80 to 0x9F are in windows-1252. The others are the same as in Unicode. This
 * is also what is meant by ISO 8859-1 and ASCII on the web. */
static const uint16_t windows_1252[32] = {
    0x20AC, 0xFFFD, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
    0x2039, 0x0152, 0xFFFD, 0x017D, 0xFFFD, 0xFFFD, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
    0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0xFFFD, 0x017E, 0x0178,
};

static bool is_utf8(const char *text, size_t length)
{
    char last[8] = { 0 };
    const char *end = text + length;
    while (end - text >= 4) {
        const char *start = text;
        uint32_t c = (uint8_t)*text < 0x80 ? (uint8_t)*text++ : utf8_next(&text);
        if (c == REPLACEMENT_CHARACTER && (text - start != 3 || (uint8_t)start[0] != 0xEF))
            return false;
    }
    memcpy(last, text, (size_t)(end - text));
    for (const char *rest = last; *rest;) {
        if (utf8_next(&rest) == REPLACEMENT_CHARACTER)
            return false;
    }
    return true;
}

static struct text decode_windows_1252(struct arena *arena, const char *text, size_t length)
{
    char *result = arena_get(arena, length * 3 + 1);
    size_t used = 0;
    for (size_t i = 0; i < length; i++) {
        uint8_t c = (uint8_t)text[i];
        used += utf8_put(result + used, c >= 0x80 && c < 0xA0 ? windows_1252[c - 0x80] : c);
    }
    return (struct text){ result, used };
}

/* Find what follows "charset=". Returns an empty text if it is not there. */
static struct text find_charset(struct text text)
{
    static const char name[] = "charset";
    for (; text.length > strlen(name); text.start++, text.length--) {
        if (!text_is((struct text){ text.start, strlen(name) }, name))
            continue;
        struct text rest = { text.start + strlen(name), text.length - strlen(name) };
        while (rest.length > 0 && is_blank(rest.start[0]))
            rest.start++, rest.length--;
        if (rest.length == 0 || rest.start[0] != '=')
            continue;
        do {
            rest.start++, rest.length--;
        } while (rest.length > 0 && (is_blank(rest.start[0]) || rest.start[0] == '"' ||
                                     rest.start[0] == '\''));
        struct text charset = { rest.start, 0 };
        while (charset.length < rest.length &&
               (is_letter(rest.start[charset.length]) || is_digit(rest.start[charset.length]) ||
                rest.start[charset.length] == '-' || rest.start[charset.length] == '_'))
            charset.length++;
        return charset;
    }
    return (struct text){ text.start, 0 };
}

/* Turn a file into UTF-8. The server knows best what it is, then the file itself. */
static struct text decode(struct arena *arena, const char *text, size_t length, const char *type)
{
    if (length >= 3 && memcmp(text, "\xEF\xBB\xBF", 3) == 0)
        return (struct text){ arena_copy(arena, text + 3, length - 3), length - 3 };
    struct text charset = find_charset((struct text){ type, strlen(type) });
    if (charset.length == 0)
        charset = find_charset((struct text){ text, length < 1024 ? length : 1024 });
    if (text_is(charset, "utf-8") || text_is(charset, "utf8") || is_utf8(text, length))
        return (struct text){ arena_copy(arena, text, length), length };
    return decode_windows_1252(arena, text, length);
}

/* --- Characters with a name or number -------------------------------------- */

static bool is_name(char c)
{
    return is_letter(c) || is_digit(c);
}

/* Read &#60; or &#x3C;. Returns the position after it, or NULL if it is something else. */
static const char *decode_number(const char *at, const char *end, uint32_t *code)
{
    at += 2;
    bool is_hex = at < end && to_lower(*at) == 'x';
    at += is_hex;
    const char *start = at;
    uint32_t number = 0;
    for (; at < end && (is_hex ? hex_value(*at) >= 0 : is_digit(*at)); at++) {
        if (number < 0x110000)
            number = number * (is_hex ? 16 : 10) + (uint32_t)hex_value(*at);
    }
    if (at == start)
        return NULL;
    if (at < end && *at == ';')
        at++;
    if (number >= 0x80 && number < 0xA0)
        number = windows_1252[number - 0x80];
    if (number == 0 || number > 0x10FFFF || (number >= 0xD800 && number < 0xE000))
        number = REPLACEMENT_CHARACTER;
    *code = number;
    return at;
}

/* Some names also work without the semicolon at the end, as they are that old. */
static bool is_old_name(struct text name, uint32_t code)
{
    return code == '&' || code == '<' || code == '>' || code == '"' ||
           (code >= 0xA0 && code < 0x100 && !text_is(name, "half"));
}

/* Read &lt; or similar in the same way. */
static const char *decode_name(const char *at, const char *end, bool is_attribute, uint32_t *code)
{
    struct text name = { at + 1, 0 };
    while (name.start + name.length < end && name.length < 32 &&
           is_name(name.start[name.length]))
        name.length++;
    const char *after = name.start + name.length;
    if (name.length == 0)
        return NULL;
    if (after < end && *after == ';') {
        *code = entity_code(name);
        if (*code)
            return after + 1;
    }
    if (is_attribute && after < end && (*after == '=' || *after == ';'))
        return NULL; /* most likely it belongs to an address, as in ?a=1&copy=2 */
    for (size_t length = name.length; length >= 2; length--) {
        struct text old = { name.start, length };
        *code = entity_code(old);
        if (is_old_name(old, *code))
            return is_attribute && length < name.length ? NULL : name.start + length;
    }
    return NULL;
}

struct text html_decode(struct arena *arena, struct text text, bool is_attribute)
{
    size_t plain = 0;
    while (plain < text.length && text.start[plain] != '&' && text.start[plain] != '\r' &&
           text.start[plain] != '\0')
        plain++;
    if (plain == text.length)
        return text;
    /* The result is never longer, as the shortest names have two letters. */
    char *result = arena_copy(arena, text.start, text.length);
    size_t used = plain;
    for (const char *at = text.start + plain, *end = text.start + text.length; at < end;) {
        uint32_t code;
        const char *after = NULL;
        if (*at == '&' && end - at > 2)
            after = at[1] == '#' ? decode_number(at, end, &code)
                                 : decode_name(at, end, is_attribute, &code);
        if (after) {
            used += utf8_put(result + used, code);
            at = after;
        } else if (*at == '\r') {
            if (at + 1 == end || at[1] != '\n')
                result[used++] = '\n';
            at++;
        } else if (*at == '\0') {
            at++;
        } else {
            result[used++] = *at++;
        }
    }
    return (struct text){ result, used };
}

/* --- Tags ------------------------------------------------------------------- */

static bool starts_with(const struct reader *reader, const char *text)
{
    size_t length = strlen(text);
    return (size_t)(reader->end - reader->at) >= length &&
           text_is((struct text){ reader->at, length }, text);
}

/* Skip everything up to this text, and the text itself. */
static void skip_until(struct reader *reader, const char *text)
{
    while (reader->at < reader->end && !starts_with(reader, text))
        reader->at++;
    if (reader->at < reader->end)
        reader->at += strlen(text);
}

static void skip_blanks(struct reader *reader)
{
    while (reader->at < reader->end && is_blank(*reader->at))
        reader->at++;
}

/* The name of an element or attribute, as an atom in lower case. */
static struct atom *read_name(struct reader *reader, bool is_attribute)
{
    char name[128];
    size_t length = 0;
    const char *start = reader->at;
    while (reader->at < reader->end) {
        char c = *reader->at;
        if (is_blank(c) || c == '>' || c == '/' ||
            (is_attribute && c == '=' && reader->at > start))
            break;
        if (length < sizeof(name))
            name[length++] = to_lower(c);
        reader->at++;
    }
    return page_atom(reader->page, (struct text){ name, length });
}

static const char *read_value(struct reader *reader)
{
    struct text value = { reader->at, 0 };
    char quote = reader->at < reader->end ? *reader->at : '\0';
    if (quote == '"' || quote == '\'') {
        value.start = ++reader->at;
        while (reader->at < reader->end && *reader->at != quote)
            reader->at++;
        value.length = (size_t)(reader->at - value.start);
        if (reader->at < reader->end)
            reader->at++;
    } else {
        while (reader->at < reader->end && !is_blank(*reader->at) && *reader->at != '>')
            reader->at++;
        value.length = (size_t)(reader->at - value.start);
    }
    value = html_decode(&reader->page->arena, value, true);
    return arena_copy(&reader->page->arena, value.start, value.length);
}

/* Read everything up to the end of a tag. `is_closed` is for <like this/>. */
static struct attribute *read_attributes(struct reader *reader, bool *is_closed)
{
    struct attribute *first = NULL, **end = &first;
    int count = 0;
    *is_closed = false;
    for (;;) {
        skip_blanks(reader);
        if (reader->at == reader->end)
            return first;
        if (*reader->at == '>') {
            reader->at++;
            return first;
        }
        if (*reader->at == '/') {
            reader->at++;
            *is_closed = reader->at < reader->end && *reader->at == '>';
            continue;
        }
        const struct atom *name = read_name(reader, true);
        const char *value = "";
        skip_blanks(reader);
        if (reader->at < reader->end && *reader->at == '=') {
            reader->at++;
            skip_blanks(reader);
            value = read_value(reader);
        }
        bool is_known = ++count > 256; /* no element really has that many */
        for (struct attribute *other = first; other && !is_known; other = other->next)
            is_known = other->name == name;
        if (is_known)
            continue; /* the first one counts */
        *end = arena_get(&reader->page->arena, sizeof(**end));
        **end = (struct attribute){ .name = name, .value = value };
        end = &(*end)->next;
    }
}

/* What is in some elements is no HTML. It goes up to the tag that closes them. */
static void read_raw(struct reader *reader, struct atom *name, bool has_entities)
{
    struct text text = { reader->at, 0 };
    for (; reader->at < reader->end; reader->at++) {
        if (*reader->at != '<' || (size_t)(reader->end - reader->at) < name->length + 3 ||
            reader->at[1] != '/' ||
            !text_is((struct text){ reader->at + 2, name->length }, name->text))
            continue;
        char after = reader->at[2 + name->length];
        if (is_blank(after) || after == '>' || after == '/')
            break;
    }
    text.length = (size_t)(reader->at - text.start);
    if (has_entities)
        text = html_decode(&reader->page->arena, text, false);
    builder_text(reader->builder, text.start, text.length);
    skip_until(reader, ">");
    builder_close(reader->builder, name);
}

static void read_tag(struct reader *reader)
{
    bool is_end = reader->at[1] == '/', is_closed;
    reader->at += is_end ? 2 : 1;
    struct atom *name = read_name(reader, false);
    struct attribute *attributes = read_attributes(reader, &is_closed);
    if (is_end) {
        builder_close(reader->builder, name);
        return;
    }
    bool is_foreign = builder_is_foreign(reader->builder);
    builder_open(reader->builder, name, attributes, is_closed);
    if (is_foreign && is_closed)
        return;
    switch (name->tag) {
    case TAG_SCRIPT:
    case TAG_STYLE:
    case TAG_XMP:
    case TAG_IFRAME:
    case TAG_NOFRAMES:
        read_raw(reader, name, false);
        break;
    case TAG_NOSCRIPT:
        if (reader->page->runs_scripts)
            read_raw(reader, name, false);
        break;
    case TAG_TITLE:
    case TAG_TEXTAREA:
        read_raw(reader, name, true);
        break;
    case TAG_PLAINTEXT:
        builder_text(reader->builder, reader->at, (size_t)(reader->end - reader->at));
        reader->at = reader->end;
        break;
    default:
        break;
    }
}

static void read_comment(struct reader *reader)
{
    reader->at += strlen("<!--");
    const char *start = reader->at;
    if (starts_with(reader, ">")) {
        reader->at++;
    } else if (starts_with(reader, "->")) {
        reader->at += 2;
    } else {
        skip_until(reader, "-->");
        if (!reader->page->runs_scripts) /* nobody else looks at them */
            return;
        size_t length = (size_t)(reader->at - start);
        length -= length >= 3 && memcmp(reader->at - 3, "-->", 3) == 0 ? 3 : 0;
        builder_comment(reader->builder, start, length);
    }
}

/* Read <!DOCTYPE ...>, which tells whether a page is meant for browsers that follow standards. */
static void read_doctype(struct reader *reader)
{
    const char *start = reader->at;
    skip_until(reader, ">");
    struct text text = { start, (size_t)(reader->at - start) };
    bool has_address = text_contains(text, "http://");
    reader->page->is_old =
        text_contains(text, "//dtd html 2") || text_contains(text, "//dtd html 3") ||
        text_contains(text, "//dtd html 4.0 ") ||
        (!has_address && (text_contains(text, "//dtd html 4.01 transitional") ||
                          text_contains(text, "//dtd html 4.01 frameset")));
}

static void read_all(struct reader *reader)
{
    while (reader->at < reader->end) {
        const char *start = reader->at;
        while (reader->at < reader->end) {
            if (*reader->at == '<' && reader->end - reader->at > 1) {
                char next = reader->at[1];
                if (is_letter(next) || next == '!' || next == '?' || next == '/')
                    break;
            }
            reader->at++;
        }
        if (reader->at > start) {
            struct text part = { start, (size_t)(reader->at - start) };
            part = html_decode(&reader->page->arena, part, false);
            builder_text(reader->builder, part.start, part.length);
        }
        if (reader->at == reader->end)
            break;
        if (starts_with(reader, "<!--")) {
            read_comment(reader);
        } else if (starts_with(reader, "<!doctype") && !reader->page->body) {
            read_doctype(reader);
        } else if (builder_is_foreign(reader->builder) && starts_with(reader, "<![cdata[")) {
            reader->at += strlen("<![cdata[");
            start = reader->at;
            skip_until(reader, "]]>");
        } else if (is_letter(reader->at[1]) ||
                   (reader->at[1] == '/' && reader->end - reader->at > 2 &&
                    is_letter(reader->at[2]))) {
            read_tag(reader);
        } else {
            skip_until(reader, ">"); /* such as <!DOCTYPE html> */
        }
    }
}

void html_parse(struct page *page, const char *text, size_t length, const char *type)
{
    struct text file = decode(&page->arena, text, length, type);
    struct reader reader = { page, builder_start(page), file.start, file.start + file.length };
    page->is_old = true;
    read_all(&reader);
    builder_finish(reader.builder);
}

struct node *html_parse_part(struct page *page, const struct node *around, const char *text,
                             size_t length)
{
    const char *copy = arena_copy(&page->arena, text, length);
    struct reader reader = { page, builder_start_part(page, around), copy, copy + length };
    read_all(&reader);
    return builder_finish_part(reader.builder);
}
