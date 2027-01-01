#include "engine.h"

/*
 * Proxy: an object that stands for another one, its target. What is done with it goes to functions
 * of a handler if that has them, and otherwise to the target. Private names of classes, which start
 * with a '#', always go to the target.
 */

/* The function of the handler for something, or undefined. */
static js_value trap_of(const struct js_object *proxy, const char *what)
{
    js_check_stack();
    if (!proxy->handler)
        js_throw(JS_TYPE_ERROR, "the proxy has been revoked");
    js_value trap = js_get(js_from_object(proxy->handler), what);
    if (js_is_nothing(trap))
        return JS_UNDEFINED;
    if (!js_is_function(trap))
        js_throw(JS_TYPE_ERROR, "\"%s\" of the handler is no function", what);
    return trap;
}

static js_value trap_for_name(const struct js_object *proxy, const char *what, js_value name)
{
    if (js_is(name, JS_STRING) && js_as_string(name)->length > 0 &&
        js_unit(js_as_string(name), 0) == '#')
        return JS_UNDEFINED;
    return trap_of(proxy, what);
}

/* Call it with the target and up to three other values. Names are never numbers for scripts. */
static js_value use(const struct js_object *proxy, js_value trap, js_value name, js_value b,
                    js_value c, int count)
{
    if (js_is_number(name))
        name = js_from_string(js_to_string(name));
    js_value values[4] = { js_from_object(proxy->proxied), name, b, c };
    return js_call(trap, js_from_object(proxy->handler), values, count);
}

struct js_object *js_proxied(struct js_object *object)
{
    while (object->class == CLASS_PROXY)
        object = object->proxied;
    return object;
}

bool js_is_array(js_value value)
{
    return js_is(value, JS_OBJECT) && js_proxied(js_as_object(value))->class == CLASS_ARRAY;
}

js_value js_proxy_get(struct js_object *proxy, js_value name, js_value self)
{
    js_value trap = trap_for_name(proxy, "get", name);
    return trap == JS_UNDEFINED ? js_get_from(proxy->proxied, name, self)
                                : use(proxy, trap, name, self, JS_UNDEFINED, 3);
}

bool js_proxy_set(struct js_object *proxy, js_value name, js_value value, js_value self)
{
    js_value trap = trap_for_name(proxy, "set", name);
    return trap == JS_UNDEFINED ? js_set_from(proxy->proxied, name, value, self)
                                : js_to_boolean(use(proxy, trap, name, value, self, 4));
}

bool js_proxy_has(struct js_object *proxy, js_value name)
{
    js_value trap = trap_for_name(proxy, "has", name);
    return trap == JS_UNDEFINED ? js_has(proxy->proxied, name)
                                : js_to_boolean(use(proxy, trap, name, JS_UNDEFINED, JS_UNDEFINED,
                                                    2));
}

bool js_proxy_delete(struct js_object *proxy, js_value name)
{
    js_value trap = trap_for_name(proxy, "deleteProperty", name);
    return trap == JS_UNDEFINED ? js_delete(proxy->proxied, name)
                                : js_to_boolean(use(proxy, trap, name, JS_UNDEFINED, JS_UNDEFINED,
                                                    2));
}

bool js_proxy_describe(struct js_object *proxy, js_value name, struct js_description *description)
{
    js_value trap = trap_for_name(proxy, "getOwnPropertyDescriptor", name);
    if (trap == JS_UNDEFINED)
        return js_describe(proxy->proxied, name, description);
    js_value result = use(proxy, trap, name, JS_UNDEFINED, JS_UNDEFINED, 2);
    if (result == JS_UNDEFINED)
        return false;
    js_read_description(result, description);
    if (description->value == JS_EMPTY && description->getter == JS_EMPTY &&
        description->setter == JS_EMPTY)
        description->value = JS_UNDEFINED;
    description->known = PROPERTY_USUAL;
    return true;
}

bool js_proxy_define(struct js_object *proxy, js_value name,
                     const struct js_description *description)
{
    js_value trap = trap_for_name(proxy, "defineProperty", name);
    if (trap == JS_UNDEFINED)
        return js_define(proxy->proxied, name, description);
    return js_to_boolean(use(proxy, trap, name, js_write_description(description), JS_UNDEFINED,
                             3));
}

