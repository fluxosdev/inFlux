#include "engine.h"

/*
 * ArrayBuffer, which is just bytes, and what looks at them: the arrays that have numbers of one
 * kind (Uint8Array and so on), here called views, and DataView. The bytes never move or go away as
 * long as there is a view of them.
 */

#define MAX_BYTES (1u << 26)

static const struct view_kind {
    const char *name;
    uint32_t size; /* of a number, in bytes */
} kinds[VIEW_KINDS] = {
    [VIEW_INT8] = { "Int8Array", 1 },       [VIEW_UINT8] = { "Uint8Array", 1 },
    [VIEW_CLAMPED] = { "Uint8ClampedArray", 1 },
    [VIEW_INT16] = { "Int16Array", 2 },     [VIEW_UINT16] = { "Uint16Array", 2 },
    [VIEW_INT32] = { "Int32Array", 4 },     [VIEW_UINT32] = { "Uint32Array", 4 },
    [VIEW_FLOAT32] = { "Float32Array", 4 }, [VIEW_FLOAT64] = { "Float64Array", 8 },
};

/* --- Numbers as bytes -------------------------------------------------------------- */

static double read_number(const uint8_t *at, enum js_view_kind kind)
{
    union {
        uint16_t half;
        uint32_t whole;
        float small;
        double large;
    } bits = { 0 };
    memcpy(&bits, at, kinds[kind].size);
    switch (kind) {
    case VIEW_INT8:
        return (int8_t)*at;
    case VIEW_INT16:
        return (int16_t)bits.half;
    case VIEW_UINT16:
        return bits.half;
    case VIEW_INT32:
        return (int32_t)bits.whole;
    case VIEW_UINT32:
        return bits.whole;
    case VIEW_FLOAT32:
        return (double)bits.small;
    case VIEW_FLOAT64:
        return bits.large;
    default:
        return *at;
    }
}

/* From 0 to 255, where a half goes to the even number. */
static uint8_t clamp(double number)
{
    if (!(number > 0))
        return 0;
    if (number >= 255)
        return 255;
    int whole = (int)number;
    double rest = number - whole;
    return (uint8_t)(whole + (rest > 0.5 || (rest == 0.5 && whole % 2 == 1)));
}

static void write_number(uint8_t *at, enum js_view_kind kind, js_value value)
{
    double number = js_as_number(value);
    float small = (float)number;
    uint32_t whole = kind < VIEW_FLOAT32 ? (uint32_t)js_to_int32(value) : 0;
    if (kind == VIEW_CLAMPED)
        *at = clamp(number);
    else if (kind == VIEW_FLOAT64)
        memcpy(at, &number, sizeof(number));
    else if (kind == VIEW_FLOAT32)
        memcpy(at, &small, sizeof(small));
    else
        memcpy(at, &whole, kinds[kind].size); /* the lowest bytes are the first */
}

static uint8_t *place_of(const struct js_object *view, uint32_t index)
{
    return view->buffer->bytes + view->offset + (size_t)index * kinds[view->view].size;
}

js_value js_view_get(const struct js_object *view, uint32_t index)
{
    double number = read_number(place_of(view, index), (enum js_view_kind)view->view);
    return js_number(number);
}

/* What is after the end is left out. */
void js_view_set(struct js_object *view, uint32_t index, js_value value)
{
    if (!js_is_number(value))
        value = js_number(js_to_number(value));
    if (index < view->view_length)
        write_number(place_of(view, index), (enum js_view_kind)view->view, value);
}

/* --- Making them -------------------------------------------------------------------------- */

/* A length or offset that a script gives. */
static uint32_t need_size(js_value value, const char *what)
{
    double size = js_to_integer(value);
    if (size < 0 || size > MAX_BYTES)
        js_throw(JS_RANGE_ERROR, "the %s is not valid", what);
    return (uint32_t)size;
}

static void get_bytes(struct js_object *buffer, uint32_t count)
{
    if (count == 0)
        return;
    buffer->bytes = js_memory_get(count);
    buffer->byte_count = count;
    memset(buffer->bytes, 0, count);
}

