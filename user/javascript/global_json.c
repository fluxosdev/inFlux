#include "engine.h"

/* JSON, and copies of objects. */

/* --- Reading ------------------------------------------------------------------- */

struct reader {
    struct js_string *text;
    size_t at;
};

static _Noreturn void fail(const struct reader *reader)
{
    if (reader->at >= reader->text->length)
        js_throw(JS_SYNTAX_ERROR, "the JSON ends too early");
    js_throw(JS_SYNTAX_ERROR, "the JSON is not valid at position %u", (unsigned)reader->at);
}

static uint32_t peek(const struct reader *reader)
{
    return reader->at < reader->text->length ? js_unit(reader->text, reader->at) : 0xFFFFFFFF;
}

static void skip_blanks(struct reader *reader)
{
    uint32_t c;
    while ((c = peek(reader)) == ' ' || c == '\n' || c == '\r' || c == '\t')
        reader->at++;
}

static bool skip(struct reader *reader, char c)
{
    skip_blanks(reader);
    if (peek(reader) != (uint8_t)c)
        return false;
    reader->at++;
    return true;
}

static struct js_string *read_string(struct reader *reader)
{
    size_t start = reader->at;
    while (peek(reader) != '"' && peek(reader) != '\\' && peek(reader) >= ' ' &&
           peek(reader) != 0xFFFFFFFF)
        reader->at++;
    if (peek(reader) == '"') /* most have nothing special in them */
        return js_string_part(reader->text, start, reader->at++ - start);
    struct js_builder builder = { 0 };
    js_put_part(&builder, reader->text, start, reader->at - start);
    for (;;) {
        uint32_t c = peek(reader);
        if (c == 0xFFFFFFFF || c < ' ')
            fail(reader);
        reader->at++;
        if (c == '"')
            return js_builder_finish(&builder);
        if (c != '\\') {
            js_put_unit(&builder, (uint16_t)c);
            continue;
        }
        static const char letters[] = "\"\\/bfnrt", meanings[] = "\"\\/\b\f\n\r\t";
        c = peek(reader);
        const char *letter = js_find_letter(letters, c);
        if (letter) {
            js_put_unit(&builder, (uint8_t)meanings[letter - letters]);
            reader->at++;
            continue;
        }
        if (c != 'u')
            fail(reader);
        uint32_t value = 0;
        reader->at++;
        for (int i = 0; i < 4; i++, reader->at++) {
            c = peek(reader);
            uint32_t digit = c >= '0' && c <= '9' ? c - '0'
                           : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : 16;
            if (digit == 16)
                fail(reader);
            value = 16 * value + digit;
        }
        js_put_unit(&builder, (uint16_t)value);
    }
}

static js_value read_number(struct reader *reader)
{
    size_t length = 0, start = reader->at;
    double number;
    for (uint32_t c; (c = peek(reader)) < 0x80 && ((c >= '0' && c <= '9') || c == '.' ||
                                                   c == '-' || c == '+' || (c | 32) == 'e');
         reader->at++)
        length++;
    struct js_string *part = js_string_part(reader->text, start, length);
    bool is_negative = length > 0 && js_unit(part, 0) == '-';
    const char *digits = part->bytes + is_negative;
    size_t left = length - is_negative;
    bool is_valid = left > 0 && digits[0] >= '0' && digits[0] <= '9' &&
                    !(left > 1 && digits[0] == '0' && digits[1] >= '0' && digits[1] <= '9') &&
                    digits[left - 1] != '.' && js_read_number(digits, left, &number) == left;
    if (!is_valid) {
        reader->at = start;
        fail(reader);
    }
    return js_number(is_negative ? -number : number);
}

