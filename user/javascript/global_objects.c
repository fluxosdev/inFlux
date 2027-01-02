#include "engine.h"

/* Object, Function, Symbol, Boolean, Reflect and the errors. */

#define MAX_BOUND 1000

/* --- Object ------------------------------------------------------------------------- */

JS_FUNCTION(object_new)
{
    if (js_is(js.new_target, JS_OBJECT) && js_as_object(js.new_target)->class != CLASS_NATIVE)
        return js_from_object(js_make(CLASS_OBJECT, js.object_prototype));
    return js_is_nothing(arguments[0]) ? js_new_object()
                                       : js_from_object(js_to_object(arguments[0]));
}

/* Names, values, or pairs of both, as `option` says. */
JS_FUNCTION(object_list)
{
    struct js_object *object = js_to_object(arguments[0]);
    struct js_object *list = js_list_names(object, NAMES_STRINGS);
    for (uint32_t i = 0; option != YIELD_KEYS && i < list->length; i++) {
        js_value pair[2] = { list->items[i] };
        pair[1] = js_get_from(object, js_to_name(pair[0]), arguments[0]);
        list->items[i] = option == YIELD_VALUES ? pair[1] : js_from_object(js_array_from(pair, 2));
    }
    return js_from_object(list);
}

JS_FUNCTION(object_assign)
{
    js_value target = js_from_object(js_to_object(arguments[0]));
    for (int i = 1; i < count; i++) {
        if (js_is_nothing(arguments[i]))
            continue;
        struct js_object *from = js_to_object(arguments[i]);
        const struct js_object *names = js_list_names(from, NAMES_STRINGS | NAMES_SYMBOLS);
        for (uint32_t j = 0; j < names->length; j++) {
            js_value name = js_to_name(names->items[j]);
            js_set_property(target, name, js_get_from(from, name, arguments[i]), true);
        }
    }
    return target;
}

enum { CLOSE_ONLY, CLOSE_SEAL, CLOSE_FREEZE };

static bool has_items(const struct js_object *object)
{
    return object->class == CLASS_ARRAY || object->class == CLASS_ARGUMENTS;
}

/* Whether it is a #name of a class, which can be changed even if the object is frozen. */
static bool is_private(const struct js_property *property)
{
    const struct js_cell *cell = (const void *)(property->name & ~(uintptr_t)PROPERTY_FLAGS);
    return cell && cell->kind == KIND_STRING && ((const struct js_string *)cell)->is_private;
}

JS_FUNCTION(object_close)
{
    if (!js_is(arguments[0], JS_OBJECT))
        return arguments[0];
    struct js_object *object = js_proxied(js_as_object(arguments[0]));
    if (option == CLOSE_FREEZE && has_items(object)) /* see is_frozen() in objects.c */
        js_put(object, js_from_symbol(js.has_instance), JS_TRUE, 0);
    for (uint32_t i = 0; option != CLOSE_ONLY && i < object->count; i++) {
        struct js_property *property = &object->properties[i];
        if (!property->name || is_private(property))
            continue;
        property->name &= ~(uintptr_t)PROPERTY_CONFIGURABLE;
        if (option == CLOSE_FREEZE)
            property->name &= ~(uintptr_t)PROPERTY_WRITABLE;
    }
    object->is_closed = true;
    return arguments[0];
}

JS_FUNCTION(object_is_closed)
{
    if (!js_is(arguments[0], JS_OBJECT))
        return JS_TRUE;
    const struct js_object *object = js_proxied(js_as_object(arguments[0]));
    if (!object->is_closed)
        return JS_FALSE;
    for (uint32_t i = 0; option != CLOSE_ONLY && i < object->count; i++) {
        uintptr_t name = object->properties[i].name;
        if (name && !is_private(&object->properties[i]) &&
            (name & PROPERTY_CONFIGURABLE ||
             (option == CLOSE_FREEZE && name & PROPERTY_WRITABLE)))
            return JS_FALSE;
    }
    return js_boolean(option != CLOSE_FREEZE || !has_items(object) || object->length == 0 ||
                      js_find(object, js.has_instance));
}

JS_FUNCTION(object_is_extensible)
{
    return js_boolean(js_is(arguments[0], JS_OBJECT) &&
                      !js_proxied(js_as_object(arguments[0]))->is_closed);
}

JS_FUNCTION(object_get_prototype)
{
    if (js_is_class(arguments[0], CLASS_PROXY))
        return js_proxy_prototype(js_as_object(arguments[0]));
    const struct js_object *prototype = js_is(arguments[0], JS_OBJECT)
                                            ? js_as_object(arguments[0])->prototype
                                            : js_to_object(arguments[0])->prototype;
    return prototype ? js_from_object(prototype) : JS_NULL;
}

