#include "engine.h"

/* Objects, their properties, and what one kind of value becomes as another. */

#define MAX_LISTED 8 /* objects with more properties have a table to find them */
#define MAX_ITEMS  (1u << 26)
#define MAX_GAP    (1u << 20) /* so far after the last item of an array another one can be */

/* --- Objects -------------------------------------------------------------------- */

struct js_object *js_object_new(enum js_class class, struct js_object *prototype)
{
    struct js_object *object = js_cell_get(KIND_OBJECT, sizeof(*object));
    object->class = (uint8_t)class;
    object->prototype = prototype;
    return object;
}

static size_t table_size(uint32_t room)
{
    return room > MAX_LISTED ? 2 * (size_t)room : 0;
}

static size_t properties_size(uint32_t room)
{
    return room * sizeof(struct js_property) + table_size(room) * sizeof(uint32_t);
}

/* For each name the position of the property, counted from 1, at a place that depends on the
 * name. */
static uint32_t *table_of(const struct js_object *object)
{
    return (uint32_t *)(object->properties + object->room);
}

static uint32_t place_of(uintptr_t name, uint32_t room)
{
    return (uint32_t)((name >> 4) * 0x9E3779B1u >> 7) & (2 * room - 1);
}

static void add_to_table(struct js_object *object, uint32_t index)
{
    uint32_t *table = table_of(object);
    uint32_t place = place_of(object->properties[index].name & ~(uintptr_t)PROPERTY_FLAGS,
                              object->room);
    while (table[place])
        place = (place + 1) & (2 * object->room - 1);
    table[place] = index + 1;
}

struct js_property *js_find(const struct js_object *object, const void *name)
{
    uintptr_t wanted = (uintptr_t)name;
    struct js_property *properties = object->properties;
    if (object->room <= MAX_LISTED) {
        for (uint32_t i = 0; i < object->count; i++) {
            if ((properties[i].name & ~(uintptr_t)PROPERTY_FLAGS) == wanted)
                return &properties[i];
        }
        return NULL;
    }
    const uint32_t *table = table_of(object);
    for (uint32_t place = place_of(wanted, object->room); table[place];
         place = (place + 1) & (2 * object->room - 1)) {
        struct js_property *property = &properties[table[place] - 1];
        if ((property->name & ~(uintptr_t)PROPERTY_FLAGS) == wanted)
            return property;
    }
    return NULL;
}

/* Get room for one more, where the deleted ones are. */
static void make_room(struct js_object *object)
{
    uint32_t left = 0;
    for (uint32_t i = 0; i < object->count; i++)
        left += object->properties[i].name != 0;
    uint32_t room = object->room ? object->room : 2;
    while (room <= left)
        room *= 2;
    struct js_property *properties = js_memory_get(properties_size(room));
    left = 0;
    for (uint32_t i = 0; i < object->count; i++) {
        if (object->properties[i].name)
            properties[left++] = object->properties[i];
    }
    js_memory_free(object->properties, properties_size(object->room));
    object->properties = properties;
    object->room = room;
    object->count = left;
    if (room > MAX_LISTED) {
        memset(table_of(object), 0, table_size(room) * sizeof(uint32_t));
        for (uint32_t i = 0; i < left; i++)
            add_to_table(object, i);
    }
}

static struct js_property *add_property(struct js_object *object, const void *name, int flags)
{
    if (object->count == object->room)
        make_room(object);
    struct js_property *property = &object->properties[object->count++];
    *property = (struct js_property){ (uintptr_t)name | (uintptr_t)flags, JS_UNDEFINED };
    if (object->room > MAX_LISTED)
        add_to_table(object, object->count - 1);
    return property;
}

static void remove_property(struct js_object *object, struct js_property *property)
{
    property->name = 0; /* the table still leads here, so others after it are found */
    property->value = JS_UNDEFINED;
    if (property == &object->properties[object->count - 1] && object->room <= MAX_LISTED)
        object->count--;
}

void js_object_free(struct js_object *object)
{
    js_memory_free(object->properties, properties_size(object->room));
    switch ((enum js_class)object->class) {
    case CLASS_ARRAY:
    case CLASS_ARGUMENTS:
    case CLASS_ENUMERATOR:
        js_memory_free(object->items, object->item_room * sizeof(js_value));
        break;
    case CLASS_FUNCTION:
        js_memory_free(object->boxes, object->box_count * sizeof(object->boxes[0]));
        break;
    case CLASS_BOUND:
        js_memory_free(object->bound, (object->bound_count + 1ul) * sizeof(js_value));
        break;
    case CLASS_REGEXP:
        js_regexp_free(object->program);
        break;
    case CLASS_MAP:
    case CLASS_SET:
        js_collection_free(object->table);
        break;
    case CLASS_PROMISE:
        js_promise_free(object->promise);
        break;
    case CLASS_GENERATOR:
        if (object->generator)
            js_memory_free(object->generator->saved,
                           object->generator->saved_count * sizeof(js_value));
        js_memory_free(object->generator, sizeof(*object->generator));
        break;
    case CLASS_BUFFER:
        js_memory_free(object->bytes, object->byte_count);
        break;
    case CLASS_HOST:
        js.host.lost(object->data, object->type);
        break;
    default:
        break;
    }
}

