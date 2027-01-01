#include "engine.h"

/* String, RegExp, and the functions for addresses. */

/* The text that a function of a string is called for. */
static struct js_string *self_string(js_value self)
{
    if (js_is_nothing(self))
        js_throw(JS_TYPE_ERROR, "a function for texts is used with %s",
                 self == JS_NULL ? "null" : "undefined");
    return js_string_whole(js_to_string(self));
}

static js_value part(struct js_string *string, size_t start, size_t end)
{
    return start < end ? js_from_string(js_string_part(string, start, end - start))
                       : js_from_string(js.names.empty);
}

/* --- Making strings --------------------------------------------------------------------- */

JS_FUNCTION(string_new)
{
    js_value target = js.new_target;
    struct js_string *string = count == 0 ? js.names.empty
                             : js_is(arguments[0], JS_SYMBOL) && target == JS_UNDEFINED
                                 ? js_to_string(js_call_method(arguments[0], "toString", NULL, 0))
                                 : js_to_string(arguments[0]);
    if (target == JS_UNDEFINED)
        return js_from_string(string);
    struct js_object *object = js_make(CLASS_PRIMITIVE, js.string_prototype);
    object->primitive = js_from_string(string);
    return js_from_object(object);
}

/* With `option`, whole characters, or else units of UTF-16. */
JS_FUNCTION(string_from_codes)
{
    struct js_builder builder = { 0 };
    for (int i = 0; i < count; i++) {
        double code = js_to_number(arguments[i]);
        if (!option) {
            js_put_unit(&builder, (uint16_t)js_to_int32(js_number(code)));
            continue;
        }
        if (!(code >= 0 && code <= 0x10FFFF && code == (uint32_t)code)) {
            js_builder_free(&builder);
            js_throw(JS_RANGE_ERROR, "there is no such character");
        }
        js_put_character(&builder, (uint32_t)code);
    }
    return js_from_string(js_builder_finish(&builder));
}

JS_FUNCTION(string_raw)
{
    js_value raw = js_get(arguments[0], "raw");
    uint32_t length = js_to_length(js_get_atom(raw, js.names.length));
    struct js_string *result = js.names.empty;
    for (uint32_t i = 0; i < length; i++) {
        js_check_time();
        result = js_string_join(result, js_to_string(js_get_at(raw, i)));
        if (i + 1 < length && i + 1 < (uint32_t)count)
            result = js_string_join(result, js_to_string(arguments[i + 1]));
    }
    return js_from_string(result);
}

/* --- Parts of strings ---------------------------------------------------------------------- */

enum { CHARACTER_TEXT, CHARACTER_CODE, CHARACTER_WHOLE_CODE, CHARACTER_AT };

JS_FUNCTION(string_character)
{
    struct js_string *string = self_string(self);
    double index = js_to_integer(arguments[0]);
    if (option == CHARACTER_AT && index < 0)
        index += string->length;
    if (index < 0 || index >= string->length)
        return option == CHARACTER_TEXT ? js_from_string(js.names.empty)
             : option == CHARACTER_CODE ? js_number(NAN) : JS_UNDEFINED;
    size_t position = (size_t)index, length;
    if (option == CHARACTER_CODE)
        return js_number(js_unit(string, position));
    if (option == CHARACTER_WHOLE_CODE)
        return js_number(js_character(string, position, &length));
    return js_from_string(js_string_from_unit(js_unit(string, position)));
}

JS_FUNCTION(string_slice)
{
    struct js_string *string = self_string(self);
    uint32_t start = js_to_position(arguments[0], string->length, 0);
    return part(string, start, js_to_position(arguments[1], string->length, string->length));
}

static uint32_t limit(js_value value, uint32_t length, uint32_t other)
{
    if (value == JS_UNDEFINED)
        return other;
    uint32_t position = js_to_length(value);
    return position < length ? position : length;
}

JS_FUNCTION(string_substring)
{
    struct js_string *string = self_string(self);
    uint32_t start = limit(arguments[0], string->length, 0);
    uint32_t end = limit(arguments[1], string->length, string->length);
    return start < end ? part(string, start, end) : part(string, end, start);
}

JS_FUNCTION(string_substr)
{
    struct js_string *string = self_string(self);
    uint32_t start = js_to_position(arguments[0], string->length, 0);
    uint32_t length = limit(arguments[1], string->length - start, string->length - start);
    return part(string, start, start + length);
}

/* `option`: 1 for the start, 2 for the end. */
JS_FUNCTION(string_trim)
{
    struct js_string *string = self_string(self);
    size_t start = 0, end = string->length;
    while (option & 1 && start < end && js_is_space(js_unit(string, start)))
        start++;
    while (option & 2 && end > start && js_is_space(js_unit(string, end - 1)))
        end--;
    return part(string, start, end);
}

