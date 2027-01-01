#include "engine.h"

/*
 * Array, and what goes through things. Most functions also work with other objects that have a
 * length and numbered properties, such as the lists of a page.
 */

static uint32_t length_of(struct js_object *object)
{
    if (object->class == CLASS_ARRAY)
        return object->length;
    return js_to_length(js_get_atom(js_from_object(object), js.names.length));
}

static js_value get_item(struct js_object *object, uint32_t index)
{
    if (object->class == CLASS_ARRAY && index < object->length && index < object->item_room &&
        object->items[index] != JS_EMPTY)
        return object->items[index];
    return js_get_from(object, js_number(index), js_from_object(object));
}

/* Some functions leave out items that are not there at all. */
static bool has_item(struct js_object *object, uint32_t index)
{
    if (object->class == CLASS_ARRAY && index < object->length && index < object->item_room &&
        object->items[index] != JS_EMPTY)
        return true;
    return js_has(object, js_number(index));
}

static void set_item(struct js_object *object, uint32_t index, js_value value)
{
    js_set_property(js_from_object(object), js_number(index), value, true);
}

static void remove_item(struct js_object *object, uint32_t index)
{
    if (!js_delete(object, js_number(index)))
        js_throw(JS_TYPE_ERROR, "the array cannot be changed");
}

static void set_length(struct js_object *object, uint32_t length)
{
    js_set_property(js_from_object(object), js_from_string(js.names.length), js_number(length),
                    true);
}

static void need_function(js_value value)
{
    if (!js_is_function(value))
        js_throw(JS_TYPE_ERROR, "this needs a function");
}

/* --- Making arrays --------------------------------------------------------------------- */

JS_FUNCTION(array_new)
{
    struct js_object *array = js_make(CLASS_ARRAY, js.array_prototype);
    if (count == 1 && js_is_number(arguments[0])) {
        double length = js_as_number(arguments[0]);
        if (length != (uint32_t)length)
            js_throw(JS_RANGE_ERROR, "the length of the array is not valid");
        array->length = (uint32_t)length;
        return js_from_object(array);
    }
    for (int i = 0; i < count; i++)
        js_array_push(array, arguments[i]);
    return js_from_object(array);
}

JS_FUNCTION(array_of)
{
    return js_from_object(js_array_from(arguments, (uint32_t)count));
}

JS_FUNCTION(array_is_array)
{
    return js_boolean(js_is_array(arguments[0]));
}

JS_FUNCTION(array_from)
{
    struct js_object *result = js_array_new(0);
    bool has_function = arguments[1] != JS_UNDEFINED;
    if (has_function)
        need_function(arguments[1]);
    js_value method = js_get_property(arguments[0], js_from_symbol(js.iterator));
    if (!js_is_nothing(method)) {
        js_value state[3], item;
        js_start_iteration(arguments[0], state);
        while (js_next_iteration(state, &item)) {
            js_value values[2] = { item, js_number(result->length) };
            js_check_time();
            js_array_push(result, has_function ? js_call(arguments[1], arguments[2], values, 2)
                                               : item);
        }
        return js_from_object(result);
    }
    struct js_object *from = js_to_object(arguments[0]);
    uint32_t length = length_of(from);
    for (uint32_t i = 0; i < length; i++) {
        js_value values[2] = { get_item(from, i), js_number(i) };
        js_check_time();
        js_array_push(result, has_function ? js_call(arguments[1], arguments[2], values, 2)
                                           : values[0]);
    }
    return js_from_object(result);
}

js_value js_list_of(js_value value)
{
    js_value values[3] = { value, JS_UNDEFINED, JS_UNDEFINED };
    return array_from(JS_UNDEFINED, values, 1, 0);
}

/* --- Changing arrays ------------------------------------------------------------------------ */