void js_object_mark(const struct js_object *object)
{
    js_mark_cell(object->prototype);
    for (uint32_t i = 0; i < object->count; i++) {
        uintptr_t name = object->properties[i].name;
        if (!name)
            continue;
        js_mark_cell((const void *)(name & ~(uintptr_t)PROPERTY_FLAGS));
        if (name & PROPERTY_ACCESSOR)
            js_mark_cell(js_address(object->properties[i].value));
        else
            js_mark(object->properties[i].value);
    }
    switch ((enum js_class)object->class) {
    case CLASS_ARRAY:
    case CLASS_ARGUMENTS:
    case CLASS_ENUMERATOR:
        for (uint32_t i = 0; i < object->item_room && i < object->length; i++)
            js_mark(object->items[i]);
        break;
    case CLASS_FUNCTION:
        js_mark_cell(object->code);
        js_mark_cell(object->home);
        for (uint32_t i = 0; i < object->box_count; i++)
            js_mark_cell(object->boxes[i]);
        break;
    case CLASS_BOUND:
        js_mark_cell(object->target);
        for (uint32_t i = 0; i <= object->bound_count; i++)
            js_mark(object->bound[i]);
        break;
    case CLASS_PRIMITIVE:
        js_mark(object->primitive);
        break;
    case CLASS_REGEXP:
        js_mark_cell(object->source);
        js_regexp_mark(object->program);
        break;
    case CLASS_MAP:
    case CLASS_SET:
        js_collection_mark(object->table);
        break;
    case CLASS_PROXY:
        js_mark_cell(object->proxied);
        js_mark_cell(object->handler);
        break;
    case CLASS_VIEW:
    case CLASS_DATA_VIEW:
        js_mark_cell(object->buffer);
        break;
    case CLASS_HOST:
        js.host.reached(object->data, object->type);
        break;
    case CLASS_ITERATOR:
        js_mark(object->iterated);
        break;
    case CLASS_PROMISE:
        js_promise_mark(object->promise);
        break;
    case CLASS_GENERATOR:
        if (object->generator) {
            js_mark(object->generator->promise);
            js_mark_words(object->generator->saved,
                          object->generator->saved + object->generator->saved_count);
        }
        break;
    default:
        break;
    }
}

/* --- Arrays ------------------------------------------------------------------------ */

struct js_object *js_array_new(uint32_t length)
{
    struct js_object *array = js_object_new(CLASS_ARRAY, js.array_prototype);
    array->length = length;
    return array;
}

static void need_items(struct js_object *array, uint32_t count)
{
    if (count <= array->item_room)
        return;
    if (count > MAX_ITEMS)
        js_throw(JS_RANGE_ERROR, "the array is too large");
    uint32_t room = array->item_room ? 2 * array->item_room : 4;
    while (room < count)
        room *= 2;
    array->items = js_memory_resize(array->items, array->item_room * sizeof(js_value),
                                    room * sizeof(js_value));
    for (uint32_t i = array->item_room; i < room; i++)
        array->items[i] = JS_EMPTY;
    array->item_room = room;
}

struct js_object *js_array_from(const js_value values[], uint32_t count)
{
    struct js_object *array = js_array_new(0);
    need_items(array, count);
    if (count > 0)
        memcpy(array->items, values, count * sizeof(js_value));
    array->length = count;
    return array;
}

void js_array_push(struct js_object *array, js_value value)
{
    if (array->length == NO_INDEX)
        js_throw(JS_RANGE_ERROR, "the array is too large");
    need_items(array, array->length + 1);
    array->items[array->length++] = value;
}

void js_array_resize(struct js_object *array, uint32_t length)
{
    for (uint32_t i = length; i < array->length && i < array->item_room; i++)
        array->items[i] = JS_EMPTY;
    array->length = length;
}

static bool has_items(const struct js_object *object)
{
    return object->class == CLASS_ARRAY || object->class == CLASS_ARGUMENTS;
}

/* Whether the items of an array can be changed. That is not said for each of them on its own. */
static bool is_frozen(const struct js_object *object)
{
    const struct js_property *mark = object->is_closed ? js_find(object, js.has_instance) : NULL;
    return mark && mark->value == JS_TRUE;
}

static bool set_item(struct js_object *array, uint32_t index, js_value value)
{
    if (array->is_closed && (index >= array->length || is_frozen(array)))
        return false;
    if (index >= array->item_room && index > array->length + MAX_GAP)
        js_throw(JS_RANGE_ERROR, "the index %u is too far after the end of the array", index);
    need_items(array, index + 1);
    array->items[index] = value;
    if (index >= array->length)
        array->length = index + 1;
    return true;
}