/* --- Searching -------------------------------------------------------------------------------- */

static struct js_string *wanted_text(js_value value)
{
    if (js_is_class(value, CLASS_REGEXP))
        js_throw(JS_TYPE_ERROR, "a regular expression cannot be used here");
    return js_string_whole(js_to_string(value));
}

JS_FUNCTION(string_index_of)
{
    struct js_string *string = self_string(self);
    struct js_string *wanted = js_string_whole(js_to_string(arguments[0]));
    return js_number((double)js_string_find(string, wanted,
                                            limit(arguments[1], string->length, 0)));
}

JS_FUNCTION(string_last_index_of)
{
    struct js_string *string = self_string(self);
    struct js_string *wanted = js_string_whole(js_to_string(arguments[0]));
    double from = js_to_number(arguments[1]);
    size_t position = from != from || from >= string->length ? string->length
                    : from <= 0 ? 0 : (size_t)from;
    return js_number((double)js_string_find_last(string, wanted, position));
}

JS_FUNCTION(string_includes)
{
    struct js_string *string = self_string(self), *wanted = wanted_text(arguments[0]);
    return js_boolean(js_string_find(string, wanted, limit(arguments[1], string->length, 0)) >= 0);
}

static bool has_at(const struct js_string *string, const struct js_string *wanted, size_t position)
{
    if (wanted->length > string->length - position)
        return false;
    for (size_t i = 0; i < wanted->length; i++) {
        if (js_unit(string, position + i) != js_unit(wanted, i))
            return false;
    }
    return true;
}

/* With `option` at the end. */
JS_FUNCTION(string_starts_with)
{
    struct js_string *string = self_string(self), *wanted = wanted_text(arguments[0]);
    uint32_t position = limit(arguments[1], string->length, option ? string->length : 0);
    if (option) {
        if (wanted->length > position)
            return JS_FALSE;
        position -= wanted->length;
    }
    return js_boolean(has_at(string, wanted, position));
}

JS_FUNCTION(string_compare)
{
    struct js_string *a = self_string(self), *b = js_string_whole(js_to_string(arguments[0]));
    /* First as if all letters were small, then the small ones come first. */
    size_t length = a->length < b->length ? a->length : b->length;
    for (size_t i = 0; i < length; i++) {
        uint32_t x = js_lower(js_unit(a, i)), y = js_lower(js_unit(b, i));
        if (x != y)
            return js_number(x < y ? -1 : 1);
    }
    if (a->length != b->length)
        return js_number(a->length < b->length ? -1 : 1);
    int order = js_string_compare(a, b);
    return js_number(order < 0 ? 1 : order > 0 ? -1 : 0);
}

/* --- Changed copies --------------------------------------------------------------------------- */

JS_FUNCTION(string_change_case)
{
    struct js_string *string = self_string(self);
    struct js_builder builder = { 0 };
    for (size_t i = 0, length; i < string->length; i += length) {
        uint32_t c = js_character(string, i, &length);
        if (option && c == 0xDF)
            js_put_text(&builder, "SS");
        else
            js_put_character(&builder, option ? js_upper(c) : js_lower(c));
    }
    return js_from_string(js_builder_finish(&builder));
}

static js_value repeat(struct js_string *string, double times)
{
    if (!(times >= 0) || times * string->length > MAX_LENGTH)
        js_throw(JS_RANGE_ERROR, "the text would be too long");
    struct js_string *result = js.names.empty;
    for (uint32_t left = string->length ? (uint32_t)times : 0; left; left /= 2) {
        if (left & 1)
            result = js_string_join(result, string);
        if (left > 1)
            string = js_string_join(string, string);
    }
    return js_from_string(result);
}

JS_FUNCTION(string_repeat)
{
    struct js_string *string = self_string(self);
    return repeat(string, js_to_integer(arguments[0]));
}

/* With `option` at the end. */
JS_FUNCTION(string_pad)
{
    struct js_string *string = self_string(self);
    uint32_t length = js_to_length(arguments[0]);
    struct js_string *filler = arguments[1] == JS_UNDEFINED
                                   ? js_word_atom(" ")
                                   : js_string_whole(js_to_string(arguments[1]));
    if (length <= string->length || filler->length == 0)
        return js_from_string(string);
    length -= string->length;
    struct js_string *padding = js_as_string(repeat(filler, length / filler->length + 1.0));
    padding = js_string_part(js_string_whole(padding), 0, length);
    return js_from_string(option ? js_string_join(string, padding)
                                 : js_string_join(padding, string));
}