struct js_object *js_proxy_names(struct js_object *proxy, int which)
{
    js_value trap = trap_of(proxy, "ownKeys");
    struct js_object *names = js_array_new(0);
    const struct js_object *all =
        trap == JS_UNDEFINED
            ? js_list_names(proxy->proxied, NAMES_STRINGS | NAMES_SYMBOLS | NAMES_HIDDEN)
            : js_need_object(use(proxy, trap, JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED, 1));
    uint32_t count = js_to_length(js_get_atom(js_from_object(all), js.names.length));
    for (uint32_t i = 0; i < count; i++) {
        js_value name = js_get_at(js_from_object(all), i);
        struct js_description description;
        js_check_time();
        if (!(which & (js_is(name, JS_SYMBOL) ? NAMES_SYMBOLS : NAMES_STRINGS)))
            continue;
        if (which & NAMES_HIDDEN || (js_proxy_describe(proxy, js_to_name(name), &description) &&
                                     description.flags & PROPERTY_ENUMERABLE))
            js_array_push(names, name);
    }
    return names;
}

js_value js_proxy_prototype(const struct js_object *proxy)
{
    js_value trap = trap_of(proxy, "getPrototypeOf");
    if (trap != JS_UNDEFINED)
        return use(proxy, trap, JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED, 1);
    const struct js_object *target = proxy->proxied;
    if (target->class == CLASS_PROXY)
        return js_proxy_prototype(target);
    return target->prototype ? js_from_object(target->prototype) : JS_NULL;
}

/* `new_target` is JS_UNDEFINED if it is called without `new`. */
js_value js_proxy_call(const struct js_object *proxy, js_value self, const js_value arguments[],
                       int count, js_value new_target)
{
    bool is_new = new_target != JS_UNDEFINED;
    js_value trap = trap_of(proxy, is_new ? "construct" : "apply");
    js_value target = js_from_object(proxy->proxied);
    if (trap == JS_UNDEFINED) {
        if (!is_new)
            return js_call(target, self, arguments, count);
        return js_construct(target, arguments, count,
                            new_target == js_from_object(proxy) ? target : new_target);
    }
    js_value array = js_from_object(js_array_from(arguments, (uint32_t)count));
    if (!is_new)
        return use(proxy, trap, self, array, JS_UNDEFINED, 3);
    return js_from_object(js_need_object(use(proxy, trap, array, new_target, JS_UNDEFINED, 3)));
}

/* --- What scripts see ------------------------------------------------------------------ */

static js_value new_proxy(const js_value arguments[])
{
    struct js_object *target = js_need_object(arguments[0]);
    struct js_object *handler = js_need_object(arguments[1]);
    struct js_object *proxy = js_object_new(CLASS_PROXY, target->prototype);
    proxy->is_constructor = target->is_constructor;
    proxy->proxied = target;
    proxy->handler = handler;
    return js_from_object(proxy);
}

JS_FUNCTION(proxy_new)
{
    if (js.new_target == JS_UNDEFINED)
        js_throw(JS_TYPE_ERROR, "a Proxy has to be made with new");
    return new_proxy(arguments);
}

/* `self` is what js_bind() has been given: the proxy. */
JS_FUNCTION(proxy_end)
{
    js_as_object(self)->handler = NULL;
    return JS_UNDEFINED;
}

JS_FUNCTION(proxy_revocable)
{
    js_value result = js_new_object(), proxy = new_proxy(arguments);
    js_set(result, "proxy", proxy);
    js_set(result, "revoke", js_bind(js_new_function("", proxy_end, 0, 0), proxy, NULL, 0));
    return result;
}

void js_add_proxy(void)
{
    js_value proxy = js_new_function("Proxy", proxy_new, 2, 0);
    js_as_object(proxy)->is_constructor = true;
    js_set(proxy, "revocable", js_new_function("revocable", proxy_revocable, 2, 0));
    js_put_word(js.global, "Proxy", proxy, PROPERTY_HIDDEN);
}