static js_value read_value(struct reader *reader)
{
    js_check_stack();
    js_check_time();
    if (skip(reader, '{')) {
        js_value object = js_new_object();
        if (skip(reader, '}'))
            return object;
        do {
            if (!skip(reader, '"'))
                fail(reader);
            js_value name = js_to_name(js_from_string(read_string(reader)));
            if (!skip(reader, ':'))
                fail(reader);
            js_put(js_as_object(object), name, read_value(reader), PROPERTY_USUAL);
        } while (skip(reader, ','));
        if (!skip(reader, '}'))
            fail(reader);
        return object;
    }
    if (skip(reader, '[')) {
        js_value array = js_new_array();
        if (skip(reader, ']'))
            return array;
        do {
            js_append(array, read_value(reader));
        } while (skip(reader, ','));
        if (!skip(reader, ']'))
            fail(reader);
        return array;
    }
    if (skip(reader, '"'))
        return js_from_string(read_string(reader));
    static const struct {
        const char *word;
        js_value value;
    } words[] = { { "true", JS_TRUE }, { "false", JS_FALSE }, { "null", JS_NULL } };
    for (size_t i = 0; i < 3; i++) {
        size_t length = strlen(words[i].word), same = 0;
        while (same < length && reader->at + same < reader->text->length &&
               js_unit(reader->text, reader->at + same) == (uint8_t)words[i].word[same])
            same++;
        if (same == length) {
            reader->at += length;
            return words[i].value;
        }
    }
    return read_number(reader);
}

/* Let a function change all values, starting with the innermost ones. */
static js_value revive(js_value holder, js_value name, js_value function)
{
    js_value value = js_get_property(holder, js_to_name(name));
    js_check_stack();
    if (js_is(value, JS_OBJECT)) {
        const struct js_object *names = js_list_names(js_as_object(value), NAMES_STRINGS);
        for (uint32_t i = 0; i < names->length; i++) {
            js_value inner = js_to_name(names->items[i]);
            js_value result = revive(value, names->items[i], function);
            if (result == JS_UNDEFINED)
                js_delete(js_as_object(value), inner);
            else
                js_put(js_as_object(value), inner, result, PROPERTY_USUAL);
        }
    }
    js_value values[2] = { name, value };
    return js_call(function, holder, values, 2);
}

JS_FUNCTION(json_parse)
{
    struct reader reader = { js_string_whole(js_to_string(arguments[0])), 0 };
    js_value value = read_value(&reader);
    skip_blanks(&reader);
    if (reader.at < reader.text->length)
        fail(&reader);
    if (!js_is_function(arguments[1]))
        return value;
    js_value holder = js_new_object(), name = js_from_string(js.names.empty);
    js_put(js_as_object(holder), name, value, PROPERTY_USUAL);
    return revive(holder, name, arguments[1]);
}

/* --- Writing ---------------------------------------------------------------------------- */

/* The objects around the one that is written, so that none can be in itself. */
struct nesting {
    const struct nesting *outer;
    const struct js_object *object;
    int depth;
};

struct writer {
    struct js_builder builder;
    js_value function;       /* or undefined */
    struct js_object *names; /* those that are wanted, or NULL for all */
    struct js_string *indent;
    js_value holder, value;
};

static void put_quoted(struct js_builder *builder, struct js_string *string)
{
    js_string_whole(string);
    js_put_text(builder, "\"");
    for (size_t i = 0; i < string->length; i++) {
        uint16_t c = js_unit(string, i);
        bool is_half = c >= 0xD800 && c < 0xE000;
        if (is_half && c < 0xDC00 && i + 1 < string->length &&
            js_unit(string, i + 1) >= 0xDC00 && js_unit(string, i + 1) < 0xE000) {
            js_put_unit(builder, c);
            js_put_unit(builder, js_unit(string, ++i));
        } else if (c == '"' || c == '\\') {
            js_put_unit(builder, '\\');
            js_put_unit(builder, c);
        } else if (c < ' ' || is_half) {
            char text[8];
            const char *known = c == '\n' ? "\\n" : c == '\r' ? "\\r" : c == '\t' ? "\\t"
                              : c == '\b' ? "\\b" : c == '\f' ? "\\f" : NULL;
            snprintf(text, sizeof(text), "\\u%04x", c);
            js_put_text(builder, known ? known : text);
        } else {
            js_put_unit(builder, c);
        }
    }
    js_put_text(builder, "\"");
}

static void put_line(struct writer *writer, int depth)
{
    if (writer->indent->length == 0)
        return;
    js_put_unit(&writer->builder, '\n');
    for (int i = 0; i < depth; i++)
        js_put_string(&writer->builder, writer->indent);
}