JS_FUNCTION(string_concat)
{
    struct js_string *string = self_string(self);
    for (int i = 0; i < count; i++)
        string = js_string_join(string, js_to_string(arguments[i]));
    return js_from_string(string);
}

/* Different ways to write the same character are left as they are. */
JS_FUNCTION(string_same)
{
    return js_from_string(self_string(self));
}

JS_FUNCTION(string_value_of)
{
    if (js_is_class(self, CLASS_PRIMITIVE))
        self = js_as_object(self)->primitive;
    if (!js_is(self, JS_STRING))
        js_throw(JS_TYPE_ERROR, "this is no text");
    return self;
}

JS_FUNCTION(string_iterator)
{
    return js_from_object(js_new_iterator(js_from_string(self_string(self)), ITERATE_STRING,
                                          YIELD_VALUES));
}

/* --- Regular expressions ---------------------------------------------------------------------- */

static struct js_object *need_regexp(js_value value)
{
    if (!js_is_class(value, CLASS_REGEXP))
        js_throw(JS_TYPE_ERROR, "this is no regular expression");
    return js_as_object(value);
}

static js_value make_regexp(struct js_object *object, struct js_string *source,
                            struct js_string *flags)
{
    object->program = js_regexp_compile(source, flags);
    object->source = source;
    js_put(object, js_from_string(js.names.lastIndex), js_number(0), PROPERTY_WRITABLE);
    return js_from_object(object);
}

js_value js_regexp_new(struct js_string *source, struct js_string *flags)
{
    return make_regexp(js_object_new(CLASS_REGEXP, js.regexp_prototype), source, flags);
}

static struct js_string *flags_of(const struct js_object *regexp)
{
    char text[8];
    size_t length = 0;
    for (const char *flag = "dgimsuy"; *flag; flag++) {
        if (js_regexp_has_flag(regexp->program, *flag))
            text[length++] = *flag;
    }
    return js_atom(text, length);
}

JS_FUNCTION(regexp_new)
{
    js_value source = arguments[0], flags = arguments[1];
    if (js_is_class(source, CLASS_REGEXP)) {
        const struct js_object *other = js_as_object(source);
        if (js.new_target == JS_UNDEFINED && flags == JS_UNDEFINED)
            return source;
        source = js_from_string(other->source);
        if (flags == JS_UNDEFINED)
            flags = js_from_string(flags_of(other));
    }
    struct js_string *text = source == JS_UNDEFINED ? js.names.empty : js_to_string(source);
    struct js_string *letters = flags == JS_UNDEFINED ? js.names.empty : js_to_string(flags);
    return make_regexp(js_make(CLASS_REGEXP, js.regexp_prototype), js_string_whole(text), letters);
}

struct js_string *js_regexp_text(struct js_object *regexp)
{
    struct js_string *source = js_string_whole(regexp->source);
    struct js_builder builder = { 0 };
    bool is_in_set = false;
    js_put_text(&builder, source->length ? "/" : "/(?:)");
    for (size_t i = 0; i < source->length; i++) {
        uint16_t unit = js_unit(source, i);
        if (unit == '/' && !is_in_set)
            js_put_text(&builder, "\\");
        is_in_set = unit == '[' || (is_in_set && unit != ']');
        if (unit == '\n')
            js_put_text(&builder, "\\n");
        else
            js_put_unit(&builder, unit);
        if (unit == '\\' && i + 1 < source->length)
            js_put_unit(&builder, js_unit(source, ++i));
    }
    js_put_text(&builder, "/");
    js_put_string(&builder, flags_of(regexp));
    return js_builder_finish(&builder);
}

JS_FUNCTION(regexp_to_string)
{
    return js_from_string(js_regexp_text(need_regexp(self)));
}

JS_FUNCTION(regexp_source)
{
    struct js_string *text = js_regexp_text(need_regexp(self));
    size_t end = text->length;
    while (js_unit(text, end - 1) != '/')
        end--;
    return part(text, 1, end - 1);
}

JS_FUNCTION(regexp_flags)
{
    return js_from_string(flags_of(need_regexp(self)));
}

/* `option` is the letter. */
JS_FUNCTION(regexp_flag)
{
    return js_boolean(js_regexp_has_flag(need_regexp(self)->program, (char)option));
}

static js_value group(struct js_string *text, const int *groups, int index)
{
    int start = groups[2 * index], end = groups[2 * index + 1];
    return start < 0 || end < 0 ? JS_UNDEFINED : part(text, (size_t)start, (size_t)end);
}