js_value js_buffer(const void *bytes, size_t length)
{
    if (length > MAX_BYTES)
        js_throw(JS_RANGE_ERROR, "the buffer is too large");
    struct js_object *buffer = js_object_new(CLASS_BUFFER, js.buffer_prototype);
    get_bytes(buffer, (uint32_t)length);
    if (length)
        memcpy(buffer->bytes, bytes, length);
    return js_from_object(buffer);
}

const void *js_buffer_bytes(js_value value, size_t *length)
{
    if (!js_is_class(value, CLASS_BUFFER))
        return NULL;
    const struct js_object *buffer = js_as_object(value);
    *length = buffer->byte_count;
    return *length ? (const void *)buffer->bytes : "";
}

/* A view with a buffer of its own. */
static void get_numbers(struct js_object *view, uint32_t length)
{
    uint32_t size = kinds[view->view].size;
    if (length > MAX_BYTES / size)
        js_throw(JS_RANGE_ERROR, "the array is too large");
    struct js_object *buffer = js_object_new(CLASS_BUFFER, js.buffer_prototype);
    view->buffer = buffer;
    get_bytes(buffer, length * size);
    view->view_length = length;
}

static struct js_object *new_view(int kind, uint32_t length)
{
    struct js_object *view = js_object_new(CLASS_VIEW, js.view_prototypes[kind]);
    view->view = (uint8_t)kind;
    get_numbers(view, length);
    return view;
}

static void copy_items(struct js_object *view, uint32_t start, js_value from, uint32_t count)
{
    const struct js_object *other = js_as_object(from);
    if (other->class == CLASS_VIEW && other->view == view->view) {
        if (count > 0)
            memmove(place_of(view, start), place_of(other, 0),
                    (size_t)count * kinds[view->view].size);
        return;
    }
    for (uint32_t i = 0; i < count; i++) {
        js_check_time();
        js_view_set(view, start + i, js_get_property(from, js_number(i)));
    }
}

static uint32_t length_of(js_value value)
{
    return js_to_length(js_get_atom(value, js.names.length));
}

static js_value view_of(int kind, js_value items)
{
    uint32_t length = length_of(items);
    struct js_object *view = new_view(kind, length);
    copy_items(view, 0, items, length);
    return js_from_object(view);
}

/* A part of a buffer: with the offset and length that a script gives, as multiples of `size`. */
static void look_at(struct js_object *view, struct js_object *buffer, const js_value arguments[],
                    uint32_t size)
{
    uint32_t offset = need_size(arguments[0], "offset");
    if (offset % size != 0 || offset > buffer->byte_count)
        js_throw(JS_RANGE_ERROR, "the offset is not valid");
    uint32_t left = buffer->byte_count - offset, length = left / size;
    if (arguments[1] != JS_UNDEFINED)
        length = need_size(arguments[1], "length");
    else if (left % size != 0)
        js_throw(JS_RANGE_ERROR, "the length of the buffer is not a multiple of %u", size);
    if (length > left / size)
        js_throw(JS_RANGE_ERROR, "the buffer is too short");
    view->buffer = buffer;
    view->offset = offset;
    view->view_length = length;
}

static void need_new(void)
{
    if (js.new_target == JS_UNDEFINED)
        js_throw(JS_TYPE_ERROR, "this has to be made with new");
}

/* `option` is the kind. */
JS_FUNCTION(view_new)
{
    need_new();
    struct js_object *view = js_make(CLASS_VIEW, js.view_prototypes[option]);
    view->view = (uint8_t)option;
    if (!js_is(arguments[0], JS_OBJECT)) {
        get_numbers(view, need_size(arguments[0], "length"));
    } else if (js_is_class(arguments[0], CLASS_BUFFER)) {
        look_at(view, js_as_object(arguments[0]), arguments + 1, kinds[option].size);
    } else {
        js_value items = js_is_class(arguments[0], CLASS_VIEW) ? arguments[0]
                                                               : js_list_of(arguments[0]);
        uint32_t length = length_of(items);
        get_numbers(view, length);
        copy_items(view, 0, items, length);
    }
    return js_from_object(view);
}