JS_FUNCTION(array_push)
{
    struct js_object *object = js_to_object(self);
    uint32_t length = length_of(object);
    bool is_simple = object->class == CLASS_ARRAY && !object->is_closed;
    for (int i = 0; i < count; i++) {
        if (is_simple)
            js_array_push(object, arguments[i]);
        else
            set_item(object, length + (uint32_t)i, arguments[i]);
    }
    if (!is_simple)
        set_length(object, length + (uint32_t)count);
    return js_number(length + (double)count);
}

JS_FUNCTION(array_pop)
{
    struct js_object *object = js_to_object(self);
    uint32_t length = length_of(object);
    if (length == 0) {
        set_length(object, 0);
        return JS_UNDEFINED;
    }
    js_value value = get_item(object, length - 1);
    if (object->class == CLASS_ARRAY && !object->is_closed) {
        js_array_resize(object, length - 1);
        return value;
    }
    remove_item(object, length - 1);
    set_length(object, length - 1);
    return value;
}

/* Put `added` items in the place of `removed` ones. The array can be shorter than it was when the
 * caller has found out where that is, as scripts may have run since then. */
static void replace_items(struct js_object *object, uint32_t start, uint32_t removed,
                          const js_value items[], uint32_t added)
{
    uint32_t length = length_of(object);
    start = start < length ? start : length;
    removed = removed < length - start ? removed : length - start;
    uint32_t left = length - start - removed;
    if ((double)length + added - removed > NO_INDEX - 1.0)
        js_throw(JS_RANGE_ERROR, "the array is too large");
    if (object->class == CLASS_ARRAY && !object->is_closed && length <= object->item_room) {
        for (uint32_t i = removed; i < added; i++) /* this gets the room */
            js_array_push(object, JS_EMPTY);
        memmove(object->items + start + added, object->items + start + removed,
                left * sizeof(js_value));
        if (added > 0)
            memcpy(object->items + start, items, added * sizeof(js_value));
        js_array_resize(object, length - removed + added);
        return;
    }
    for (uint32_t i = 0; i < left && added != removed; i++) {
        uint32_t offset = added < removed ? i : left - 1 - i;
        uint32_t from = start + removed + offset, to = start + added + offset;
        js_check_time();
        if (has_item(object, from))
            set_item(object, to, get_item(object, from));
        else
            remove_item(object, to);
    }
    for (uint32_t i = length; i > length - removed + added; i--)
        remove_item(object, i - 1);
    for (uint32_t i = 0; i < added; i++)
        set_item(object, start + i, items[i]);
    set_length(object, length - removed + added);
}

JS_FUNCTION(array_shift)
{
    struct js_object *object = js_to_object(self);
    if (length_of(object) == 0) {
        set_length(object, 0);
        return JS_UNDEFINED;
    }
    js_value value = get_item(object, 0);
    replace_items(object, 0, 1, NULL, 0);
    return value;
}

JS_FUNCTION(array_unshift)
{
    struct js_object *object = js_to_object(self);
    replace_items(object, 0, 0, arguments, (uint32_t)count);
    return js_number(length_of(object));
}

/* A copy of a part. What is not there stays away. */
static struct js_object *copy_part(struct js_object *object, uint32_t start, uint32_t end)
{
    struct js_object *result = js_array_new(0);
    for (uint32_t i = start; i < end; i++) {
        js_check_time();
        js_array_push(result, has_item(object, i) ? get_item(object, i) : JS_EMPTY);
    }
    return result;
}

/* With `option`, the array stays as it is and a changed copy is the result. */
JS_FUNCTION(array_splice)
{
    struct js_object *object = js_to_object(self);
    uint32_t length = length_of(object);
    uint32_t start = js_to_position(arguments[0], length, 0), removed = 0;
    if (count == 1) {
        removed = length - start;
    } else if (count > 1) {
        double wanted = js_to_integer(arguments[1]);
        removed = wanted <= 0 ? 0 : wanted > length - start ? length - start : (uint32_t)wanted;
    }
    struct js_object *result = option ? copy_part(object, 0, length)
                                      : copy_part(object, start, start + removed);
    replace_items(option ? result : object, start, removed, arguments + 2,
                  count > 2 ? (uint32_t)count - 2 : 0);
    return js_from_object(result);
}