static js_value named_groups(const struct js_program *program, struct js_string *text,
                             const int *groups)
{
    js_value result = JS_UNDEFINED;
    for (int i = 1; i < js_regexp_groups(program); i++) {
        struct js_string *name = js_regexp_group_name(program, i);
        if (!name)
            continue;
        if (result == JS_UNDEFINED)
            result = js_from_object(js_object_new(CLASS_OBJECT, NULL));
        js_put(js_as_object(result), js_to_name(js_from_string(name)), group(text, groups, i),
               PROPERTY_USUAL);
    }
    return result;
}

static js_value make_match(const struct js_program *program, struct js_string *text,
                           const int *groups)
{
    struct js_object *match = js_array_new(0);
    for (int i = 0; i < js_regexp_groups(program); i++)
        js_array_push(match, group(text, groups, i));
    js_put(match, js_from_string(js.names.index), js_number(groups[0]), PROPERTY_USUAL);
    js_put(match, js_from_string(js.names.input), js_from_string(text), PROPERTY_USUAL);
    js_put(match, js_from_string(js.names.groups), named_groups(program, text, groups),
           PROPERTY_USUAL);
    return js_from_object(match);
}

static void set_last_index(struct js_object *regexp, size_t index)
{
    js_set_property(js_from_object(regexp), js_from_string(js.names.lastIndex), js_number(index),
                    true);
}

static int *new_groups(const struct js_program *program)
{
    return js_memory_get(2 * sizeof(int) * (size_t)js_regexp_groups(program));
}

static void free_groups(const struct js_program *program, int *groups)
{
    js_memory_free(groups, 2 * sizeof(int) * (size_t)js_regexp_groups(program));
}

/* The next match, from where the last one has ended if the flags say so. */
static bool find_next(struct js_object *regexp, struct js_string *text, int *groups)
{
    bool has_position = js_regexp_has_flag(regexp->program, 'g') ||
                        js_regexp_has_flag(regexp->program, 'y');
    uint32_t start = 0;
    if (has_position)
        start = js_to_length(js_get_atom(js_from_object(regexp), js.names.lastIndex));
    bool is_found = start <= text->length &&
                    js_regexp_match(regexp->program, text, start, groups);
    if (has_position)
        set_last_index(regexp, is_found ? (size_t)groups[1] : 0);
    return is_found;
}

/* With `option`, only whether there is one. */
JS_FUNCTION(regexp_exec)
{
    struct js_object *regexp = need_regexp(self);
    struct js_string *text = js_string_whole(js_to_string(arguments[0]));
    int *groups = new_groups(regexp->program);
    bool is_found = find_next(regexp, text, groups);
    js_value result = option ? js_boolean(is_found)
                    : is_found ? make_match(regexp->program, text, groups) : JS_NULL;
    free_groups(regexp->program, groups);
    return result;
}

/* All matches in a text one after another. After an empty one, it goes on with the next
 * character. */
struct matches {
    const struct js_program *program;
    struct js_string *text;
    int *groups;
    size_t position;
};

static bool next_match(struct matches *matches)
{
    size_t length;
    js_check_time();
    if (matches->position > matches->text->length ||
        !js_regexp_match(matches->program, matches->text, matches->position, matches->groups))
        return false;
    matches->position = (size_t)matches->groups[1];
    if (matches->groups[0] == matches->groups[1]) {
        bool is_pair = js_regexp_has_flag(matches->program, 'u') &&
                       matches->position < matches->text->length &&
                       js_character(matches->text, matches->position, &length) >= 0x10000;
        matches->position += is_pair ? 2 : 1;
    }
    return true;
}

static struct js_object *to_regexp(js_value value, const char *flags)
{
    if (js_is_class(value, CLASS_REGEXP))
        return js_as_object(value);
    struct js_string *source = value == JS_UNDEFINED ? js.names.empty : js_to_string(value);
    return js_as_object(js_regexp_new(js_string_whole(source), js_word_atom(flags)));
}

JS_FUNCTION(string_match)
{
    struct js_string *text = self_string(self);
    struct js_object *regexp = to_regexp(arguments[0], "");
    js_value value = js_from_string(text);
    if (!js_regexp_has_flag(regexp->program, 'g'))
        return regexp_exec(js_from_object(regexp), &value, 1, 0);
    struct js_object *result = js_array_new(0);
    struct matches matches = { regexp->program, text, new_groups(regexp->program), 0 };
    while (next_match(&matches))
        js_array_push(result, group(text, matches.groups, 0));
    free_groups(regexp->program, matches.groups);
    set_last_index(regexp, 0);
    return result->length > 0 ? js_from_object(result) : JS_NULL;
}