static bool write_value(struct writer *writer, js_value holder, js_value name, js_value value,
                        const struct nesting *outer);

static void write_object(struct writer *writer, js_value value, const struct nesting *outer)
{
    struct js_object *object = js_as_object(value);
    struct nesting nesting = { outer, object, outer ? outer->depth + 1 : 1 };
    for (const struct nesting *other = outer; other; other = other->outer) {
        if (other->object == object)
            js_throw(JS_TYPE_ERROR, "an object that is in itself cannot become JSON");
    }
    bool is_array = js_is_array(value), is_empty = true;
    js_put_unit(&writer->builder, is_array ? '[' : '{');
    if (is_array) {
        uint32_t length = js_to_length(js_get_atom(value, js.names.length));
        for (uint32_t i = 0; i < length; i++) {
            if (i > 0)
                js_put_unit(&writer->builder, ',');
            put_line(writer, nesting.depth);
            if (!write_value(writer, value, js_number(i), js_get_at(value, i), &nesting))
                js_put_text(&writer->builder, "null");
            is_empty = false;
        }
    } else {
        const struct js_object *names = writer->names ? writer->names
                                                      : js_list_names(object, NAMES_STRINGS);
        for (uint32_t i = 0; i < names->length; i++) {
            js_value name = js_to_name(names->items[i]), inner = js_get_property(value, name);
            size_t length = writer->builder.length;
            if (!is_empty)
                js_put_unit(&writer->builder, ',');
            put_line(writer, nesting.depth);
            put_quoted(&writer->builder, js_to_string(name));
            js_put_text(&writer->builder, writer->indent->length ? ": " : ":");
            if (write_value(writer, value, name, inner, &nesting))
                is_empty = false;
            else
                writer->builder.length = length; /* functions and such are left out */
        }
    }
    if (!is_empty)
        put_line(writer, nesting.depth - 1);
    js_put_unit(&writer->builder, is_array ? ']' : '}');
}

/* Returns false if it is something that JSON does not have. */
static bool write_value(struct writer *writer, js_value holder, js_value name, js_value value,
                        const struct nesting *outer)
{
    js_check_stack();
    js_check_time();
    if (js_is(value, JS_OBJECT)) {
        js_value function = js_get(value, "toJSON"), text = js_from_string(js_to_string(name));
        if (js_is_function(function))
            value = js_call(function, value, &text, 1);
    }
    if (writer->function != JS_UNDEFINED) {
        js_value values[2] = { js_from_string(js_to_string(name)), value };
        value = js_call(writer->function, holder, values, 2);
    }
    if (js_is_class(value, CLASS_PRIMITIVE))
        value = js_as_object(value)->primitive;
    if (value == JS_UNDEFINED || js_is(value, JS_SYMBOL) || js_is_function(value))
        return false;
    if (js_is(value, JS_OBJECT))
        write_object(writer, value, outer);
    else if (js_is(value, JS_STRING))
        put_quoted(&writer->builder, js_as_string(value));
    else if (js_is_number(value) && !isfinite(js_as_number(value)))
        js_put_text(&writer->builder, "null");
    else
        js_put_string(&writer->builder, js_to_string(value));
    return true;
}

static void write_json(void *context)
{
    struct writer *writer = context;
    if (!write_value(writer, writer->holder, js_from_string(js.names.empty), writer->value, NULL))
        js_builder_free(&writer->builder);
}