/* --- Names ---------------------------------------------------------------------------- */

js_value js_to_name(js_value value)
{
    if (js_is_number(value)) {
        double number = js_as_number(value);
        if (number >= 0 && number < NO_INDEX && number == (uint32_t)number)
            return js_number((uint32_t)number); /* so that -0 is 0 */
    }
    if (js_is(value, JS_OBJECT))
        value = js_to_primitive(value, true);
    if (js_is(value, JS_SYMBOL))
        return value;
    struct js_string *name = js_to_string(value);
    if (!name->is_atom)
        name = js_atom_from(name);
    return name->index != NO_INDEX ? js_number(name->index) : js_from_string(name);
}

/* What an index is for objects that are no arrays. */
static void *plain_name(js_value name)
{
    return js_is_number(name) ? js_atom_from_index((uint32_t)js_as_number(name))
                              : js_address(name);
}

static struct js_string *string_of(const struct js_object *object)
{
    return object->class == CLASS_PRIMITIVE && js_is(object->primitive, JS_STRING)
               ? js_as_string(object->primitive) : NULL;
}

/* For the host, a name as a text. Returns NULL for symbols. */
static const char *host_name(const struct js_object *object, js_value name)
{
    size_t length;
    if (object->class != CLASS_HOST || !object->names || js_is(name, JS_SYMBOL))
        return NULL;
    return js_to_text(js_from_string(plain_name(name)), &length);
}

/* --- Reading properties ----------------------------------------------------------------- */

/* Most functions are never used with `new`, so they only get a prototype when it is looked at. */
static void add_prototype(struct js_object *function)
{
    bool is_generator = function->code->is_generator;
    if ((!function->is_constructor && !is_generator) || js_find(function, js.names.prototype))
        return;
    struct js_object *prototype = js_object_new(CLASS_OBJECT, is_generator
                                                                  ? js.generator_prototype
                                                                  : js.object_prototype);
    if (!is_generator)
        add_property(prototype, js.names.constructor, PROPERTY_HIDDEN)->value =
            js_from_object(function);
    add_property(function, js.names.prototype, PROPERTY_WRITABLE)->value =
        js_from_object(prototype);
}

/* Find the value of a property that is not in the list. */
static bool get_special(struct js_object *object, js_value name, js_value *value)
{
    if (object->class == CLASS_FUNCTION) {
        if (name == js_from_string(js.names.prototype))
            add_prototype(object);
        return false;
    }
    bool is_index = js_is_number(name);
    bool is_length = name == js_from_string(js.names.length);
    if (has_items(object)) {
        uint32_t index = is_index ? (uint32_t)js_as_number(name) : 0;
        if (is_index && index < object->length && index < object->item_room)
            *value = object->items[index];
        else if (is_length && object->class == CLASS_ARRAY)
            *value = js_number(object->length);
        else
            return false;
        return *value != JS_EMPTY;
    }
    if (object->class == CLASS_VIEW && (is_index || is_length)) {
        if (is_index && js_as_number(name) >= object->view_length)
            return false;
        *value = is_length ? js_number(object->view_length)
                           : js_view_get(object, (uint32_t)js_as_number(name));
        return true;
    }
    struct js_string *string = is_index || is_length ? string_of(object) : NULL;
    if (string && is_length) {
        *value = js_number(string->length);
        return true;
    }
    if (string && js_as_number(name) < string->length) {
        js_string_whole(string);
        *value = js_from_string(js_string_from_unit(js_unit(string,
                                                            (size_t)js_as_number(name))));
        return true;
    }
    const char *text = host_name(object, name);
    return text && object->names->get(object->data, text, value);
}

js_value js_get_from(struct js_object *object, js_value name, js_value self)
{
    const void *plain = js_is_number(name) ? NULL : js_address(name);
    bool is_global = object == js.global;
    for (int depth = 0; object; object = object->prototype) {
        js_value value;
        if (object->class == CLASS_PROXY)
            return js_proxy_get(object, name, self);
        if (object->class != CLASS_OBJECT && get_special(object, name, &value))
            return value;
        if (js_is_number(name) && (has_items(object) || object->class == CLASS_VIEW))
            continue;
        if (!plain && object->count > 0)
            plain = plain_name(name);
        const struct js_property *property = plain ? js_find(object, plain) : NULL;
        if (!property) {
            if (++depth > 10000)
                break;
            continue;
        }
        if (!(property->name & PROPERTY_ACCESSOR))
            return property->value;
        js_value getter = ((struct js_accessor *)js_address(property->value))->getter;
        return getter == JS_UNDEFINED ? JS_UNDEFINED : js_call(getter, self, NULL, 0);
    }
    js_value value = JS_UNDEFINED;
    if (is_global && js_is(name, JS_STRING) && js.host.find)
        js.host.find(js_to_text(name, &(size_t){ 0 }), &value);
    return value;
}