JS_FUNCTION(string_match_all)
{
    struct js_string *text = self_string(self);
    struct js_object *regexp = to_regexp(arguments[0], "g");
    if (!js_regexp_has_flag(regexp->program, 'g'))
        js_throw(JS_TYPE_ERROR, "the regular expression for matchAll() needs the flag g");
    js_value copy = js_regexp_new(regexp->source, flags_of(regexp));
    js_value pair[2] = { copy, js_from_string(text) };
    return js_from_object(js_new_iterator(js_from_object(js_array_from(pair, 2)),
                                          ITERATE_MATCHES, YIELD_VALUES));
}

bool js_match_next(struct js_object *iterator, js_value *value)
{
    const struct js_object *pair = js_as_object(iterator->iterated);
    const struct js_program *program = js_as_object(pair->items[0])->program;
    struct matches matches = { program, js_as_string(pair->items[1]), new_groups(program),
                               iterator->position };
    bool is_found = next_match(&matches);
    if (is_found)
        *value = make_match(program, matches.text, matches.groups);
    iterator->position = (uint32_t)matches.position;
    free_groups(program, matches.groups);
    return is_found;
}

JS_FUNCTION(string_search)
{
    struct js_string *text = self_string(self);
    const struct js_object *regexp = to_regexp(arguments[0], "");
    int *groups = new_groups(regexp->program);
    bool is_found = js_regexp_match(regexp->program, text, 0, groups);
    js_value result = js_number(is_found ? groups[0] : -1);
    free_groups(regexp->program, groups);
    return result;
}

/* --- Replacing -------------------------------------------------------------------------------- */

struct replacing {
    struct js_string *text;
    js_value with;               /* a text or a function */
    const struct js_program *program; /* or NULL if a text is replaced */
    int *groups;
    int start, end;
    struct js_builder builder;
};

/* What is put there can refer to the match with $1 and so on. */
static void put_pattern(struct replacing *replacing)
{
    const struct js_program *program = replacing->program;
    struct js_string *pattern = js_as_string(replacing->with), *text = replacing->text;
    struct js_builder *builder = &replacing->builder;
    int group_count = program ? js_regexp_groups(program) : 1;
    for (size_t i = 0; i < pattern->length; i++) {
        uint16_t unit = js_unit(pattern, i);
        uint16_t next = unit == '$' && i + 1 < pattern->length ? js_unit(pattern, i + 1) : 0;
        if (next == '$') {
            js_put_unit(builder, '$');
            i++;
        } else if (next == '&') {
            js_put_part(builder, text, (size_t)replacing->start,
                        (size_t)(replacing->end - replacing->start));
            i++;
        } else if (next == '`') {
            js_put_part(builder, text, 0, (size_t)replacing->start);
            i++;
        } else if (next == '\'') {
            js_put_part(builder, text, (size_t)replacing->end,
                        text->length - (size_t)replacing->end);
            i++;
        } else if (next >= '0' && next <= '9') {
            int number = next - '0', length = 1;
            uint16_t second = i + 2 < pattern->length ? js_unit(pattern, i + 2) : 0;
            if (second >= '0' && second <= '9' && 10 * number + second - '0' < group_count) {
                number = 10 * number + second - '0';
                length = 2;
            }
            if (number == 0 || number >= group_count) {
                js_put_unit(builder, '$');
                continue;
            }
            js_value value = group(text, replacing->groups, number);
            if (value != JS_UNDEFINED)
                js_put_string(builder, js_string_whole(js_as_string(value)));
            i += (size_t)length;
        } else if (next == '<' && program &&
                   js_string_find(pattern, js_word_atom(">"), i) >= 0) {
            size_t end = (size_t)js_string_find(pattern, js_word_atom(">"), i);
            const struct js_string *name = js_atom_from(js_string_part(pattern, i + 2,
                                                                       end - i - 2));
            bool has_names = false;
            for (int j = 1; j < group_count; j++) {
                const struct js_string *other = js_regexp_group_name(program, j);
                has_names |= other != NULL;
                js_value value = other == name ? group(text, replacing->groups, j) : JS_UNDEFINED;
                if (value != JS_UNDEFINED)
                    js_put_string(builder, js_string_whole(js_as_string(value)));
            }
            if (has_names)
                i = end;
            else
                js_put_unit(builder, '$');
        } else {
            js_put_unit(builder, unit);
        }
    }
}