JS_FUNCTION(array_reverse)
{
    struct js_object *object = js_to_object(self);
    uint32_t length = length_of(object);
    if (option)
        object = copy_part(object, 0, length);
    for (uint32_t i = 0; i < length / 2; i++) {
        uint32_t other = length - 1 - i;
        js_value a = has_item(object, i) ? get_item(object, i) : JS_EMPTY;
        js_value b = has_item(object, other) ? get_item(object, other) : JS_EMPTY;
        js_check_time();
        if (b != JS_EMPTY)
            set_item(object, i, b);
        else
            remove_item(object, i);
        if (a != JS_EMPTY)
            set_item(object, other, a);
        else
            remove_item(object, other);
    }
    return js_from_object(object);
}

JS_FUNCTION(array_fill)
{
    struct js_object *object = js_to_object(self);
    uint32_t length = length_of(object);
    uint32_t start = js_to_position(arguments[1], length, 0);
    uint32_t end = js_to_position(arguments[2], length, length);
    for (uint32_t i = start; i < end; i++) {
        js_check_time();
        set_item(object, i, arguments[0]);
    }
    return js_from_object(object);
}

JS_FUNCTION(array_copy_within)
{
    struct js_object *object = js_to_object(self);
    uint32_t length = length_of(object);
    uint32_t to = js_to_position(arguments[0], length, 0);
    uint32_t start = js_to_position(arguments[1], length, 0);
    uint32_t end = js_to_position(arguments[2], length, length);
    const struct js_object *part = copy_part(object, start, end > start ? end : start);
    for (uint32_t i = 0; i < part->length && to + i < length; i++) {
        if (part->items[i] != JS_EMPTY)
            set_item(object, to + i, part->items[i]);
        else
            remove_item(object, to + i);
    }
    return js_from_object(object);
}

/* --- Sorting ---------------------------------------------------------------------------------- */

/* `function` is JS_EMPTY for numbers that are sorted as such. */
static bool is_after(js_value a, js_value b, js_value function)
{
    js_check_time();
    if (function == JS_EMPTY)
        return js_as_number(a) > js_as_number(b) || (js_as_number(a) != js_as_number(a) &&
                                                     js_as_number(b) == js_as_number(b));
    if (function == JS_UNDEFINED) {
        struct js_string *first = js_to_string(a);
        return js_string_compare(first, js_to_string(b)) > 0;
    }
    js_value values[2] = { a, b };
    return js_to_number(js_call(function, JS_UNDEFINED, values, 2)) > 0;
}

/* Sort by merging parts that are in order already. Both are arrays so that the values are not lost
 * while functions run. */
static struct js_object *sort(struct js_object *from, struct js_object *to, js_value function)
{
    uint32_t length = from->length;
    for (uint32_t size = 1; size < length; size *= 2) {
        for (uint32_t start = 0; start < length; start += 2 * size) {
            uint32_t middle = length - start > size ? start + size : length;
            uint32_t end = length - middle > size ? middle + size : length;
            uint32_t a = start, b = middle;
            for (uint32_t i = start; i < end; i++) {
                bool takes_second = a == middle ||
                                    (b < end && is_after(from->items[a], from->items[b],
                                                         function));
                to->items[i] = from->items[takes_second ? b++ : a++];
            }
        }
        struct js_object *other = from;
        from = to;
        to = other;
    }
    return from;
}