static bool set_prototype(js_value object, js_value prototype)
{
    if (!js_is(prototype, JS_OBJECT) && prototype != JS_NULL)
        js_throw(JS_TYPE_ERROR, "a prototype has to be an object or null");
    if (!js_is(object, JS_OBJECT))
        return true;
    struct js_object *target = js_as_object(object);
    struct js_object *new = prototype == JS_NULL ? NULL : js_as_object(prototype);
    if (new == target->prototype)
        return true;
    if (target->fixed_prototype)
        return false;
    if (target->is_closed)
        js_throw(JS_TYPE_ERROR, "the prototype of this object cannot be changed");
    for (const struct js_object *other = new; other; other = other->prototype) {
        if (other == target)
            js_throw(JS_TYPE_ERROR, "an object cannot be its own prototype");
    }
    target->prototype = new;
    return true;
}

JS_FUNCTION(object_set_prototype)
{
    bool changed = set_prototype(arguments[0], arguments[1]);
    if (option)
        return js_boolean(changed);
    if (!changed)
        js_throw(JS_TYPE_ERROR, "the prototype of this object cannot be changed");
    return arguments[0];
}

static js_value get_part(struct js_object *from, struct js_string *name, int *flag, int value)
{
    js_value key = js_from_string(name);
    if (!js_has(from, key))
        return JS_EMPTY;
    js_value part = js_get_from(from, key, js_from_object(from));
    if (flag) {
        flag[1] |= value;
        if (js_to_boolean(part))
            flag[0] |= value;
    }
    return part;
}

void js_read_description(js_value what, struct js_description *description)
{
    struct js_object *from = js_need_object(what);
    int flags[2] = { 0, 0 };
    get_part(from, js.names.enumerable, flags, PROPERTY_ENUMERABLE);
    get_part(from, js.names.configurable, flags, PROPERTY_CONFIGURABLE);
    get_part(from, js.names.writable, flags, PROPERTY_WRITABLE);
    description->value = get_part(from, js.names.value, NULL, 0);
    description->getter = get_part(from, js.names.get, NULL, 0);
    description->setter = get_part(from, js.names.set, NULL, 0);
    description->flags = flags[0];
    description->known = flags[1];
    bool is_accessor = description->getter != JS_EMPTY || description->setter != JS_EMPTY;
    if ((description->getter != JS_EMPTY && description->getter != JS_UNDEFINED &&
         !js_is_function(description->getter)) ||
        (description->setter != JS_EMPTY && description->setter != JS_UNDEFINED &&
         !js_is_function(description->setter)))
        js_throw(JS_TYPE_ERROR, "get and set have to be functions");
    if (is_accessor && (description->value != JS_EMPTY || flags[1] & PROPERTY_WRITABLE))
        js_throw(JS_TYPE_ERROR, "a property cannot have a value as well as get or set");
}

/* Returns false if it is not possible. */
static bool define(struct js_object *object, js_value name, js_value what)
{
    struct js_description description;
    js_read_description(what, &description);
    return js_define(object, js_to_name(name), &description);
}

/* With `option`, this is the function of Reflect, which returns whether it worked. */
JS_FUNCTION(object_define)
{
    bool is_done = define(js_need_object(arguments[0]), arguments[1], arguments[2]);
    if (option)
        return js_boolean(is_done);
    size_t length;
    if (!is_done)
        js_throw(JS_TYPE_ERROR, "\"%s\" cannot be changed",
                 js_is(arguments[1], JS_SYMBOL) ? "a symbol" : js_to_text(arguments[1], &length));
    return arguments[0];
}

static void define_all(js_value object, js_value properties)
{
    struct js_object *target = js_need_object(object), *from = js_to_object(properties);
    const struct js_object *names = js_list_names(from, NAMES_STRINGS | NAMES_SYMBOLS);
    for (uint32_t i = 0; i < names->length; i++) {
        js_value name = js_to_name(names->items[i]);
        if (!define(target, name, js_get_from(from, name, properties)))
            js_throw(JS_TYPE_ERROR, "a property cannot be changed");
    }
}

JS_FUNCTION(object_define_all)
{
    define_all(arguments[0], arguments[1]);
    return arguments[0];
}