/* For from() and of(), where `self` is one of the classes. */
static js_value make_from(js_value self, js_value items)
{
    return js_construct(self, &items, 1, self);
}

JS_FUNCTION(view_from)
{
    js_value array = js_get(js_global(), "Array");
    return make_from(self, js_call_method(array, "from", arguments, 3));
}

JS_FUNCTION(view_of_values)
{
    return make_from(self, js_from_object(js_array_from(arguments, (uint32_t)count)));
}

/* --- What the arrays can do ------------------------------------------------------------------- */

static struct js_object *need_view(js_value self)
{
    if (!js_is_class(self, CLASS_VIEW))
        js_throw(JS_TYPE_ERROR, "this is no array of numbers");
    return js_as_object(self);
}

enum { ASK_BUFFER, ASK_BYTES, ASK_OFFSET, ASK_TAG };

JS_FUNCTION(view_property)
{
    if (option == ASK_TAG)
        return js_is_class(self, CLASS_VIEW) ? js_word(kinds[js_as_object(self)->view].name)
                                             : JS_UNDEFINED;
    const struct js_object *view = need_view(self);
    return option == ASK_BUFFER ? js_from_object(view->buffer)
         : option == ASK_OFFSET ? js_number(view->offset)
                                : js_number((double)view->view_length * kinds[view->view].size);
}

JS_FUNCTION(view_set)
{
    struct js_object *view = need_view(self);
    js_value from = js_from_object(js_to_object(arguments[0]));
    uint32_t length = length_of(from);
    double start = js_to_integer(arguments[1]);
    if (start < 0 || start + length > view->view_length)
        js_throw(JS_RANGE_ERROR, "there is no room for so many numbers");
    if (js_is_class(from, CLASS_VIEW) && js_as_object(from)->buffer == view->buffer) /* a copy */
        from = view_of(js_as_object(from)->view, from);
    copy_items(view, (uint32_t)start, from, length);
    return JS_UNDEFINED;
}

/* With `option`, the same bytes are used. */
JS_FUNCTION(view_slice)
{
    struct js_object *view = need_view(self);
    uint32_t length = view->view_length;
    uint32_t start = js_to_position(arguments[0], length, 0);
    uint32_t end = js_to_position(arguments[1], length, length);
    struct js_object *result = new_view(view->view, 0);
    result->buffer = view->buffer;
    result->offset = view->offset + start * kinds[view->view].size;
    result->view_length = end > start ? end - start : 0;
    return option ? js_from_object(result) : view_of(view->view, js_from_object(result));
}

/* What returns a new array: as for other arrays, and then the numbers are put into a view. */
enum { MAKE_MAP, MAKE_FILTER, MAKE_REVERSED, MAKE_SORTED, MAKE_WITH };

JS_FUNCTION(view_make)
{
    static const char *const names[] = { "map", "filter", "toReversed", "toSorted", "with" };
    const struct js_object *view = need_view(self);
    js_value function = js_get(js_from_object(js.array_prototype), names[option]);
    return view_of(view->view, js_call(function, self, arguments, 2));
}

/* --- ArrayBuffer and DataView ----------------------------------------------------------------- */

static struct js_object *need_buffer(js_value self)
{
    if (!js_is_class(self, CLASS_BUFFER))
        js_throw(JS_TYPE_ERROR, "this is no ArrayBuffer");
    return js_as_object(self);
}

JS_FUNCTION(buffer_new)
{
    need_new();
    uint32_t count_wanted = need_size(arguments[0], "length");
    struct js_object *buffer = js_make(CLASS_BUFFER, js.buffer_prototype);
    get_bytes(buffer, count_wanted);
    return js_from_object(buffer);
}