/* The object in which the properties of something are, or NULL. */
static struct js_object *prototype_of_value(js_value value)
{
    if (js_is(value, JS_OBJECT))
        return js_as_object(value);
    if (js_is(value, JS_STRING))
        return js.string_prototype;
    if (js_is(value, JS_SYMBOL))
        return js.symbol_prototype;
    if (js_is_number(value))
        return js.number_prototype;
    return value == JS_TRUE || value == JS_FALSE ? js.boolean_prototype : NULL;
}

js_value js_get_property(js_value object, js_value name)
{
    if (js_is(object, JS_STRING)) {
        struct js_string *string = js_as_string(object);
        if (name == js_from_string(js.names.length))
            return js_number(string->length);
        if (js_is_number(name) && js_as_number(name) < string->length)
            return js_from_string(js_string_from_unit(js_unit(js_string_whole(string),
                                                              (size_t)js_as_number(name))));
    }
    struct js_object *start = prototype_of_value(object);
    if (!start) {
        size_t length;
        const char *what = js_is(name, JS_SYMBOL) ? "a symbol"
                                                  : js_to_text(js_from_string(plain_name(name)),
                                                               &length);
        js_throw(JS_TYPE_ERROR, "cannot read \"%s\" of %s", what,
                 object == JS_NULL ? "null" : "undefined");
    }
    return js_get_from(start, name, object);
}

js_value js_get_atom(js_value object, struct js_string *name)
{
    return js_get_property(object, name->index != NO_INDEX ? js_number(name->index)
                                                           : js_from_string(name));
}

bool js_has(struct js_object *object, js_value name)
{
    for (; object; object = object->prototype) {
        struct js_description description;
        if (object->class == CLASS_PROXY)
            return js_proxy_has(object, name);
        if (js_describe(object, name, &description))
            return true;
    }
    return false;
}

/* --- Writing properties --------------------------------------------------------------------- */

static bool set_length(struct js_object *array, js_value value)
{
    double length = js_to_number(value);
    if (length != (uint32_t)length)
        js_throw(JS_RANGE_ERROR, "the length of the array is not valid");
    if (is_frozen(array))
        return false;
    js_array_resize(array, (uint32_t)length);
    return true;
}

/* Set what is not in the list of properties. Returns whether it is something like that. */
static bool set_special(struct js_object *object, js_value name, js_value value, bool *is_allowed)
{
    if (object->class == CLASS_FUNCTION) {
        if (name == js_from_string(js.names.prototype))
            add_prototype(object);
        return false;
    }
    if (has_items(object)) {
        if (js_is_number(name))
            *is_allowed = set_item(object, (uint32_t)js_as_number(name), value);
        else if (object->class == CLASS_ARRAY && name == js_from_string(js.names.length))
            *is_allowed = set_length(object, value);
        else
            return false;
        return true;
    }
    if (object->class == CLASS_VIEW &&
        (js_is_number(name) || name == js_from_string(js.names.length))) {
        if (js_is_number(name))
            js_view_set(object, (uint32_t)js_as_number(name), value);
        else
            *is_allowed = false;
        return true;
    }
    struct js_string *string = string_of(object);
    if (string && (name == js_from_string(js.names.length) ||
                   (js_is_number(name) && js_as_number(name) < string->length))) {
        *is_allowed = false;
        return true;
    }
    const char *text = host_name(object, name);
    return text && object->names->set(object->data, text, value);
}

bool js_set_from(struct js_object *object, js_value name, js_value value, js_value self)
{
    if (object->class == CLASS_PROXY)
        return js_proxy_set(object, name, value, self);
    if (js_from_object(object) == self && object->class != CLASS_OBJECT) {
        bool is_allowed = true;
        if (set_special(object, name, value, &is_allowed))
            return is_allowed;
    }
    const void *plain = plain_name(name);
    for (struct js_object *other = object; other; other = other->prototype) {
        if (other->class == CLASS_PROXY)
            return js_proxy_set(other, name, value, self);
        struct js_property *property = js_find(other, plain);
        if (!property)
            continue;
        if (property->name & PROPERTY_ACCESSOR) {
            js_value setter = ((struct js_accessor *)js_address(property->value))->setter;
            if (setter == JS_UNDEFINED)
                return false;
            js_call(setter, self, &value, 1);
            return true;
        }
        if (!(property->name & PROPERTY_WRITABLE))
            return false;
        if (js_from_object(other) == self) {
            property->value = value;
            return true;
        }
        break;
    }
    if (!js_is(self, JS_OBJECT))
        return false;
    struct js_object *target = js_as_object(self);
    if (target != object) { /* as with super.name = value */
        struct js_description description = { .value = value, .getter = JS_EMPTY,
                                              .setter = JS_EMPTY };
        struct js_description old;
        if (!js_describe(target, name, &old))
            description.flags = description.known = PROPERTY_USUAL;
        else if (!(old.flags & PROPERTY_WRITABLE)) /* this is also so for a getter */
            return false;
        return js_define(target, name, &description);
    }
    if (target->is_closed)
        return false;
    add_property(target, plain, PROPERTY_USUAL)->value = value;
    return true;
}