JS_FUNCTION(object_create)
{
    if (!js_is(arguments[0], JS_OBJECT) && arguments[0] != JS_NULL)
        js_throw(JS_TYPE_ERROR, "a prototype has to be an object or null");
    js_value object = js_from_object(js_object_new(CLASS_OBJECT,
                                                   arguments[0] == JS_NULL
                                                       ? NULL : js_as_object(arguments[0])));
    if (arguments[1] != JS_UNDEFINED)
        define_all(object, arguments[1]);
    return object;
}

JS_FUNCTION(object_names)
{
    return js_from_object(js_list_names(js_to_object(arguments[0]), option));
}

js_value js_write_description(const struct js_description *description)
{
    bool is_accessor = description->getter != JS_EMPTY || description->setter != JS_EMPTY;
    const struct {
        struct js_string *name;
        int flag;
    } flags[] = { { js.names.writable, is_accessor ? 0 : PROPERTY_WRITABLE },
                  { js.names.enumerable, PROPERTY_ENUMERABLE },
                  { js.names.configurable, PROPERTY_CONFIGURABLE } };
    const struct {
        struct js_string *name;
        js_value value;
    } values[] = { { js.names.value, description->value }, { js.names.get, description->getter },
                   { js.names.set, description->setter } };
    struct js_object *result = js_object_new(CLASS_OBJECT, js.object_prototype);
    for (int i = 0; i < 3; i++) {
        if (values[i].value != JS_EMPTY)
            js_put(result, js_from_string(values[i].name), values[i].value, PROPERTY_USUAL);
    }
    for (int i = 0; i < 3; i++) {
        if (description->known & flags[i].flag)
            js_put(result, js_from_string(flags[i].name),
                   js_boolean(description->flags & flags[i].flag), PROPERTY_USUAL);
    }
    return js_from_object(result);
}

static js_value describe(struct js_object *object, js_value name)
{
    struct js_description description;
    return js_describe(object, name, &description) ? js_write_description(&description)
                                                   : JS_UNDEFINED;
}

JS_FUNCTION(object_describe)
{
    return describe(js_to_object(arguments[0]), js_to_name(arguments[1]));
}

JS_FUNCTION(object_describe_all)
{
    struct js_object *object = js_to_object(arguments[0]);
    const struct js_object *names = js_list_names(object, NAMES_STRINGS | NAMES_SYMBOLS |
                                                              NAMES_HIDDEN);
    js_value result = js_new_object();
    for (uint32_t i = 0; i < names->length; i++) {
        js_value name = js_to_name(names->items[i]);
        js_put(js_as_object(result), name, describe(object, name), PROPERTY_USUAL);
    }
    return result;
}

JS_FUNCTION(object_from_entries)
{
    js_value result = js_new_object(), state[3], item;
    js_start_iteration(arguments[0], state);
    while (js_next_iteration(state, &item)) {
        js_need_object(item);
        js_value name = js_to_name(js_get_at(item, 0));
        js_put(js_as_object(result), name, js_get_at(item, 1), PROPERTY_USUAL);
    }
    return result;
}

JS_FUNCTION(object_is)
{
    return js_boolean(js_is_identical(arguments[0], arguments[1], true));
}

JS_FUNCTION(object_has_own)
{
    struct js_description description;
    js_value object = option ? arguments[0] : self;
    js_value name = js_to_name(arguments[option]);
    return js_boolean(js_describe(js_to_object(object), name, &description));
}

JS_FUNCTION(object_group)
{
    struct js_object *result = js_object_new(CLASS_OBJECT, NULL);
    js_value state[3], item;
    js_start_iteration(arguments[0], state);
    for (uint32_t i = 0; js_next_iteration(state, &item); i++) {
        js_value values[2] = { item, js_number(i) };
        js_value name = js_to_name(js_call(arguments[1], JS_UNDEFINED, values, 2));
        js_value group = js_get_from(result, name, js_from_object(result));
        if (group == JS_UNDEFINED) {
            group = js_new_array();
            js_put(result, name, group, PROPERTY_USUAL);
        }
        js_append(group, item);
    }
    return js_from_object(result);
}

JS_FUNCTION(object_is_prototype_of)
{
    if (!js_is(arguments[0], JS_OBJECT))
        return JS_FALSE;
    for (const struct js_object *other = js_as_object(arguments[0])->prototype; other;
         other = other->prototype) {
        if (js_from_object(other) == self)
            return JS_TRUE;
    }
    return JS_FALSE;
}

JS_FUNCTION(object_is_enumerable)
{
    struct js_description description;
    return js_boolean(js_describe(js_to_object(self), js_to_name(arguments[0]), &description) &&
                      description.flags & PROPERTY_ENUMERABLE);
}