JS_FUNCTION(array_sort)
{
    struct js_object *object = js_to_object(self), *values = js_array_new(0);
    uint32_t length = length_of(object), undefined_count = 0;
    js_value function = arguments[0];
    if (function != JS_UNDEFINED)
        need_function(function);
    else if (object->class == CLASS_VIEW)
        function = JS_EMPTY;
    for (uint32_t i = 0; i < length; i++) {
        js_check_time();
        if (!has_item(object, i))
            continue;
        js_value value = get_item(object, i);
        if (value == JS_UNDEFINED)
            undefined_count++;
        else
            js_array_push(values, value);
    }
    values = sort(values, js_array_from(values->items, values->length), function);
    for (uint32_t i = 0; i < undefined_count; i++)
        js_array_push(values, JS_UNDEFINED);
    if (option) {
        while (values->length < length)
            js_array_push(values, JS_UNDEFINED);
        return js_from_object(values);
    }
    for (uint32_t i = 0; i < length; i++) {
        if (i < values->length)
            set_item(object, i, values->items[i]);
        else
            remove_item(object, i);
    }
    return js_from_object(object);
}

/* --- Looking at arrays ------------------------------------------------------------------------ */

JS_FUNCTION(array_slice)
{
    struct js_object *object = js_to_object(self);
    uint32_t length = length_of(object);
    uint32_t start = js_to_position(arguments[0], length, 0);
    uint32_t end = js_to_position(arguments[1], length, length);
    return js_from_object(copy_part(object, start, end));
}

JS_FUNCTION(array_concat)
{
    struct js_object *result = js_array_new(0);
    for (int i = -1; i < count; i++) {
        js_value value = i < 0 ? js_from_object(js_to_object(self)) : arguments[i];
        if (!js_is_array(value)) {
            js_array_push(result, value);
            continue;
        }
        struct js_object *array = js_as_object(value);
        uint32_t length = length_of(array);
        for (uint32_t j = 0; j < length; j++) {
            js_check_time();
            js_array_push(result, has_item(array, j) ? get_item(array, j) : JS_EMPTY);
        }
    }
    return js_from_object(result);
}

/* Arrays that are being made into a text, in case one is in itself. */
static struct joined {
    const struct joined *outer;
    const struct js_object *object;
} *joined_now;

struct joining {
    struct joined part;
    struct js_builder builder;
    struct js_string *between;
    bool is_local;
};

static void join(void *context)
{
    struct joining *joining = context;
    struct js_object *object = (struct js_object *)joining->part.object;
    uint32_t length = length_of(object);
    for (uint32_t i = 0; i < length; i++) {
        js_check_time();
        if (i > 0)
            js_put_string(&joining->builder, joining->between);
        js_value value = get_item(object, i);
        if (js_is_nothing(value))
            continue;
        if (joining->is_local)
            value = js_call_method(value, "toLocaleString", NULL, 0);
        js_put_string(&joining->builder, js_string_whole(js_to_string(value)));
    }
}

static js_value join_items(struct js_object *object, struct js_string *between, bool is_local)
{
    js_check_stack();
    for (const struct joined *other = joined_now; other; other = other->outer) {
        if (other->object == object)
            return js_from_string(js.names.empty);
    }
    struct joining joining = { .part = { joined_now, object },
                               .between = js_string_whole(between), .is_local = is_local };
    js_value error;
    joined_now = &joining.part;
    bool is_fine = js_attempt(join, &joining, &error);
    joined_now = (struct joined *)joining.part.outer;
    if (!is_fine) {
        js_builder_free(&joining.builder);
        js_throw_value(error);
    }
    return js_from_string(js_builder_finish(&joining.builder));
}

JS_FUNCTION(array_join)
{
    struct js_object *object = js_to_object(self);
    return join_items(object, arguments[0] == JS_UNDEFINED ? js_word_atom(",")
                                                           : js_to_string(arguments[0]), false);
}

JS_FUNCTION(array_to_string)
{
    return join_items(js_to_object(self), js_word_atom(","), option);
}

enum { FIND_INDEX, FIND_LAST_INDEX, FIND_INCLUDED };