void js_set_property(js_value object, js_value name, js_value value, bool is_strict)
{
    struct js_object *start = prototype_of_value(object);
    size_t length;
    if (start && js_set_from(start, name, value, object))
        return;
    if (start && !is_strict)
        return;
    const char *what = js_is(name, JS_SYMBOL) ? "a symbol"
                                              : js_to_text(js_from_string(plain_name(name)),
                                                           &length);
    if (start)
        js_throw(JS_TYPE_ERROR, "\"%s\" cannot be changed", what);
    js_throw(JS_TYPE_ERROR, "cannot set \"%s\" of %s", what,
             object == JS_NULL ? "null" : "undefined");
}

bool js_delete(struct js_object *object, js_value name)
{
    if (object->class == CLASS_PROXY)
        return js_proxy_delete(object, name);
    if (has_items(object) && js_is_number(name)) {
        uint32_t index = (uint32_t)js_as_number(name);
        if (is_frozen(object))
            return false;
        if (index < object->length && index < object->item_room)
            object->items[index] = JS_EMPTY;
        return true;
    }
    js_value value;
    if (object->class == CLASS_HOST) {
        const char *text = host_name(object, name);
        if (text && object->names->set(object->data, text, JS_EMPTY))
            return true;
    } else if (object->class != CLASS_OBJECT && get_special(object, name, &value)) {
        return false;
    }
    struct js_property *property = js_find(object, plain_name(name));
    if (!property)
        return true;
    if (!(property->name & PROPERTY_CONFIGURABLE))
        return false;
    remove_property(object, property);
    return true;
}

/* --- Describing properties ------------------------------------------------------------------- */

bool js_describe(struct js_object *object, js_value name, struct js_description *description)
{
    js_value value;
    if (object->class == CLASS_PROXY)
        return js_proxy_describe(object, name, description);
    *description = (struct js_description){ JS_EMPTY, JS_EMPTY, JS_EMPTY, 0, PROPERTY_USUAL };
    if (object->class != CLASS_OBJECT && get_special(object, name, &value)) {
        bool is_length = name == js_from_string(js.names.length);
        description->value = value;
        description->flags = object->class == CLASS_VIEW && is_length ? 0
                           : string_of(object) ? is_length ? 0 : PROPERTY_ENUMERABLE
                           : is_length ? PROPERTY_WRITABLE
                           : is_frozen(object) ? PROPERTY_ENUMERABLE : PROPERTY_USUAL;
        return true;
    }
    const struct js_property *property = js_find(object, plain_name(name));
    if (!property)
        return false;
    description->flags = (int)(property->name & PROPERTY_USUAL);
    if (property->name & PROPERTY_ACCESSOR) {
        const struct js_accessor *accessor = js_address(property->value);
        description->getter = accessor->getter;
        description->setter = accessor->setter;
        description->known &= ~PROPERTY_WRITABLE;
    } else {
        description->value = property->value;
    }
    return true;
}

static bool is_accessor(const struct js_description *description)
{
    return description->getter != JS_EMPTY || description->setter != JS_EMPTY;
}

bool js_define(struct js_object *object, js_value name, const struct js_description *description)
{
    bool is_allowed = true;
    if (object->class == CLASS_PROXY)
        return js_proxy_define(object, name, description);
    if (object->class != CLASS_OBJECT && !is_accessor(description) &&
        set_special(object, name, description->value == JS_EMPTY ? JS_UNDEFINED
                                                                 : description->value, &is_allowed))
        return is_allowed;
    void *plain = plain_name(name);
    struct js_property *property = js_find(object, plain);
    int flags = description->flags & description->known;
    if (!property) {
        if (object->is_closed)
            return false;
        property = add_property(object, plain, flags);
    } else {
        int old = (int)(property->name & PROPERTY_FLAGS);
        bool was_accessor = old & PROPERTY_ACCESSOR;
        if (!(old & PROPERTY_CONFIGURABLE)) {
            if (flags & PROPERTY_CONFIGURABLE || is_accessor(description) ||
                (description->known & PROPERTY_ENUMERABLE &&
                 (flags ^ old) & PROPERTY_ENUMERABLE) ||
                (!(old & PROPERTY_WRITABLE) &&
                 (flags & PROPERTY_WRITABLE || was_accessor ||
                  (description->value != JS_EMPTY &&
                   !js_is_identical(description->value, property->value, true)))))
                return false;
        }
        flags |= old & ~description->known & PROPERTY_USUAL;
        property->name = (uintptr_t)plain | (uintptr_t)flags | (uintptr_t)(old & PROPERTY_ACCESSOR);
        if (was_accessor && !is_accessor(description) &&
            (description->value != JS_EMPTY || description->known & PROPERTY_WRITABLE)) {
            property->name &= ~(uintptr_t)PROPERTY_ACCESSOR;
            property->value = JS_UNDEFINED;
        }
    }
    if (!is_accessor(description)) {
        if (description->value != JS_EMPTY)
            property->value = description->value;
        return true;
    }
    struct js_accessor *accessor = js_cell_get(KIND_ACCESSOR, sizeof(*accessor));
    accessor->getter = accessor->setter = JS_UNDEFINED;
    if (property->name & PROPERTY_ACCESSOR) {
        const struct js_accessor *old = js_address(property->value);
        accessor->getter = old->getter;
        accessor->setter = old->setter;
    }
    if (description->getter != JS_EMPTY)
        accessor->getter = description->getter;
    if (description->setter != JS_EMPTY)
        accessor->setter = description->setter;
    property->name = (property->name | PROPERTY_ACCESSOR) & ~(uintptr_t)PROPERTY_WRITABLE;
    property->value = (js_value)JS_MARKER << 48 | (js_value)accessor;
    return true;
}