JS_FUNCTION(object_to_string)
{
    if (js_is_nothing(self))
        return js_word(self == JS_NULL ? "[object Null]" : "[object Undefined]");
    js_value tag = js_get_property(self, js_from_symbol(js.to_string_tag));
    struct js_builder builder = { 0 };
    js_put_text(&builder, "[object ");
    if (js_is(tag, JS_STRING)) {
        js_put_string(&builder, js_string_whole(js_as_string(tag)));
    } else {
        const struct js_object *object = js_to_object(self);
        js_value primitive = object->class == CLASS_PRIMITIVE ? object->primitive : JS_NULL;
        js_put_text(&builder,
                    js_is_array(self) ? "Array"
                    : object->class == CLASS_ARGUMENTS ? "Arguments"
                    : object->class == CLASS_ERROR ? "Error"
                    : object->class == CLASS_DATE ? "Date"
                    : object->class == CLASS_REGEXP ? "RegExp"
                    : js_is_function(js_from_object(object)) ? "Function"
                    : js_is_number(primitive) ? "Number"
                    : js_is(primitive, JS_STRING) ? "String"
                    : primitive == JS_TRUE || primitive == JS_FALSE ? "Boolean" : "Object");
    }
    js_put_text(&builder, "]");
    return js_from_string(js_builder_finish(&builder));
}

JS_FUNCTION(object_to_locale_string)
{
    return js_call(js_get_atom(self, js.names.to_string), self, NULL, 0);
}

JS_FUNCTION(object_value_of)
{
    return js_from_object(js_to_object(self));
}

JS_FUNCTION(object_read_proto)
{
    js_value object = js_from_object(js_to_object(self));
    return object_get_prototype(JS_UNDEFINED, &object, 1, 0);
}

JS_FUNCTION(object_write_proto)
{
    if ((js_is(arguments[0], JS_OBJECT) || arguments[0] == JS_NULL) &&
        !set_prototype(self, arguments[0]))
        js_throw(JS_TYPE_ERROR, "the prototype of this object cannot be changed");
    return JS_UNDEFINED;
}

static void add_object(void)
{
    static const struct js_member functions[] = {
        { "keys", object_list, 1, YIELD_KEYS },
        { "values", object_list, 1, YIELD_VALUES },
        { "entries", object_list, 1, YIELD_BOTH },
        { "assign", object_assign, 2 },
        { "freeze", object_close, 1, CLOSE_FREEZE },
        { "seal", object_close, 1, CLOSE_SEAL },
        { "preventExtensions", object_close, 1, CLOSE_ONLY },
        { "isFrozen", object_is_closed, 1, CLOSE_FREEZE },
        { "isSealed", object_is_closed, 1, CLOSE_SEAL },
        { "isExtensible", object_is_extensible, 1 },
        { "getPrototypeOf", object_get_prototype, 1 },
        { "setPrototypeOf", object_set_prototype, 2 },
        { "create", object_create, 2 },
        { "defineProperty", object_define, 3 },
        { "defineProperties", object_define_all, 2 },
        { "getOwnPropertyNames", object_names, 1, NAMES_STRINGS | NAMES_HIDDEN },
        { "getOwnPropertySymbols", object_names, 1, NAMES_SYMBOLS | NAMES_HIDDEN },
        { "getOwnPropertyDescriptor", object_describe, 2 },
        { "getOwnPropertyDescriptors", object_describe_all, 1 },
        { "fromEntries", object_from_entries, 1 },
        { "is", object_is, 2 },
        { "hasOwn", object_has_own, 2, 1 },
        { "groupBy", object_group, 2 },
    };
    static const struct js_member members[] = {
        { "hasOwnProperty", object_has_own, 1 },
        { "isPrototypeOf", object_is_prototype_of, 1 },
        { "propertyIsEnumerable", object_is_enumerable, 1 },
        { "toString", object_to_string, 0 },
        { "toLocaleString", object_to_locale_string, 0 },
        { "valueOf", object_value_of, 0 },
    };
    struct js_object *constructor = js_add_class_for("Object", object_new, 1, js.object_prototype);
    js_value prototype = js_from_object(js.object_prototype);
    JS_ADD_MEMBERS(js_from_object(constructor), functions);
    JS_ADD_MEMBERS(prototype, members);
    js_value proto = js_from_string(js.names.proto);
    js_put_accessor(js.object_prototype, proto,
                    js_new_function("__proto__", object_read_proto, 0, 0), false,
                    PROPERTY_CONFIGURABLE);
    js_put_accessor(js.object_prototype, proto,
                    js_new_function("__proto__", object_write_proto, 1, 0), true,
                    PROPERTY_CONFIGURABLE);
}