static void put_replacement(struct replacing *replacing)
{
    if (!js_is_function(replacing->with)) {
        put_pattern(replacing);
        return;
    }
    int group_count = replacing->program ? js_regexp_groups(replacing->program) : 1;
    struct js_object *arguments = js_array_new(0);
    js_array_push(arguments, part(replacing->text, (size_t)replacing->start,
                                  (size_t)replacing->end));
    for (int i = 1; i < group_count; i++)
        js_array_push(arguments, group(replacing->text, replacing->groups, i));
    js_array_push(arguments, js_number(replacing->start));
    js_array_push(arguments, js_from_string(replacing->text));
    js_value names = replacing->program ? named_groups(replacing->program, replacing->text,
                                                       replacing->groups)
                                        : JS_UNDEFINED;
    if (names != JS_UNDEFINED)
        js_array_push(arguments, names);
    js_value result = js_call(replacing->with, JS_UNDEFINED, arguments->items,
                              (int)arguments->length);
    js_put_string(&replacing->builder, js_string_whole(js_to_string(result)));
}

static js_value replace_matches(struct js_string *text, struct js_object *regexp, js_value with)
{
    const struct js_program *program = regexp->program;
    bool is_global = js_regexp_has_flag(program, 'g');
    struct replacing replacing = { .text = text, .with = with, .program = program,
                                   .groups = new_groups(program) };
    struct matches matches = { program, text, replacing.groups, 0 };
    size_t copied = 0;
    if (is_global)
        set_last_index(regexp, 0);
    while (is_global ? next_match(&matches) : find_next(regexp, text, replacing.groups)) {
        replacing.start = replacing.groups[0];
        replacing.end = replacing.groups[1];
        js_put_part(&replacing.builder, text, copied, (size_t)replacing.start - copied);
        copied = (size_t)replacing.end;
        put_replacement(&replacing);
        if (!is_global)
            break;
    }
    js_put_part(&replacing.builder, text, copied, text->length - copied);
    free_groups(program, replacing.groups);
    return js_from_string(js_builder_finish(&replacing.builder));
}

/* With `option`, all of them. */
JS_FUNCTION(string_replace)
{
    struct js_string *text = self_string(self);
    js_value with = arguments[1];
    if (!js_is_function(with))
        with = js_from_string(js_string_whole(js_to_string(with)));
    if (js_is_class(arguments[0], CLASS_REGEXP)) {
        struct js_object *regexp = js_as_object(arguments[0]);
        if (option && !js_regexp_has_flag(regexp->program, 'g'))
            js_throw(JS_TYPE_ERROR, "the regular expression for replaceAll() needs the flag g");
        return replace_matches(text, regexp, with);
    }
    struct js_string *wanted = js_string_whole(js_to_string(arguments[0]));
    struct replacing replacing = { .text = text, .with = with };
    size_t copied = 0;
    int64_t position = js_string_find(text, wanted, 0);
    while (position >= 0) {
        js_check_time();
        js_put_part(&replacing.builder, text, copied, (size_t)position - copied);
        replacing.start = (int)position;
        replacing.end = (int)(position + wanted->length);
        copied = (size_t)replacing.end;
        put_replacement(&replacing);
        size_t next = copied + (wanted->length == 0);
        position = option && next <= text->length ? js_string_find(text, wanted, next) : -1;
    }
    js_put_part(&replacing.builder, text, copied, text->length - copied);
    return js_from_string(js_builder_finish(&replacing.builder));
}

JS_FUNCTION(string_split)
{
    struct js_string *text = self_string(self);
    struct js_object *result = js_array_new(0);
    uint32_t most = arguments[1] == JS_UNDEFINED ? NO_INDEX : (uint32_t)js_to_int32(arguments[1]);
    size_t start = 0;
    if (arguments[0] == JS_UNDEFINED) {
        js_array_push(result, js_from_string(text));
    } else if (js_is_class(arguments[0], CLASS_REGEXP)) {
        const struct js_program *program = js_as_object(arguments[0])->program;
        struct matches matches = { program, text, new_groups(program), 0 };
        while (next_match(&matches) && result->length < most) {
            size_t first = (size_t)matches.groups[0], end = (size_t)matches.groups[1];
            if (first == end && (first == start || first >= text->length)) {
                if (text->length == 0)
                    start = 1; /* it fits the empty text, so nothing is left */
                continue;
            }
            js_array_push(result, part(text, start, first));
            for (int i = 1; i < js_regexp_groups(program); i++)
                js_array_push(result, group(text, matches.groups, i));
            start = end;
        }
        free_groups(program, matches.groups);
        if (start <= text->length)
            js_array_push(result, part(text, start, text->length));
    } else {
        struct js_string *between = js_string_whole(js_to_string(arguments[0]));
        if (between->length == 0) {
            for (size_t i = 0; i < text->length && result->length < most; i++)
                js_array_push(result, js_from_string(js_string_from_unit(js_unit(text, i))));
            return js_from_object(result);
        }
        int64_t position;
        while (result->length < most && (position = js_string_find(text, between, start)) >= 0) {
            js_array_push(result, part(text, start, (size_t)position));
            start = (size_t)position + between->length;
        }
        js_array_push(result, part(text, start, text->length));
    }
    if (result->length > most)
        js_array_resize(result, most);
    return js_from_object(result);
}