void js_put(struct js_object *object, js_value name, js_value value, int flags)
{
    if (object->class != CLASS_OBJECT) {
        js_define(object, name, &(struct js_description){ value, JS_EMPTY, JS_EMPTY, flags,
                                                          PROPERTY_USUAL });
        return;
    }
    void *plain = plain_name(name);
    struct js_property *property = js_find(object, plain);
    if (!property)
        property = add_property(object, plain, flags);
    property->name = (uintptr_t)plain | (uintptr_t)flags;
    property->value = value;
}

void js_put_word(struct js_object *object, const char *name, js_value value, int flags)
{
    js_put(object, js_from_string(js_word_atom(name)), value, flags);
}

void js_put_accessor(struct js_object *object, js_value name, js_value function, bool is_setter,
                     int flags)
{
    struct js_description description = { JS_EMPTY, JS_EMPTY, JS_EMPTY, flags,
                                          PROPERTY_ENUMERABLE | PROPERTY_CONFIGURABLE };
    *(is_setter ? &description.setter : &description.getter) = function;
    js_define(object, name, &description);
}

/* --- Lists of names --------------------------------------------------------------------------- */

struct js_object *js_list_names(struct js_object *object, int which)
{
    if (object->class == CLASS_PROXY)
        return js_proxy_names(object, which);
    struct js_object *names = js_array_new(0);
    bool has_hidden = which & NAMES_HIDDEN;
    if (which & NAMES_STRINGS) {
        uint32_t count = has_items(object) ? object->length : 0;
        for (uint32_t i = 0; i < count && i < object->item_room; i++) {
            if (object->items[i] != JS_EMPTY)
                js_array_push(names, js_from_string(js_atom_from_index(i)));
        }
        for (uint32_t i = 0; object->class == CLASS_VIEW && i < object->view_length; i++)
            js_array_push(names, js_from_string(js_atom_from_index(i)));
        struct js_string *string = string_of(object);
        for (uint32_t i = 0; string && i < string->length; i++)
            js_array_push(names, js_from_string(js_atom_from_index(i)));
        if ((string || object->class == CLASS_ARRAY) && has_hidden)
            js_array_push(names, js_from_string(js.names.length));
        if (object->class == CLASS_HOST && object->names && object->names->list)
            object->names->list(object->data, js_from_object(names));
    }

    /* Names that are numbers come first, and in their order. */
    uint32_t first = names->length;
    for (int part = 0; part < 3; part++) {
        for (uint32_t i = 0; i < object->count; i++) {
            uintptr_t name = object->properties[i].name;
            const struct js_cell *cell = (const void *)(name & ~(uintptr_t)PROPERTY_FLAGS);
            if (!name || (!has_hidden && !(name & PROPERTY_ENUMERABLE)))
                continue;
            if (cell->kind == KIND_SYMBOL) {
                if (part == 2 && which & NAMES_SYMBOLS && cell != (const void *)js.fields &&
                    !(has_items(object) && cell == (const void *)js.has_instance))
                    js_array_push(names, (js_value)JS_SYMBOL << 48 | (js_value)cell);
                continue;
            }
            struct js_string *atom = (struct js_string *)cell;
            if (!(which & NAMES_STRINGS) || part != (atom->index == NO_INDEX) ||
                (atom->length > 0 && js_unit(atom, 0) == '#' && !has_hidden))
                continue;
            js_array_push(names, js_from_string(atom));
            for (uint32_t j = names->length - 1;
                 part == 0 && j > first &&
                 js_as_string(names->items[j - 1])->index > atom->index; j--) {
                names->items[j] = names->items[j - 1];
                names->items[j - 1] = js_from_string(atom);
            }
        }
    }
    return names;
}