JS_FUNCTION(buffer_is_view)
{
    return js_boolean(js_is_class(arguments[0], CLASS_VIEW) ||
                      js_is_class(arguments[0], CLASS_DATA_VIEW));
}

JS_FUNCTION(buffer_length)
{
    return js_number(need_buffer(self)->byte_count);
}

JS_FUNCTION(buffer_slice)
{
    const struct js_object *buffer = need_buffer(self);
    uint32_t start = js_to_position(arguments[0], buffer->byte_count, 0);
    uint32_t end = js_to_position(arguments[1], buffer->byte_count, buffer->byte_count);
    struct js_object *result = js_object_new(CLASS_BUFFER, js.buffer_prototype);
    get_bytes(result, end > start ? end - start : 0);
    if (end > start)
        memcpy(result->bytes, buffer->bytes + start, end - start);
    return js_from_object(result);
}

static struct js_object *need_data(js_value self)
{
    if (!js_is_class(self, CLASS_DATA_VIEW))
        js_throw(JS_TYPE_ERROR, "this is no DataView");
    return js_as_object(self);
}

JS_FUNCTION(data_new)
{
    need_new();
    struct js_object *buffer = need_buffer(arguments[0]);
    struct js_object *view = js_make(CLASS_DATA_VIEW, js.object_prototype);
    view->view = VIEW_UINT8;
    look_at(view, buffer, arguments + 1, 1);
    return js_from_object(view);
}

JS_FUNCTION(data_property)
{
    const struct js_object *view = need_data(self);
    return option == ASK_BUFFER ? js_from_object(view->buffer)
         : js_number(option == ASK_OFFSET ? view->offset : view->view_length);
}

#define DATA_SET 0x100

/* Read a number, or write one. The bytes of it are in the other order if the script does not say
 * that the lowest is the first. */
JS_FUNCTION(data_access)
{
    const struct js_object *view = need_data(self);
    enum js_view_kind kind = (enum js_view_kind)(option & 0xFF);
    bool is_set = option & DATA_SET;
    uint32_t size = kinds[kind].size, start = need_size(arguments[0], "offset");
    js_value value = is_set ? js_number(js_to_number(arguments[1])) : JS_UNDEFINED;
    bool is_low_first = js_to_boolean(arguments[is_set ? 2 : 1]);
    if (size > view->view_length || start > view->view_length - size)
        js_throw(JS_RANGE_ERROR, "the offset is after the end");
    uint8_t *place = place_of(view, start), bytes[8];
    if (is_set)
        write_number(bytes, kind, value);
    else
        memcpy(bytes, place, size);
    for (uint32_t i = 0; !is_low_first && i < size / 2; i++) {
        uint8_t byte = bytes[i];
        bytes[i] = bytes[size - 1 - i];
        bytes[size - 1 - i] = byte;
    }
    if (!is_set)
        return js_number(read_number(bytes, kind));
    memcpy(place, bytes, size);
    return JS_UNDEFINED;
}