JS_FUNCTION(json_stringify)
{
    struct writer writer = { .function = JS_UNDEFINED, .indent = js.names.empty,
                             .holder = js_new_object(), .value = arguments[0] };
    js_value error;
    if (js_is_function(arguments[1])) {
        writer.function = arguments[1];
    } else if (js_is_class(arguments[1], CLASS_ARRAY)) {
        const struct js_object *wanted = js_as_object(arguments[1]);
        writer.names = js_array_new(0);
        for (uint32_t i = 0; i < wanted->length; i++)
            js_array_push(writer.names, js_from_string(js_to_string(js_get_at(arguments[1], i))));
    }
    if (js_is_number(arguments[2])) {
        double blanks = js_to_integer(arguments[2]);
        writer.indent = js_string_from("          ", blanks < 0 ? 0 : blanks > 10
                                                                          ? 10 : (size_t)blanks);
    } else if (js_is(arguments[2], JS_STRING)) {
        struct js_string *indent = js_string_whole(js_as_string(arguments[2]));
        writer.indent = js_string_part(indent, 0, indent->length < 10 ? indent->length : 10);
    }
    js_put(js_as_object(writer.holder), js_from_string(js.names.empty), arguments[0],
           PROPERTY_USUAL);
    if (!js_attempt(write_json, &writer, &error)) {
        js_builder_free(&writer.builder);
        js_throw_value(error);
    }
    return writer.builder.length > 0 ? js_from_string(js_builder_finish(&writer.builder))
                                     : JS_UNDEFINED;
}

/* --- Copies --------------------------------------------------------------------------------- */

/* `known` has pairs of an object and its copy, for those that are in several places. */
static js_value copy(js_value value, struct js_object *known)
{
    js_check_stack();
    js_check_time();
    if (js_is_function(value) || js_is(value, JS_SYMBOL))
        js_throw(JS_TYPE_ERROR, "a function or symbol cannot be copied");
    if (!js_is(value, JS_OBJECT))
        return value;
    for (uint32_t i = 0; i < known->length; i += 2) {
        if (known->items[i] == value)
            return known->items[i + 1];
    }
    struct js_object *object = js_as_object(value), *result;
    js_value class;
    switch ((enum js_class)object->class) {
    case CLASS_DATE:
    case CLASS_PRIMITIVE:
        result = js_object_new((enum js_class)object->class, object->prototype);
        result->primitive = object->primitive;
        return js_from_object(result);
    case CLASS_REGEXP:
        return js_regexp_new(object->source,
                             js_to_string(js_get(value, "flags")));
    case CLASS_MAP:
    case CLASS_SET: {
        js_value state[3], item, entries = js_new_array();
        class = js_get(js_global(), object->class == CLASS_MAP ? "Map" : "Set");
        js_start_iteration(value, state);
        while (js_next_iteration(state, &item))
            js_append(entries, item);
        entries = copy(entries, known);
        return js_construct(class, &entries, 1, class);
    }
    case CLASS_BUFFER:
    case CLASS_VIEW:
        return js_call_method(value, "slice", NULL, 0);
    case CLASS_ARRAY:
        result = js_array_new(object->length);
        break;
    case CLASS_ERROR:
        result = js_object_new(CLASS_ERROR, object->prototype);
        break;
    case CLASS_OBJECT:
    case CLASS_ARGUMENTS:
        result = js_object_new(CLASS_OBJECT, js.object_prototype);
        break;
    default:
        js_throw(JS_TYPE_ERROR, "this kind of object cannot be copied");
    }
    js_array_push(known, value);
    js_array_push(known, js_from_object(result));
    bool is_error = object->class == CLASS_ERROR;
    const struct js_object *names = js_list_names(object, NAMES_STRINGS |
                                                              (is_error ? NAMES_HIDDEN : 0));
    for (uint32_t i = 0; i < names->length; i++) {
        js_value name = js_to_name(names->items[i]);
        js_put(result, name, copy(js_get_property(value, name), known),
               is_error ? PROPERTY_HIDDEN : PROPERTY_USUAL);
    }
    return js_from_object(result);
}

JS_FUNCTION(structured_clone)
{
    return copy(arguments[0], js_array_new(0));
}

void js_add_json(void)
{
    static const struct js_member functions[] = {
        { "parse", json_parse, 2 },
        { "stringify", json_stringify, 3 },
    };
    js_value json = js_new_object();
    JS_ADD_MEMBERS(json, functions);
    js_put(js_as_object(json), js_from_symbol(js.to_string_tag), js_word("JSON"),
           PROPERTY_CONFIGURABLE);
    js_put_word(js.global, "JSON", json, PROPERTY_HIDDEN);
    js_put_word(js.global, "structuredClone",
                js_new_function("structuredClone", structured_clone, 1, 0), PROPERTY_HIDDEN);
}
