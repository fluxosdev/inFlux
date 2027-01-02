#include "engine.h"

/* Where everything starts and ends: what the host calls, and how objects get functions in C. */

struct js_engine js;

/* --- Starting and ending ------------------------------------------------------------ */

static struct js_symbol *new_symbol(const char *description)
{
    struct js_symbol *symbol = js_cell_get(KIND_SYMBOL, sizeof(*symbol));
    symbol->description = js_word_atom(description);
    return symbol;
}

static void add_names(void)
{
    js.names.empty = js_atom("", 0);
#define X(name) js.names.name = js_word_atom(#name);
    JS_ATOMS(X)
#undef X
    js.names.this_word = js_word_atom("this");
    js.names.new_target = js_word_atom("new.target");
    js.names.arguments_word = js_word_atom("arguments");
    js.names.return_word = js_word_atom("return");
    js.names.throw_word = js_word_atom("throw");
    js.names.undefined_word = js_word_atom("undefined");
    js.names.null_word = js_word_atom("null");
    js.names.true_word = js_word_atom("true");
    js.names.false_word = js_word_atom("false");
    js.names.to_string = js_word_atom("toString");
    js.names.value_of = js_word_atom("valueOf");
    js.names.proto = js_word_atom("__proto__");
    js.names.default_word = js_word_atom("default");
    js.iterator = new_symbol("Symbol.iterator");
    js.has_instance = new_symbol("Symbol.hasInstance");
    js.to_primitive = new_symbol("Symbol.toPrimitive");
    js.to_string_tag = new_symbol("Symbol.toStringTag");
    js.async_iterator = new_symbol("Symbol.asyncIterator");
    js.fields = new_symbol("fields");
}

static void add_prototypes(void)
{
    struct js_object *object = js.object_prototype = js_object_new(CLASS_OBJECT, NULL);
    js.function_prototype = js_object_new(CLASS_OBJECT, object);
    js.async_function_prototype = js_object_new(CLASS_OBJECT, js.function_prototype);
    js.generator_function_prototype = js_object_new(CLASS_OBJECT, js.function_prototype);
    js.array_prototype = js_object_new(CLASS_ARRAY, object);
    js.string_prototype = js_object_new(CLASS_OBJECT, object);
    js.number_prototype = js_object_new(CLASS_OBJECT, object);
    js.boolean_prototype = js_object_new(CLASS_OBJECT, object);
    js.symbol_prototype = js_object_new(CLASS_OBJECT, object);
    js.iterator_prototype = js_object_new(CLASS_OBJECT, object);
    js.array_iterator_prototype = js_object_new(CLASS_OBJECT, js.iterator_prototype);
    js.generator_prototype = js_object_new(CLASS_OBJECT, js.iterator_prototype);
    js.promise_prototype = js_object_new(CLASS_OBJECT, object);
    js.regexp_prototype = js_object_new(CLASS_OBJECT, object);
    for (int i = 0; i < JS_ERRORS; i++)
        js.error_prototypes[i] = js_object_new(CLASS_OBJECT,
                                               i == JS_ERROR ? object
                                                             : js.error_prototypes[JS_ERROR]);
}

void js_open(const struct js_host *host)
{
    js = (struct js_engine){ .host = *host, .limit = JS_FIRST_LIMIT, .is_open = true };
    js.new_target = js.thrown = js.array_values = JS_UNDEFINED;
    js.iterator_next = js.generator_next = JS_UNDEFINED;
    js_start_time();
    js.stack = js.top = js_memory_get(JS_STACK_VALUES * sizeof(js_value));
    js.stack_limit = js.stack + JS_STACK_VALUES;
    add_names();
    add_prototypes();
    js.global = js_object_new(CLASS_OBJECT, js.object_prototype);
    js.variables = js_object_new(CLASS_OBJECT, NULL);
    js_put_word(js.global, "globalThis", js_from_object(js.global), PROPERTY_HIDDEN);
    js_put_word(js.global, "undefined", JS_UNDEFINED, 0);
    js_add_objects();
    js_add_arrays();
    js_add_strings();
    js_add_numbers();
    js_add_dates();
    js_add_collections();
    js_add_promises();
    js_add_json();
    js_add_buffers();
    js_add_proxy();
}