JS_FUNCTION(array_index_of)
{
    struct js_object *object = js_to_object(self);
    uint32_t length = length_of(object);
    if (option == FIND_LAST_INDEX) {
        uint32_t end = length;
        if (count > 1) {
            double last = js_to_integer(arguments[1]);
            last = last < 0 ? last + length + 1 : last + 1;
            end = last <= 0 ? 0 : last < length ? (uint32_t)last : length;
        }
        while (end-- > 0) {
            js_check_time();
            if (has_item(object, end) && js_is_same(get_item(object, end), arguments[0]))
                return js_number(end);
        }
        return js_number(-1);
    }
    for (uint32_t i = js_to_position(arguments[1], length, 0); i < length; i++) {
        js_check_time();
        if (option == FIND_INCLUDED && js_is_identical(get_item(object, i), arguments[0], false))
            return JS_TRUE;
        if (option == FIND_INDEX && has_item(object, i) &&
            js_is_same(get_item(object, i), arguments[0]))
            return js_number(i);
    }
    return option == FIND_INCLUDED ? JS_FALSE : js_number(-1);
}

JS_FUNCTION(array_at)
{
    struct js_object *object = js_to_object(self);
    double length = length_of(object), index = js_to_integer(arguments[0]);
    index += index < 0 ? length : 0;
    return index >= 0 && index < length ? get_item(object, (uint32_t)index) : JS_UNDEFINED;
}

JS_FUNCTION(array_with)
{
    struct js_object *object = js_to_object(self);
    uint32_t length = length_of(object);
    double index = js_to_integer(arguments[0]);
    index += index < 0 ? length : 0;
    if (index < 0 || index >= length)
        js_throw(JS_RANGE_ERROR, "the array has no such index");
    struct js_object *result = copy_part(object, 0, length);
    set_item(result, (uint32_t)index, arguments[1]);
    return js_from_object(result);
}

/* --- Calling a function for each item --------------------------------------------------------- */

enum { EACH, EACH_MAP, EACH_FILTER, EACH_SOME, EACH_EVERY };

JS_FUNCTION(array_each)
{
    struct js_object *object = js_to_object(self);
    uint32_t length = length_of(object);
    need_function(arguments[0]);
    struct js_object *result = option == EACH_MAP || option == EACH_FILTER ? js_array_new(0)
                                                                           : NULL;
    for (uint32_t i = 0; i < length; i++) {
        js_check_time();
        if (!has_item(object, i)) {
            if (option == EACH_MAP)
                js_array_push(result, JS_EMPTY);
            continue;
        }
        js_value values[3] = { get_item(object, i), js_number(i), js_from_object(object) };
        js_value answer = js_call(arguments[0], arguments[1], values, 3);
        if (option == EACH_MAP)
            js_array_push(result, answer);
        else if (option != EACH && js_to_boolean(answer) == (option != EACH_EVERY)) {
            if (option != EACH_FILTER)
                return js_boolean(option == EACH_SOME);
            js_array_push(result, values[0]);
        }
    }
    return result ? js_from_object(result)
                  : option == EACH ? JS_UNDEFINED : js_boolean(option == EACH_EVERY);
}

#define FIND_BACKWARDS 1
#define FIND_POSITION  2

JS_FUNCTION(array_find)
{
    struct js_object *object = js_to_object(self);
    uint32_t length = length_of(object);
    need_function(arguments[0]);
    for (uint32_t i = 0; i < length; i++) {
        uint32_t index = option & FIND_BACKWARDS ? length - 1 - i : i;
        js_value values[3] = { get_item(object, index), js_number(index), js_from_object(object) };
        js_check_time();
        if (js_to_boolean(js_call(arguments[0], arguments[1], values, 3)))
            return option & FIND_POSITION ? values[1] : values[0];
    }
    return option & FIND_POSITION ? js_number(-1) : JS_UNDEFINED;
}