/* --- Function --------------------------------------------------------------------------- */

js_value js_bind(js_value function, js_value self, const js_value arguments[], int count)
{
    if (!js_is_function(function))
        js_throw(JS_TYPE_ERROR, "this is no function");
    if (count > MAX_BOUND)
        js_throw(JS_RANGE_ERROR, "too many arguments");
    struct js_object *target = js_as_object(function);
    struct js_object *bound = js_object_new(CLASS_BOUND, target->prototype);
    bound->bound = js_memory_get(((size_t)count + 1) * sizeof(js_value));
    bound->target = target;
    bound->bound_count = (uint32_t)count;
    bound->is_constructor = target->is_constructor;
    bound->bound[0] = self;
    if (count > 0)
        memcpy(bound->bound + 1, arguments, (size_t)count * sizeof(js_value));
    return js_from_object(bound);
}

JS_FUNCTION(function_bind)
{
    return js_bind(self, arguments[0], arguments + 1, count > 0 ? count - 1 : 0);
}

JS_FUNCTION(function_call)
{
    return js_call(self, arguments[0], arguments + 1, count > 0 ? count - 1 : 0);
}

/* The values of something like an array, to use them as arguments. */
static struct js_object *list_arguments(js_value list)
{
    if (js_is_nothing(list))
        return js_array_new(0);
    struct js_object *from = js_need_object(list), *values = js_array_new(0);
    uint32_t length = js_to_length(js_get_atom(list, js.names.length));
    if (length > JS_STACK_VALUES)
        js_throw(JS_RANGE_ERROR, "too many arguments");
    for (uint32_t i = 0; i < length; i++)
        js_array_push(values, js_get_from(from, js_number(i), list));
    return values;
}

/* With `option`, this is Reflect.apply(). */
JS_FUNCTION(function_apply)
{
    js_value function = option ? arguments[0] : self;
    const struct js_object *values = list_arguments(arguments[option + 1]);
    return js_call(function, arguments[option], values->items, (int)values->length);
}

JS_FUNCTION(reflect_construct)
{
    const struct js_object *values = list_arguments(arguments[1]);
    return js_construct(arguments[0], values->items, (int)values->length,
                        count > 2 ? arguments[2] : arguments[0]);
}

JS_FUNCTION(function_to_string)
{
    if (!js_is_function(self))
        js_throw(JS_TYPE_ERROR, "this is no function");
    const struct js_object *function = js_as_object(self);
    if (function->class == CLASS_FUNCTION)
        return js_text(function->code->source->text + function->code->start,
                       function->code->end - function->code->start);
    struct js_builder builder = { 0 };
    js_put_text(&builder, "function ");
    js_put_string(&builder, js_string_whole(js_to_string(js_get_atom(self, js.names.name))));
    js_put_text(&builder, "() { [native code] }");
    return js_from_string(js_builder_finish(&builder));
}

JS_FUNCTION(function_name)
{
    if (js_is_class(self, CLASS_BOUND)) {
        js_value name = js_get_atom(js_from_object(js_as_object(self)->target), js.names.name);
        return js_from_string(js_string_join(js_string_from("bound ", 6), js_to_string(name)));
    }
    if (!js_is_class(self, CLASS_FUNCTION) || !js_as_object(self)->code->name)
        return js_from_string(js.names.empty);
    struct js_string *name = js_as_object(self)->code->name;
    if (name->is_private) { /* scripts only get the text of it */
        struct js_string *copy = js_string_new(name->length, name->is_wide);
        memcpy(copy->bytes, name->bytes, (size_t)name->length << name->is_wide);
        name = copy;
    }
    return js_from_string(name);
}

JS_FUNCTION(function_length)
{
    if (!js_is_function(self))
        return js_number(0);
    const struct js_object *function = js_as_object(self);
    if (function->class == CLASS_BOUND) {
        double length = js_to_number(js_get_atom(js_from_object(function->target),
                                                 js.names.length)) - function->bound_count;
        return js_number(length < 0 ? 0 : length);
    }
    return js_number(function->class == CLASS_FUNCTION ? function->code->length
                                                       : function->parameters);
}

enum { MAKE_FUNCTION, MAKE_ASYNC, MAKE_GENERATOR };