/* --- Addresses -------------------------------------------------------------------------------- */

static bool is_letter_or_digit(uint32_t c)
{
    return (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z');
}

static void put_byte(struct js_builder *builder, uint32_t byte)
{
    char text[8];
    snprintf(text, sizeof(text), "%%%02X", byte);
    js_put_text(builder, text);
}

enum { ENCODE_ALL, ENCODE_ADDRESS, ENCODE_OLD };

JS_FUNCTION(encode)
{
    static const char *const kept[] = { "-_.!~*'()", "-_.!~*'();/?:@&=+$,#", "@*_+-./" };
    struct js_string *text = js_string_whole(js_to_string(arguments[0]));
    struct js_builder builder = { 0 };
    for (size_t i = 0, length; i < text->length; i += length) {
        uint32_t c = js_character(text, i, &length);
        if (option == ENCODE_OLD) {
            c = js_unit(text, i);
            length = 1;
        }
        if (c < 0x80 && (is_letter_or_digit(c) || js_find_letter(kept[option], c))) {
            js_put_unit(&builder, (uint16_t)c);
        } else if (option == ENCODE_OLD && c >= 0x100) {
            char code[8];
            snprintf(code, sizeof(code), "%%u%04X", c);
            js_put_text(&builder, code);
        } else if (c < 0x80 || option == ENCODE_OLD) {
            put_byte(&builder, c);
        } else if (c >= 0xD800 && c < 0xE000) {
            js_builder_free(&builder);
            js_throw(JS_ERROR, "the text has half a character, which cannot be encoded");
        } else {
            int more = c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
            static const uint8_t starts[] = { 0, 0xC0, 0xE0, 0xF0 };
            put_byte(&builder, starts[more] | c >> (6 * more));
            while (more-- > 0)
                put_byte(&builder, 0x80 | (c >> (6 * more) & 0x3F));
        }
    }
    return js_from_string(js_builder_finish(&builder));
}

/* Read a number with base 16. Returns -1 if it is none. */
static int read_hex(const struct js_string *text, size_t at, size_t count)
{
    int value = 0;
    if (at + count > text->length)
        return -1;
    for (size_t i = at; i < at + count; i++) {
        uint32_t c = js_unit(text, i), letter = c | 32;
        if (!(c >= '0' && c <= '9') && !(letter >= 'a' && letter <= 'f'))
            return -1;
        value = 16 * value + (int)(c <= '9' ? c - '0' : letter - 'a' + 10);
    }
    return value;
}

JS_FUNCTION(decode)
{
    struct js_string *text = js_string_whole(js_to_string(arguments[0]));
    struct js_builder builder = { 0 };
    for (size_t i = 0; i < text->length; i++) {
        uint16_t unit = js_unit(text, i);
        if (unit != '%') {
            js_put_unit(&builder, unit);
            continue;
        }
        int byte = read_hex(text, i + 1, 2);
        if (option == ENCODE_OLD) {
            bool is_long = i + 1 < text->length && js_unit(text, i + 1) == 'u';
            int value = is_long ? read_hex(text, i + 2, 4) : byte;
            js_put_unit(&builder, value < 0 ? '%' : (uint16_t)value);
            i += value < 0 ? 0 : is_long ? 5 : 2;
            continue;
        }
        int more = byte < 0x80 ? 0 : byte >= 0xC2 && byte < 0xE0 ? 1
                 : byte >= 0xE0 && byte < 0xF0 ? 2 : byte >= 0xF0 && byte < 0xF5 ? 3 : -1;
        uint32_t c = more > 0 ? (uint32_t)byte & (0x3Fu >> more) : (uint32_t)byte;
        bool is_valid = byte >= 0 && more >= 0;
        for (int j = 1; j <= more && is_valid; j++) {
            size_t at = i + 3 * (size_t)j;
            int next = at < text->length && js_unit(text, at) == '%' ? read_hex(text, at + 1, 2)
                                                                    : -1;
            is_valid = next >= 0x80 && next < 0xC0;
            c = c << 6 | ((uint32_t)next & 0x3F);
        }
        if (!is_valid || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) {
            js_builder_free(&builder);
            js_throw(JS_ERROR, "the text has a %% that is not followed by a valid character");
        }
        if (option == ENCODE_ADDRESS && c < 0x80 && js_find_letter(";/?:@&=+$,#", c))
            js_put_part(&builder, text, i, 3);
        else
            js_put_character(&builder, c);
        i += 3 * (size_t)more + 2;
    }
    return js_from_string(js_builder_finish(&builder));
}

void js_add_strings(void)
{
    static const struct js_member functions[] = {
        { "fromCharCode", string_from_codes, 1 },
        { "fromCodePoint", string_from_codes, 1, 1 },
        { "raw", string_raw, 1 },
    };
    static const struct js_member members[] = {
        { "charAt", string_character, 1, CHARACTER_TEXT },
        { "charCodeAt", string_character, 1, CHARACTER_CODE },
        { "codePointAt", string_character, 1, CHARACTER_WHOLE_CODE },
        { "at", string_character, 1, CHARACTER_AT },
        { "slice", string_slice, 2 },
        { "substring", string_substring, 2 },
        { "substr", string_substr, 2 },
        { "trim", string_trim, 0, 3 },
        { "trimStart", string_trim, 0, 1 },
        { "trimLeft", string_trim, 0, 1 },
        { "trimEnd", string_trim, 0, 2 },
        { "trimRight", string_trim, 0, 2 },
        { "indexOf", string_index_of, 2 },
        { "lastIndexOf", string_last_index_of, 2 },
        { "includes", string_includes, 2 },
        { "startsWith", string_starts_with, 2 },
        { "endsWith", string_starts_with, 2, 1 },
        { "localeCompare", string_compare, 1 },
        { "toLowerCase", string_change_case, 0 },
        { "toLocaleLowerCase", string_change_case, 0 },
        { "toUpperCase", string_change_case, 0, 1 },
        { "toLocaleUpperCase", string_change_case, 0, 1 },
        { "repeat", string_repeat, 1 },
        { "padStart", string_pad, 2 },
        { "padEnd", string_pad, 2, 1 },
        { "concat", string_concat, 1 },
        { "normalize", string_same, 0 },
        { "toWellFormed", string_same, 0 },
        { "match", string_match, 1 },
        { "matchAll", string_match_all, 1 },
        { "search", string_search, 1 },
        { "replace", string_replace, 2 },
        { "replaceAll", string_replace, 2, 1 },
        { "split", string_split, 2 },
        { "toString", string_value_of, 0 },
        { "valueOf", string_value_of, 0 },
        { "@@iterator", string_iterator, 0 },
    };
    static const struct js_member regexp_members[] = {
        { "exec", regexp_exec, 1 },
        { "test", regexp_exec, 1, 1 },
        { "toString", regexp_to_string, 0 },
    };
    static const struct js_member global_functions[] = {
        { "encodeURIComponent", encode, 1, ENCODE_ALL },
        { "encodeURI", encode, 1, ENCODE_ADDRESS },
        { "escape", encode, 1, ENCODE_OLD },
        { "decodeURIComponent", decode, 1, ENCODE_ALL },
        { "decodeURI", decode, 1, ENCODE_ADDRESS },
        { "unescape", decode, 1, ENCODE_OLD },
    };
    static const struct {
        const char *name;
        js_native *function;
        char flag;
    } properties[] = {
        { "source", regexp_source, 0 }, { "flags", regexp_flags, 0 },
        { "global", regexp_flag, 'g' }, { "ignoreCase", regexp_flag, 'i' },
        { "multiline", regexp_flag, 'm' }, { "dotAll", regexp_flag, 's' },
        { "unicode", regexp_flag, 'u' }, { "sticky", regexp_flag, 'y' },
        { "hasIndices", regexp_flag, 'd' },
    };
    struct js_object *constructor = js_add_class_for("String", string_new, 1, js.string_prototype);
    JS_ADD_MEMBERS(js_from_object(constructor), functions);
    JS_ADD_MEMBERS(js_from_object(js.string_prototype), members);
    js_add_class_for("RegExp", regexp_new, 2, js.regexp_prototype);
    JS_ADD_MEMBERS(js_from_object(js.regexp_prototype), regexp_members);
    for (size_t i = 0; i < sizeof(properties) / sizeof(properties[0]); i++)
        js_put_accessor(js.regexp_prototype,
                        js_from_string(js_word_atom(properties[i].name)),
                        js_new_function(properties[i].name, properties[i].function, 0,
                                        properties[i].flag), false, PROPERTY_CONFIGURABLE);
    JS_ADD_MEMBERS(js_global(), global_functions);
}