/* --- From one kind of value to another -------------------------------------------------------- */

js_value js_to_primitive(js_value value, bool prefers_string)
{
    if (!js_is(value, JS_OBJECT))
        return value;
    prefers_string |= js_as_object(value)->class == CLASS_DATE;
    js_value special = js_get_property(value, (js_value)JS_SYMBOL << 48 |
                                              (js_value)js.to_primitive);
    if (!js_is_nothing(special)) {
        js_value hint = js_word(prefers_string ? "string" : "default");
        js_value result = js_call(special, value, &hint, 1);
        if (!js_is(result, JS_OBJECT))
            return result;
    } else {
        for (int i = 0; i < 2; i++) {
            js_value method = js_get_atom(value, prefers_string == (i == 0) ? js.names.to_string
                                                                            : js.names.value_of);
            if (!js_is_function(method))
                continue;
            js_value result = js_call(method, value, NULL, 0);
            if (!js_is(result, JS_OBJECT))
                return result;
        }
    }
    js_throw(JS_TYPE_ERROR, "the object cannot be used as a number or text");
}

double js_to_number(js_value value)
{
    if (js_is_number(value))
        return js_as_number(value);
    if (js_is(value, JS_OBJECT)) {
        if (js_as_object(value)->class == CLASS_DATE)
            return js_as_object(value)->time;
        value = js_to_primitive(value, false);
        if (js_is_number(value))
            return js_as_number(value);
    }
    if (js_is(value, JS_STRING)) {
        size_t length;
        const char *text = js_to_text(value, &length);
        if (!js_as_string(value)->is_wide)
            return js_read_all(text, length);
        /* Blanks that are no ASCII characters can be around it. */
        struct js_string *string = js_as_string(value);
        size_t start = 0, end = string->length;
        while (start < end && js_is_space(js_unit(string, start)))
            start++;
        while (end > start && js_is_space(js_unit(string, end - 1)))
            end--;
        string = js_string_part(string, start, end - start);
        return string->is_wide ? NAN : js_read_all(string->bytes, string->length);
    }
    if (js_is(value, JS_SYMBOL))
        js_throw(JS_TYPE_ERROR, "a symbol cannot be used as a number");
    return value == JS_UNDEFINED ? NAN : value == JS_TRUE;
}

double js_to_integer(js_value value)
{
    double number = js_to_number(value);
    if (number != number)
        return 0;
    return (number < 0 ? ceil(number) : floor(number)) + 0.0;
}

int32_t js_to_int32(js_value value)
{
    double number = js_to_number(value);
    if (number >= -2147483648.0 && number <= 2147483647.0)
        return (int32_t)number;
    if (!isfinite(number))
        return 0;
    number = fmod(number < 0 ? ceil(number) : floor(number), 4294967296.0);
    return (int32_t)(uint32_t)(int64_t)number;
}

uint32_t js_to_length(js_value value)
{
    double number = js_to_integer(value);
    return number <= 0 ? 0 : number >= NO_INDEX ? NO_INDEX : (uint32_t)number;
}

uint32_t js_to_position(js_value value, uint32_t length, uint32_t other)
{
    if (value == JS_UNDEFINED)
        return other;
    double number = js_to_integer(value);
    if (number < 0)
        number += length;
    return number <= 0 ? 0 : number >= length ? length : (uint32_t)number;
}

bool js_to_boolean(js_value value)
{
    if (js_is_number(value)) {
        double number = js_as_number(value);
        return number == number && number != 0;
    }
    if (js_is(value, JS_STRING))
        return js_as_string(value)->length > 0;
    return js_is(value, JS_OBJECT) || js_is(value, JS_SYMBOL) || value == JS_TRUE;
}

struct js_string *js_to_string(js_value value)
{
    if (js_is(value, JS_OBJECT))
        value = js_to_primitive(value, true);
    if (js_is(value, JS_STRING))
        return js_as_string(value);
    if (js_is_number(value)) {
        char text[MAX_NUMBER_TEXT];
        size_t length = js_write_number(js_as_number(value), text);
        return length <= 3 ? js_atom(text, length) : js_string_from(text, length);
    }
    if (js_is(value, JS_SYMBOL))
        js_throw(JS_TYPE_ERROR, "a symbol cannot be used as a text");
    return value == JS_UNDEFINED ? js.names.undefined_word : value == JS_NULL ? js.names.null_word
         : value == JS_TRUE ? js.names.true_word : js.names.false_word;
}

struct js_object *js_to_object(js_value value)
{
    if (js_is(value, JS_OBJECT))
        return js_as_object(value);
    if (js_is_nothing(value))
        js_throw(JS_TYPE_ERROR, "%s is no object", value == JS_NULL ? "null" : "undefined");
    struct js_object *object = js_object_new(CLASS_PRIMITIVE, prototype_of_value(value));
    object->primitive = value;
    return object;
}