void js_close(void)
{
    if (!js.is_open)
        return;
    js.is_open = false;
    js_strings_forget();
    js_jobs_free();
    js_heap_close();
    js = (struct js_engine){ 0 };
}

void js_start_time(void)
{
    js.start_time = uptime();
}

/* --- Running scripts ----------------------------------------------------------------- */

js_value js_run(const char *text, size_t length, const char *name, int line)
{
    return js_run_code(js_compile(js_source_new(text, length, name), line, false, NULL, NULL));
}

struct traced_execution {
    struct js_code *code;
    js_value result;
};

static void execute_traced(void *context)
{
    struct traced_execution *execution = context;
    execution->result = js_run_code(execution->code);
}

js_value js_run_traced(const char *text, size_t length, const char *name, int line,
                       js_phase_changed changed, void *context)
{
    struct js_code *code = js_compile(js_source_new(text, length, name), line, false, changed,
                                      context);
    struct traced_execution execution = { .code = code };
    js_value error;
    changed(JS_EXECUTE, context);
    bool ran = js_attempt(execute_traced, &execution, &error);
    changed(JS_PHASE_END, context);
    if (!ran)
        js_throw_value(error);
    return execution.result;
}

js_value js_compile_kind(const char *begin, const char *parameters, const char *text,
                         size_t length, const char *name, int line)
{
    size_t size = strlen(parameters) + length + 32;
    char *whole = js_memory_get(size);
    int start = snprintf(whole, size, "(%s(%s) {", begin, parameters);
    memcpy(whole + start, text, length);
    memcpy(whole + start + length, "\n})", 3);
    struct js_source *source = js_source_new(whole, (size_t)start + length + 3, name);
    js_memory_free(whole, size);
    return js_run_code(js_compile(source, line, true, NULL, NULL));
}

js_value js_compile_function(const char *parameters, const char *text, size_t length,
                             const char *name, int line)
{
    return js_compile_kind("function", parameters, text, length, name, line);
}

static void describe(void *context)
{
    size_t length;
    const js_value *value = context;
    struct js_builder builder = { 0 };
    js_put_string(&builder, js_string_whole(js_to_string(*value)));
    if (js_is_class(*value, CLASS_ERROR)) { /* where it was follows its name */
        js_value stack = js_get_atom(*value, js.names.stack);
        struct js_string *text = js_string_whole(js_to_string(stack));
        int64_t place = js_string_find(text, js_string_from("\n    at ", 8), 0);
        if (place >= 0)
            js_put_part(&builder, text, (size_t)place, text->length - (size_t)place);
    }
    js.host.report(js_to_text(js_from_string(js_builder_finish(&builder)), &length));
}

void js_report(js_value exception)
{
    js_value other;
    if (!js_attempt(describe, &exception, &other))
        js.host.report("there was an error that cannot be shown");
}

static const char *write_integer(char text[16], int value, char form)
{
    if (form == 'd')
        snprintf(text, 16, "%d", value);
    else
        snprintf(text, 16, "%u", (unsigned)value);
    return text;
}

/* A simple form of printf() that puts a message together. It knows %s, %.*s, %d and %u. */
void js_throw(enum js_error type, const char *format, ...)
{
    struct js_builder builder = { 0 };
    __builtin_va_list values;
    __builtin_va_start(values, format);
    for (; *format; format++) {
        char number[16];
        if (*format != '%') {
            js_put_unit(&builder, (uint8_t)*format);
            continue;
        }
        int most = -1; /* so many characters of a text that has no end */
        if (*++format == '.') {
            most = __builtin_va_arg(values, int);
            format += 2;
        }
        switch (*format) {
        case 's': {
            const char *text = __builtin_va_arg(values, const char *);
            size_t length = most < 0 ? strlen(text) : (size_t)most;
            bool is_long = length > 200;
            js_put_string(&builder, js_string_from(text, is_long ? 200 : length));
            if (is_long)
                js_put_text(&builder, "...");
            break;
        }
        case 'd':
        case 'u':
            js_put_text(&builder, write_integer(number, __builtin_va_arg(values, int), *format));
            break;
        default:
            js_put_unit(&builder, (uint8_t)*format);
        }
    }
    __builtin_va_end(values);
    js_throw_value(js_error_new(type, js_builder_finish(&builder)));
}