/* `option` says which kind of function. */
JS_FUNCTION(function_new)
{
    static const char *const starts[] = { "function", "async function", "function*" };
    struct js_builder builder = { 0 };
    size_t length;
    for (int i = 0; i + 1 < count; i++) {
        if (i > 0)
            js_put_text(&builder, ",");
        js_put_string(&builder, js_string_whole(js_to_string(arguments[i])));
    }
    js_value parameters = js_from_string(js_builder_finish(&builder));
    js_value body = count > 0 ? js_from_string(js_to_string(arguments[count - 1]))
                              : js_from_string(js.names.empty);
    const char *text = js_to_text(body, &length);
    size_t ignored;
    return js_compile_kind(starts[option], js_to_text(parameters, &ignored), text, length,
                           "Function", 1);
}

/* This only knows what is at the top of scripts, and not the variables of the function that uses
 * it. */
JS_FUNCTION(evaluate)
{
    size_t length;
    if (!js_is(arguments[0], JS_STRING))
        return arguments[0];
    const char *text = js_to_text(arguments[0], &length);
    return js_run(text, length, "eval", 1);
}

/* The classes of other functions, which are only found as the constructor of one. */
static void add_function_kind(const char *name, int kind, struct js_object *prototype)
{
    js_value constructor = js_new_function(name, function_new, 1, kind);
    js_as_object(constructor)->is_constructor = true;
    js_put(js_as_object(constructor), js_from_string(js.names.prototype),
           js_from_object(prototype), 0);
    js_put(prototype, js_from_string(js.names.constructor), constructor, PROPERTY_CONFIGURABLE);
    js_put(prototype, js_from_symbol(js.to_string_tag), js_word(name), PROPERTY_CONFIGURABLE);
}

static void add_function(void)
{
    static const struct js_member members[] = {
        { "bind", function_bind, 1 },
        { "call", function_call, 1 },
        { "apply", function_apply, 2 },
        { "toString", function_to_string, 0 },
    };
    js_add_class_for("Function", function_new, 1, js.function_prototype);
    JS_ADD_MEMBERS(js_from_object(js.function_prototype), members);
    js_put_accessor(js.function_prototype, js_from_string(js.names.name),
                    js_new_function("name", function_name, 0, 0), false, PROPERTY_CONFIGURABLE);
    js_put_accessor(js.function_prototype, js_from_string(js.names.length),
                    js_new_function("length", function_length, 0, 0), false,
                    PROPERTY_CONFIGURABLE);
    add_function_kind("AsyncFunction", MAKE_ASYNC, js.async_function_prototype);
    add_function_kind("GeneratorFunction", MAKE_GENERATOR, js.generator_function_prototype);
    js_put_word(js.global, "eval", js_new_function("eval", evaluate, 1, 0), PROPERTY_HIDDEN);
}

/* --- Reflect ------------------------------------------------------------------------------- */

JS_FUNCTION(reflect_get)
{
    struct js_object *object = js_need_object(arguments[0]);
    return js_get_from(object, js_to_name(arguments[1]), count > 2 ? arguments[2] : arguments[0]);
}

JS_FUNCTION(reflect_set)
{
    struct js_object *object = js_need_object(arguments[0]);
    return js_boolean(js_set_from(object, js_to_name(arguments[1]), arguments[2],
                                  count > 3 ? arguments[3] : arguments[0]));
}

JS_FUNCTION(reflect_has)
{
    return js_boolean(js_has(js_need_object(arguments[0]), js_to_name(arguments[1])));
}

JS_FUNCTION(reflect_delete)
{
    return js_boolean(js_delete(js_need_object(arguments[0]), js_to_name(arguments[1])));
}

static void add_reflect(void)
{
    static const struct js_member functions[] = {
        { "get", reflect_get, 2 },
        { "set", reflect_set, 3 },
        { "has", reflect_has, 2 },
        { "deleteProperty", reflect_delete, 2 },
        { "ownKeys", object_names, 1, NAMES_STRINGS | NAMES_SYMBOLS | NAMES_HIDDEN },
        { "apply", function_apply, 3, 1 },
        { "construct", reflect_construct, 2 },
        { "getPrototypeOf", object_get_prototype, 1 },
        { "setPrototypeOf", object_set_prototype, 2, 1 },
        { "defineProperty", object_define, 3, 1 },
        { "getOwnPropertyDescriptor", object_describe, 2 },
        { "isExtensible", object_is_extensible, 1 },
    };
    js_value reflect = js_new_object();
    JS_ADD_MEMBERS(reflect, functions);
    js_put_word(js.global, "Reflect", reflect, PROPERTY_HIDDEN);
}

/* --- Symbol and Boolean ---------------------------------------------------------------------- */

static js_value need_primitive(js_value value, enum js_type type)
{
    if (js_is_class(value, CLASS_PRIMITIVE))
        value = js_as_object(value)->primitive;
    if (!js_is(value, type) || (type == JS_SPECIAL && js_is_nothing(value)))
        js_throw(JS_TYPE_ERROR, "the value is of the wrong type");
    return value;
}