struct js_object *js_need_object(js_value value)
{
    if (!js_is(value, JS_OBJECT))
        js_throw(JS_TYPE_ERROR, "this has to be an object");
    return js_as_object(value);
}

/* --- Comparing -------------------------------------------------------------------------------- */

const char *js_type_name(js_value value)
{
    if (js_is_number(value))
        return "number";
    if (js_is(value, JS_STRING))
        return "string";
    if (js_is(value, JS_SYMBOL))
        return "symbol";
    if (js_is(value, JS_OBJECT))
        return js_is_function(value) ? "function" : "object";
    return value == JS_UNDEFINED ? "undefined" : value == JS_NULL ? "object" : "boolean";
}

bool js_is_same(js_value a, js_value b)
{
    if (js_is_number(a) && js_is_number(b))
        return js_as_number(a) == js_as_number(b);
    if (js_is(a, JS_STRING) && js_is(b, JS_STRING))
        return js_string_equal(js_as_string(a), js_as_string(b));
    return a == b;
}

bool js_is_identical(js_value a, js_value b, bool has_signs)
{
    if (js_is_number(a) && js_is_number(b))
        return a == b || (!has_signs && js_as_number(a) == js_as_number(b));
    return js_is_same(a, b);
}

bool js_is_equal(js_value a, js_value b)
{
    for (;;) {
        if (js_is_nothing(a) || js_is_nothing(b))
            return js_is_nothing(a) && js_is_nothing(b);
        if (a >> 48 == b >> 48 || (js_is_number(a) && js_is_number(b)))
            return js_is_same(a, b);
        bool is_object = js_is(a, JS_OBJECT);
        if (is_object || js_is(b, JS_OBJECT)) {
            js_value other = is_object ? b : a;
            if (other == JS_TRUE || other == JS_FALSE)
                *(is_object ? &b : &a) = js_number(other == JS_TRUE);
            else
                *(is_object ? &a : &b) = js_to_primitive(is_object ? a : b, false);
            continue;
        }
        if (js_is(a, JS_SYMBOL) || js_is(b, JS_SYMBOL))
            return false;
        return js_to_number(a) == js_to_number(b);
    }
}

bool js_is_instance(js_value value, js_value constructor)
{
    if (!js_is(constructor, JS_OBJECT))
        js_throw(JS_TYPE_ERROR, "the right side of instanceof is no function");
    js_value special = js_get_property(constructor, (js_value)JS_SYMBOL << 48 |
                                                    (js_value)js.has_instance);
    if (js_is_function(special))
        return js_to_boolean(js_call(special, constructor, &value, 1));
    if (!js_is_function(constructor))
        js_throw(JS_TYPE_ERROR, "the right side of instanceof is no function");
    if (js_as_object(constructor)->class == CLASS_BOUND)
        return js_is_instance(value, js_from_object(js_as_object(constructor)->target));
    js_value prototype = js_get_atom(constructor, js.names.prototype);
    if (!js_is(value, JS_OBJECT))
        return false;
    for (const struct js_object *object = js_as_object(value)->prototype; object;
         object = object->prototype) {
        if (js_from_object(object) == prototype)
            return true;
    }
    return false;
}

/* --- For the host ----------------------------------------------------------------------------- */

js_value js_get(js_value object, const char *name)
{
    return js_get_atom(object, js_word_atom(name));
}

void js_set(js_value object, const char *name, js_value value)
{
    js_set_property(object, js_from_string(js_word_atom(name)), value, true);
}

js_value js_get_at(js_value object, uint32_t index)
{
    return js_get_property(object, js_number(index));
}

js_value js_new_object(void)
{
    return js_from_object(js_object_new(CLASS_OBJECT, js.object_prototype));
}

js_value js_new_array(void)
{
    return js_from_object(js_array_new(0));
}

void js_append(js_value array, js_value value)
{
    js_array_push(js_as_object(array), value);
}

js_value js_host_object(js_value prototype, void *data, int type)
{
    struct js_object *object = js_object_new(CLASS_HOST, js_as_object(prototype));
    object->data = data;
    object->type = type;
    return js_from_object(object);
}

js_value js_made_prototype(js_value prototype)
{
    js_value made = js_is(js.new_target, JS_OBJECT)
                        ? js_get_atom(js.new_target, js.names.prototype) : JS_UNDEFINED;
    return js_is(made, JS_OBJECT) ? made : prototype;
}

void *js_host_data(js_value value, int type)
{
    if (!js_is_class(value, CLASS_HOST) || js_as_object(value)->type != type)
        return NULL;
    return js_as_object(value)->data;
}

void js_set_names(js_value object, const struct js_names *names)
{
    js_as_object(object)->names = names;
}

bool js_has_properties(js_value object)
{
    return js_as_object(object)->count > 0;
}