JS_FUNCTION(array_reduce)
{
    struct js_object *object = js_to_object(self);
    uint32_t length = length_of(object);
    need_function(arguments[0]);
    js_value result = count > 1 ? arguments[1] : JS_EMPTY;
    for (uint32_t i = 0; i < length; i++) {
        uint32_t index = option ? length - 1 - i : i;
        js_check_time();
        if (!has_item(object, index))
            continue;
        if (result == JS_EMPTY) {
            result = get_item(object, index);
            continue;
        }
        js_value values[4] = { result, get_item(object, index), js_number(index),
                               js_from_object(object) };
        result = js_call(arguments[0], JS_UNDEFINED, values, 4);
    }
    if (result == JS_EMPTY)
        js_throw(JS_TYPE_ERROR, "the array is empty and there is no first value");
    return result;
}

static void flatten(struct js_object *result, struct js_object *array, double depth)
{
    js_check_stack();
    uint32_t length = length_of(array);
    for (uint32_t i = 0; i < length; i++) {
        js_check_time();
        if (!has_item(array, i))
            continue;
        js_value value = get_item(array, i);
        if (depth >= 1 && js_is_array(value))
            flatten(result, js_as_object(value), depth - 1);
        else
            js_array_push(result, value);
    }
}

JS_FUNCTION(array_flat)
{
    struct js_object *result = js_array_new(0);
    flatten(result, js_to_object(self), arguments[0] == JS_UNDEFINED ? 1
                                                                     : js_to_integer(arguments[0]));
    return js_from_object(result);
}

JS_FUNCTION(array_flat_map)
{
    struct js_object *result = js_array_new(0);
    flatten(result, js_as_object(array_each(self, arguments, count, EACH_MAP)), 1);
    return js_from_object(result);
}

/* --- Iterators -------------------------------------------------------------------------------- */

struct js_object *js_new_iterator(js_value iterated, int iterator, int yields)
{
    struct js_object *object = js_object_new(CLASS_ITERATOR, js.array_iterator_prototype);
    object->iterated = iterated;
    object->iterator = (uint8_t)iterator;
    object->yields = (uint8_t)yields;
    return object;
}

bool js_array_is_simple(js_value value)
{
    if (!js_is_class(value, CLASS_ARRAY) || js_as_object(value)->prototype != js.array_prototype ||
        js_as_object(value)->count > 0)
        return false;
    const struct js_property *values = js_find(js.array_prototype, js.iterator);
    const struct js_property *next = js_find(js.array_iterator_prototype, js.names.next);
    return values && values->value == js.array_values && next && next->value == js.iterator_next;
}

static bool next_item(struct js_object *iterator, js_value *value)
{
    struct js_object *object = js_as_object(iterator->iterated);
    uint32_t index = iterator->position;
    if (index >= length_of(object))
        return false;
    iterator->position++;
    js_value item = iterator->yields == YIELD_KEYS ? JS_UNDEFINED : get_item(object, index);
    js_value pair[2] = { js_number(index), item };
    *value = iterator->yields == YIELD_KEYS ? pair[0]
           : iterator->yields == YIELD_VALUES ? item : js_from_object(js_array_from(pair, 2));
    return true;
}

static bool next_character(struct js_object *iterator, js_value *value)
{
    struct js_string *string = js_string_whole(js_as_string(iterator->iterated));
    size_t length;
    if (iterator->position >= string->length)
        return false;
    js_character(string, iterator->position, &length);
    *value = length == 1 ? js_from_string(js_string_from_unit(js_unit(string,
                                                                      iterator->position)))
                         : js_from_string(js_string_part(string, iterator->position, length));
    iterator->position += (uint32_t)length;
    return true;
}

bool js_iterator_next(struct js_object *iterator, js_value *value)
{
    *value = JS_UNDEFINED;
    if (iterator->iterated == JS_UNDEFINED)
        return false;
    bool has_more = iterator->iterator == ITERATE_ARRAY ? next_item(iterator, value)
                  : iterator->iterator == ITERATE_STRING ? next_character(iterator, value)
                  : iterator->iterator == ITERATE_COLLECTION ? js_collection_next(iterator, value)
                                                             : js_match_next(iterator, value);
    if (!has_more)
        iterator->iterated = JS_UNDEFINED;
    return has_more;
}