/* --- Functions and classes ------------------------------------------------------------- */

static js_value new_function(struct js_string *name, js_native *function, int parameters,
                             int option)
{
    struct js_object *object = js_object_new(CLASS_NATIVE, js.function_prototype);
    object->native = function;
    object->parameters = parameters;
    object->option = option;
    js_put(object, js_from_string(js.names.name), js_from_string(name), PROPERTY_CONFIGURABLE);
    return js_from_object(object);
}

js_value js_new_function(const char *name, js_native *function, int parameters, int option)
{
    return new_function(js_word_atom(name), function, parameters, option);
}

static js_value member_name(const char *name)
{
    static const struct {
        const char *name;
        struct js_symbol **symbol;
    } symbols[] = {
        { "iterator", &js.iterator }, { "hasInstance", &js.has_instance },
        { "toPrimitive", &js.to_primitive }, { "toStringTag", &js.to_string_tag },
        { "asyncIterator", &js.async_iterator },
    };
    for (size_t i = 0; name[0] == '@' && i < sizeof(symbols) / sizeof(symbols[0]); i++) {
        if (strcmp(name + 2, symbols[i].name) == 0)
            return js_from_symbol(*symbols[i].symbol);
    }
    return js_to_name(js_from_string(js_word_atom(name)));
}

void js_add_members(js_value object, const struct js_member members[], size_t count)
{
    struct js_object *target = js_as_object(object);
    for (size_t i = 0; i < count; i++) {
        const struct js_member *member = &members[i];
        js_value name = member_name(member->name);
        struct js_string *word = js_is(name, JS_STRING) ? js_as_string(name)
                                                        : js_as_symbol(name)->description;
        if (member->parameters >= 0) {
            js_put(target, name,
                   new_function(word, member->function, member->parameters, member->option),
                   PROPERTY_HIDDEN);
            continue;
        }
        js_put_accessor(target, name, new_function(word, member->function, 0, member->option),
                        false, PROPERTY_CONFIGURABLE | PROPERTY_ENUMERABLE);
        if (member->setter)
            js_put_accessor(target, name, new_function(word, member->setter, 1, member->option),
                            true, PROPERTY_CONFIGURABLE | PROPERTY_ENUMERABLE);
    }
}

JS_FUNCTION(not_for_scripts)
{
    js_throw(JS_TYPE_ERROR, "scripts cannot make such an object");
}

struct js_object *js_add_class_for(const char *name, js_native *function, int parameters,
                                   struct js_object *prototype)
{
    js_value value = js_new_function(name, function ? function : not_for_scripts, parameters, 0);
    struct js_object *constructor = js_as_object(value);
    constructor->is_constructor = true;
    js_put(constructor, js_from_string(js.names.prototype), js_from_object(prototype), 0);
    js_put(prototype, js_from_string(js.names.constructor), value, PROPERTY_HIDDEN);
    js_put_word(js.global, name, value, PROPERTY_HIDDEN);
    return constructor;
}

js_value js_add_class(const char *name, js_native *function, int parameters, js_value parent)
{
    bool has_parent = js_is(parent, JS_OBJECT);
    struct js_object *prototype = js_object_new(CLASS_OBJECT, has_parent ? js_as_object(parent)
                                                                         : js.object_prototype);
    struct js_object *constructor = js_add_class_for(name, function, parameters, prototype);
    if (has_parent) {
        js_value other = js_get_atom(parent, js.names.constructor);
        if (js_is(other, JS_OBJECT))
            constructor->prototype = js_as_object(other);
    }
    return js_from_object(prototype);
}

js_value js_global(void)
{
    return js_from_object(js.global);
}

void js_set_global_prototype(js_value prototype)
{
    js.global->prototype = js_as_object(prototype);
    js.global->fixed_prototype = true;
    js.global->prototype->fixed_prototype = true;
}