static void add_views(void)
{
    static const struct js_member functions[] = {
        { "from", view_from, 3 },
        { "of", view_of_values, 0 },
    };
    static const struct js_member members[] = {
        { "buffer", view_property, -1, ASK_BUFFER },
        { "byteLength", view_property, -1, ASK_BYTES },
        { "byteOffset", view_property, -1, ASK_OFFSET },
        { "@@toStringTag", view_property, -1, ASK_TAG },
        { "set", view_set, 2 },
        { "slice", view_slice, 2 },
        { "subarray", view_slice, 2, 1 },
        { "map", view_make, 2, MAKE_MAP },
        { "filter", view_make, 2, MAKE_FILTER },
        { "toReversed", view_make, 2, MAKE_REVERSED },
        { "toSorted", view_make, 2, MAKE_SORTED },
        { "with", view_make, 2, MAKE_WITH },
    };
    static const char *const shared[] = { /* with other arrays */
        "reverse", "sort", "fill", "copyWithin", "join", "toString", "toLocaleString", "indexOf",
        "lastIndexOf", "includes", "at", "forEach", "some", "every", "find", "findIndex",
        "findLast", "findLastIndex", "reduce", "reduceRight", "keys", "values", "entries",
    };
    js_value parent = js_add_class("TypedArray", NULL, 0, JS_UNDEFINED);
    js_delete(js.global, js_to_name(js_word("TypedArray"))); /* only the classes below show it */
    JS_ADD_MEMBERS(parent, members);
    JS_ADD_MEMBERS(js_get_atom(parent, js.names.constructor), functions);
    for (size_t i = 0; i < sizeof(shared) / sizeof(shared[0]); i++)
        js_put_word(js_as_object(parent), shared[i],
                    js_get(js_from_object(js.array_prototype), shared[i]), PROPERTY_HIDDEN);
    js_put(js_as_object(parent), js_from_symbol(js.iterator), js.array_values, PROPERTY_HIDDEN);
    for (int kind = 0; kind < VIEW_KINDS; kind++) {
        js_value prototype = js_add_class(kinds[kind].name, view_new, 3, parent);
        struct js_object *constructor =
            js_as_object(js_get_atom(prototype, js.names.constructor));
        constructor->option = kind;
        js.view_prototypes[kind] = js_as_object(prototype);
        js_put_word(constructor, "BYTES_PER_ELEMENT", js_number(kinds[kind].size), 0);
        js_put_word(js_as_object(prototype), "BYTES_PER_ELEMENT", js_number(kinds[kind].size), 0);
    }
}

void js_add_buffers(void)
{
    static const struct js_member functions[] = {
        { "isView", buffer_is_view, 1 },
    };
    static const struct js_member members[] = {
        { "byteLength", buffer_length, -1 },
        { "slice", buffer_slice, 2 },
    };
    static const struct js_member data_members[] = {
        { "buffer", data_property, -1, ASK_BUFFER },
        { "byteLength", data_property, -1, ASK_BYTES },
        { "byteOffset", data_property, -1, ASK_OFFSET },
        { "getInt8", data_access, 2, VIEW_INT8 },
        { "getUint8", data_access, 2, VIEW_UINT8 },
        { "getInt16", data_access, 2, VIEW_INT16 },
        { "getUint16", data_access, 2, VIEW_UINT16 },
        { "getInt32", data_access, 2, VIEW_INT32 },
        { "getUint32", data_access, 2, VIEW_UINT32 },
        { "getFloat32", data_access, 2, VIEW_FLOAT32 },
        { "getFloat64", data_access, 2, VIEW_FLOAT64 },
        { "setInt8", data_access, 3, VIEW_INT8 | DATA_SET },
        { "setUint8", data_access, 3, VIEW_UINT8 | DATA_SET },
        { "setInt16", data_access, 3, VIEW_INT16 | DATA_SET },
        { "setUint16", data_access, 3, VIEW_UINT16 | DATA_SET },
        { "setInt32", data_access, 3, VIEW_INT32 | DATA_SET },
        { "setUint32", data_access, 3, VIEW_UINT32 | DATA_SET },
        { "setFloat32", data_access, 3, VIEW_FLOAT32 | DATA_SET },
        { "setFloat64", data_access, 3, VIEW_FLOAT64 | DATA_SET },
    };
    js_value buffer = js_add_class("ArrayBuffer", buffer_new, 1, JS_UNDEFINED);
    js_value data = js_add_class("DataView", data_new, 3, JS_UNDEFINED);
    js.buffer_prototype = js_as_object(buffer);
    JS_ADD_MEMBERS(js_get_atom(buffer, js.names.constructor), functions);
    JS_ADD_MEMBERS(buffer, members);
    JS_ADD_MEMBERS(data, data_members);
    js_put(js_as_object(buffer), js_from_symbol(js.to_string_tag), js_word("ArrayBuffer"),
           PROPERTY_CONFIGURABLE);
    js_put(js_as_object(data), js_from_symbol(js.to_string_tag), js_word("DataView"),
           PROPERTY_CONFIGURABLE);
    add_views();
}