JS_FUNCTION(iterator_next)
{
    js_value value;
    if (!js_is_class(self, CLASS_ITERATOR))
        js_throw(JS_TYPE_ERROR, "this is no iterator");
    bool has_more = js_iterator_next(js_as_object(self), &value);
    return js_iterator_result(value, !has_more);
}

JS_FUNCTION(iterator_self)
{
    return self;
}

JS_FUNCTION(array_iterator)
{
    return js_from_object(js_new_iterator(js_from_object(js_to_object(self)), ITERATE_ARRAY,
                                          option));
}

void js_add_arrays(void)
{
    static const struct js_member functions[] = {
        { "from", array_from, 3 },
        { "of", array_of, 0 },
        { "isArray", array_is_array, 1 },
    };
    static const struct js_member members[] = {
        { "push", array_push, 1 },
        { "pop", array_pop, 0 },
        { "shift", array_shift, 0 },
        { "unshift", array_unshift, 1 },
        { "splice", array_splice, 2 },
        { "toSpliced", array_splice, 2, 1 },
        { "reverse", array_reverse, 0 },
        { "toReversed", array_reverse, 0, 1 },
        { "sort", array_sort, 1 },
        { "toSorted", array_sort, 1, 1 },
        { "fill", array_fill, 3 },
        { "copyWithin", array_copy_within, 3 },
        { "slice", array_slice, 2 },
        { "concat", array_concat, 1 },
        { "join", array_join, 1 },
        { "toString", array_to_string, 0 },
        { "toLocaleString", array_to_string, 0, 1 },
        { "indexOf", array_index_of, 2, FIND_INDEX },
        { "lastIndexOf", array_index_of, 2, FIND_LAST_INDEX },
        { "includes", array_index_of, 2, FIND_INCLUDED },
        { "at", array_at, 1 },
        { "with", array_with, 2 },
        { "forEach", array_each, 2, EACH },
        { "map", array_each, 2, EACH_MAP },
        { "filter", array_each, 2, EACH_FILTER },
        { "some", array_each, 2, EACH_SOME },
        { "every", array_each, 2, EACH_EVERY },
        { "find", array_find, 2 },
        { "findIndex", array_find, 2, FIND_POSITION },
        { "findLast", array_find, 2, FIND_BACKWARDS },
        { "findLastIndex", array_find, 2, FIND_BACKWARDS | FIND_POSITION },
        { "reduce", array_reduce, 2 },
        { "reduceRight", array_reduce, 2, 1 },
        { "flat", array_flat, 1 },
        { "flatMap", array_flat_map, 2 },
        { "keys", array_iterator, 0, YIELD_KEYS },
        { "values", array_iterator, 0, YIELD_VALUES },
        { "entries", array_iterator, 0, YIELD_BOTH },
    };
    joined_now = NULL;
    struct js_object *constructor = js_add_class_for("Array", array_new, 1, js.array_prototype);
    JS_ADD_MEMBERS(js_from_object(constructor), functions);
    JS_ADD_MEMBERS(js_from_object(js.array_prototype), members);
    js.array_values = js_get(js_from_object(js.array_prototype), "values");
    js_put(js.array_prototype, js_from_symbol(js.iterator), js.array_values, PROPERTY_HIDDEN);

    js.iterator_next = js_new_function("next", iterator_next, 0, 0);
    js_put(js.array_iterator_prototype, js_from_string(js.names.next), js.iterator_next,
           PROPERTY_HIDDEN);
    js_put(js.array_iterator_prototype, js_from_symbol(js.to_string_tag), js_word("Iterator"),
           PROPERTY_CONFIGURABLE);
    js_put(js.iterator_prototype, js_from_symbol(js.iterator),
           js_new_function("[Symbol.iterator]", iterator_self, 0, 0), PROPERTY_HIDDEN);
}