JS_FUNCTION(symbol_new)
{
    if (js.new_target != JS_UNDEFINED)
        js_throw(JS_TYPE_ERROR, "Symbol cannot be used with new");
    struct js_string *description = arguments[0] == JS_UNDEFINED ? NULL
                                                                 : js_to_string(arguments[0]);
    struct js_symbol *symbol = js_cell_get(KIND_SYMBOL, sizeof(*symbol));
    symbol->description = description;
    return js_from_symbol(symbol);
}

/* The symbols that all scripts can get with a name are in an object that `self` is bound to. */
JS_FUNCTION(symbol_for)
{
    js_value name = js_from_string(js_atom_from(js_to_string(arguments[0])));
    struct js_object *known = js_as_object(self);
    const struct js_property *property = js_find(known, js_address(name));
    if (property)
        return property->value;
    js_value symbol = symbol_new(JS_UNDEFINED, arguments, 1, 0);
    js_put(known, name, symbol, PROPERTY_USUAL);
    return symbol;
}

JS_FUNCTION(symbol_key_for)
{
    const struct js_object *known = js_as_object(self);
    for (uint32_t i = 0; i < known->count; i++) {
        if (known->properties[i].value == arguments[0])
            return js_from_string((void *)(known->properties[i].name &
                                           ~(uintptr_t)PROPERTY_FLAGS));
    }
    return JS_UNDEFINED;
}

JS_FUNCTION(symbol_to_string)
{
    const struct js_symbol *symbol = js_as_symbol(need_primitive(self, JS_SYMBOL));
    struct js_builder builder = { 0 };
    js_put_text(&builder, "Symbol(");
    if (symbol->description)
        js_put_string(&builder, js_string_whole(symbol->description));
    js_put_text(&builder, ")");
    return js_from_string(js_builder_finish(&builder));
}

JS_FUNCTION(symbol_description)
{
    struct js_string *description = js_as_symbol(need_primitive(self, JS_SYMBOL))->description;
    return description ? js_from_string(description) : JS_UNDEFINED;
}

/* `option` is the type. */
JS_FUNCTION(primitive_value_of)
{
    return need_primitive(self, (enum js_type)option);
}

JS_FUNCTION(boolean_new)
{
    js_value value = js_boolean(js_to_boolean(arguments[0]));
    if (js.new_target == JS_UNDEFINED)
        return value;
    struct js_object *object = js_make(CLASS_PRIMITIVE, js.boolean_prototype);
    object->primitive = value;
    return js_from_object(object);
}

JS_FUNCTION(boolean_to_string)
{
    return js_from_string(js_to_string(need_primitive(self, JS_SPECIAL)));
}

static void add_primitives(void)
{
    static const struct js_member symbol_members[] = {
        { "toString", symbol_to_string, 0 },
        { "valueOf", primitive_value_of, 0, JS_SYMBOL },
        { "description", symbol_description, -1 },
    };
    static const struct js_member boolean_members[] = {
        { "toString", boolean_to_string, 0 },
        { "valueOf", primitive_value_of, 0, JS_SPECIAL },
    };
    struct js_object *constructor = js_add_class_for("Symbol", symbol_new, 0, js.symbol_prototype);
    JS_ADD_MEMBERS(js_from_object(js.symbol_prototype), symbol_members);
    const struct {
        const char *name;
        const struct js_symbol *symbol;
    } symbols[] = {
        { "iterator", js.iterator }, { "asyncIterator", js.async_iterator },
        { "hasInstance", js.has_instance }, { "toPrimitive", js.to_primitive },
        { "toStringTag", js.to_string_tag },
    };
    for (size_t i = 0; i < sizeof(symbols) / sizeof(symbols[0]); i++)
        js_put_word(constructor, symbols[i].name, js_from_symbol(symbols[i].symbol), 0);
    js_value known = js_from_object(js_object_new(CLASS_OBJECT, NULL));
    js_put_word(constructor, "for",
                js_bind(js_new_function("for", symbol_for, 1, 0), known, NULL, 0),
                PROPERTY_HIDDEN);
    js_put_word(constructor, "keyFor",
                js_bind(js_new_function("keyFor", symbol_key_for, 1, 0), known, NULL, 0),
                PROPERTY_HIDDEN);

    js_add_class_for("Boolean", boolean_new, 1, js.boolean_prototype);
    JS_ADD_MEMBERS(js_from_object(js.boolean_prototype), boolean_members);
}

/* --- Errors ----------------------------------------------------------------------------------- */

static struct js_string *describe_error(js_value error)
{
    js_value name = js_get_atom(error, js.names.name);
    js_value message = js_get_atom(error, js.names.message);
    struct js_string *first = name == JS_UNDEFINED ? js_word_atom("Error") : js_to_string(name);
    struct js_string *second = message == JS_UNDEFINED ? js.names.empty : js_to_string(message);
    struct js_builder builder = { 0 };
    js_put_string(&builder, js_string_whole(first));
    if (first->length > 0 && second->length > 0)
        js_put_text(&builder, ": ");
    js_put_string(&builder, js_string_whole(second));
    return js_builder_finish(&builder);
}

static void finish_error(struct js_object *error, struct js_string *message)
{
    if (message)
        js_put(error, js_from_string(js.names.message), js_from_string(message), PROPERTY_HIDDEN);
    struct js_builder builder = { 0 };
    js_put_string(&builder, describe_error(js_from_object(error)));
    js_describe_place(&builder);
    js_put(error, js_from_string(js.names.stack), js_from_string(js_builder_finish(&builder)),
           PROPERTY_HIDDEN);
}

js_value js_error_new(enum js_error type, struct js_string *message)
{
    struct js_object *error = js_object_new(CLASS_ERROR, js.error_prototypes[type]);
    finish_error(error, message);
    return js_from_object(error);
}

/* `option` is the type. */
JS_FUNCTION(error_new)
{
    struct js_object *error = js_make(CLASS_ERROR, js.error_prototypes[option]);
    finish_error(error, arguments[0] == JS_UNDEFINED ? NULL : js_to_string(arguments[0]));
    js_value cause = js_from_string(js.names.cause);
    if (js_is(arguments[1], JS_OBJECT) && js_has(js_as_object(arguments[1]), cause))
        js_put(error, cause, js_get_property(arguments[1], cause), PROPERTY_HIDDEN);
    return js_from_object(error);
}

JS_FUNCTION(aggregate_error_new)
{
    struct js_object *error = js_make(CLASS_ERROR, js.error_prototypes[JS_ERROR]);
    js_value errors = js_new_array(), state[3], item;
    js_start_iteration(arguments[0], state);
    while (js_next_iteration(state, &item))
        js_append(errors, item);
    finish_error(error, arguments[1] == JS_UNDEFINED ? NULL : js_to_string(arguments[1]));
    js_put(error, js_from_string(js.names.errors), errors, PROPERTY_HIDDEN);
    return js_from_object(error);
}

JS_FUNCTION(error_to_string)
{
    js_need_object(self);
    return js_from_string(describe_error(self));
}

JS_FUNCTION(error_capture)
{
    if (js_is(arguments[0], JS_OBJECT))
        finish_error(js_as_object(arguments[0]), NULL);
    return JS_UNDEFINED;
}

static void name_error(struct js_object *prototype, const char *name)
{
    js_put(prototype, js_from_string(js.names.name), js_word(name), PROPERTY_HIDDEN);
    js_put(prototype, js_from_string(js.names.message), js_from_string(js.names.empty),
           PROPERTY_HIDDEN);
}

static void add_errors(void)
{
    static const char *const names[JS_ERRORS] = { "Error", "TypeError", "RangeError",
                                                  "SyntaxError", "ReferenceError" };
    struct js_object *first = NULL;
    for (int i = 0; i < JS_ERRORS; i++) {
        struct js_object *constructor = js_add_class_for(names[i], error_new, 2,
                                                         js.error_prototypes[i]);
        constructor->option = i;
        name_error(js.error_prototypes[i], names[i]);
        if (i == 0)
            first = constructor;
        else
            constructor->prototype = first;
    }
    js_value parent = js_from_object(js.error_prototypes[JS_ERROR]);
    name_error(js_as_object(js_add_class("EvalError", error_new, 2, parent)), "EvalError");
    name_error(js_as_object(js_add_class("URIError", error_new, 2, parent)), "URIError");
    name_error(js_as_object(js_add_class("AggregateError", aggregate_error_new, 3, parent)),
               "AggregateError");
    js_put_word(js.error_prototypes[JS_ERROR], "toString",
                js_new_function("toString", error_to_string, 0, 0), PROPERTY_HIDDEN);
    js_put_word(first, "captureStackTrace",
                js_new_function("captureStackTrace", error_capture, 1, 0), PROPERTY_HIDDEN);
}

void js_add_objects(void)
{
    add_object();
    add_function();
    add_reflect();
    add_primitives();
    add_errors();
}
