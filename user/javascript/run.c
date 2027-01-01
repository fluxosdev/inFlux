#include "instructions.h"
#include "engine.h"

/*
 * Running the instructions that compiler.c has made. All functions of a script share one stack. For
 * each call there are:
 *
 *   this, the function, and the arguments    which the one who calls has put there
 *   struct js_frame                          what has to be remembered about the call
 *   the slots                                parameters and variables
 *   values                                   what instructions work with
 *
 * So a call from one function of a script to another needs nothing of the stack of C. If there is
 * an exception, the values are searched from the top for a marker that says where it is caught.
 */

#define STACK_MARGIN 0x10 /* for what is put there without asking, and the parameters for C */
#define MIN_C_STACK  0x8000

struct js_frame {
    struct js_frame *outer;
    struct js_object *function;
    struct js_code *code;
    const uint8_t *at; /* the instruction */
    js_value *arguments;
    js_value self;
    js_value new_target; /* or JS_UNDEFINED if it has not been called with `new` */
    struct js_object *generator; /* or NULL */
    int argument_count;
    bool is_entry; /* called from C */
};

/* Markers. The lowest 32 bits are a position among the instructions. */
enum marker {
    MARK_CATCH,
    MARK_FINALLY,
    MARK_ITERATOR, /* above an iterator, which has to know if it is left early */
    MARK_ITERATOR_DONE,
    MARK_WAY_BACK,
    MARK_LEAVING,  /* as an exception: a generator is left for good */
};

static inline js_value marker(enum marker type, uint32_t position)
{
    return (js_value)JS_MARKER << 48 | (js_value)type << 40 | position;
}

static inline enum marker marker_type(js_value value)
{
    return (enum marker)(value >> 40 & 0xFF);
}

static inline js_value *slots_of(struct js_frame *frame)
{
    return (js_value *)(frame + 1);
}

/* --- Limits --------------------------------------------------------------------------- */

void js_check_stack(void)
{
    if ((char *)__builtin_frame_address(0) < js.host.stack_start + MIN_C_STACK)
        js_throw(JS_RANGE_ERROR, "too many calls inside of each other");
}

static void need_stack(const js_value *top, size_t count)
{
    if (top + count + STACK_MARGIN > js.stack_limit)
        js_throw(JS_RANGE_ERROR, "too many calls inside of each other");
}

void js_check_time(void)
{
    if (++js.ticks % 0x1000 == 0 && uptime() - js.start_time > (uint64_t)js.host.time_limit)
        js.host.fail(JS_NO_TIME);
}

void js_stack_mark(void)
{
    js_mark_words(js.stack, js.top);
}

/* --- Exceptions -------------------------------------------------------------------------- */

__attribute__((noinline)) _Noreturn void js_throw_value(js_value value)
{
    js.thrown = value;
    if (!js.attempt) /* this only happens if the host calls something without js_attempt() */
        js.host.fail(JS_NO_MEMORY);
    __builtin_longjmp(js.attempt->way_out, 1);
}

bool js_attempt(void (*work)(void *context), void *context, js_value *exception)
{
    struct js_attempt attempt = { .outer = js.attempt, .frame = js.frame, .top = js.top };
    js_value new_target = js.new_target;
    js.attempt = &attempt;
    if (__builtin_setjmp(attempt.way_out)) {
        struct js_attempt *this = js.attempt;
        js.attempt = this->outer;
        js.frame = this->frame;
        js.top = this->top;
        *exception = js.thrown;
        js.thrown = JS_UNDEFINED;
        return false;
    }
    work(context);
    js.attempt = attempt.outer;
    js.new_target = new_target;
    return true;
}

static int line_of(const struct js_frame *frame)
{
    const struct js_code *code = frame->code;
    uint32_t position = (uint32_t)(frame->at - code->instructions), line = 0;
    for (uint32_t i = 0; i < code->line_count && code->lines[i] <= position; i += 2)
        line = code->lines[i + 1];
    return (int)line;
}

void js_describe_place(struct js_builder *builder)
{
    int count = 0;
    for (const struct js_frame *frame = js.frame; frame && count < 10; frame = frame->outer) {
        char line[24];
        js_put_text(builder, "\n    at ");
        if (frame->code->name && frame->code->name->length > 0) {
            js_put_string(builder, js_string_whole(frame->code->name));
            js_put_text(builder, " ");
        }
        js_put_text(builder, "(");
        js_put_string(builder, js_string_from(frame->code->source->name,
                                              strlen(frame->code->source->name)));
        snprintf(line, sizeof(line), ":%d)", line_of(frame));
        js_put_text(builder, line);
        count++;
    }
}

/* --- Calls ------------------------------------------------------------------------------------ */

static js_value run(struct js_frame *entry, bool has_thrown);

/* A new object for a constructor. */
static js_value new_self(js_value target)
{
    js_value prototype = js_get_atom(target, js.names.prototype);
    return js_from_object(js_object_new(CLASS_OBJECT, js_is(prototype, JS_OBJECT)
                                                          ? js_as_object(prototype)
                                                          : js.object_prototype));
}

/* Give an object the properties that are written in the class itself. */
static void start_fields(struct js_object *constructor, js_value object)
{
    const struct js_property *property = js_find(constructor, js.fields);
    if (!property)
        return;
    const struct js_object *fields = js_as_object(property->value);
    for (uint32_t i = 0; i + 1 < fields->length; i += 2) {
        js_value value = fields->items[i + 1];
        if (value != JS_UNDEFINED)
            value = js_call(value, object, NULL, 0);
        js_put(js_as_object(object), fields->items[i], value, PROPERTY_USUAL);
    }
}

/* Start a function of a script. Its arguments are at the top of the stack. */
static struct js_frame *open_frame(struct js_object *function, js_value self,
                                   js_value *arguments, int count, js_value new_target)
{
    struct js_code *code = function->code;
    struct js_frame *frame = (struct js_frame *)(arguments + count);
    js_value *slots = slots_of(frame);
    need_stack(slots, (size_t)code->slot_count + (size_t)code->stack_size);
    if (new_target != JS_UNDEFINED && !code->is_derived) {
        js.top = arguments + count;
        self = new_self(new_target);
        if (code->is_class)
            start_fields(function, self);
    } else if (new_target != JS_UNDEFINED) {
        self = JS_EMPTY;
    } else if (code->is_class) {
        js_throw(JS_TYPE_ERROR, "a class can only be used with new");
    } else if (!code->is_strict && js_is_nothing(self)) {
        self = js_from_object(js.global);
    }
    *frame = (struct js_frame){
        .outer = js.frame, .function = function, .code = code, .at = code->instructions,
        .arguments = arguments, .self = self, .new_target = new_target, .argument_count = count,
    };
    for (int i = 0; i < code->slot_count; i++)
        slots[i] = i < count && i < code->parameter_count ? arguments[i] : JS_UNDEFINED;
    js.top = slots + code->slot_count;
    js.frame = frame;
    return frame;
}

bool js_is_function(js_value value)
{
    if (!js_is(value, JS_OBJECT))
        return false;
    int class = js_proxied(js_as_object(value))->class;
    return class == CLASS_FUNCTION || class == CLASS_NATIVE || class == CLASS_BOUND;
}

static _Noreturn void fail_call(js_value function)
{
    size_t length;
    if (js_is(function, JS_OBJECT))
        js_throw(JS_TYPE_ERROR, "the object that is called is no function");
    js_throw(JS_TYPE_ERROR, "%s is called, which is no function", js_to_text(function, &length));
}

/* Call a function in C whose arguments are at the top of the stack. */
static js_value call_native(const struct js_object *function, js_value self, js_value *arguments,
                            int count, js_value new_target)
{
    need_stack(arguments + count, (size_t)function->parameters);
    js_check_stack();
    for (int i = count; i < function->parameters; i++)
        arguments[i] = JS_UNDEFINED;
    js.top = arguments + (count > function->parameters ? count : function->parameters);
    js.new_target = new_target;
    js_value result = function->native(self, arguments, count, function->option);
    js.new_target = JS_UNDEFINED;
    return result;
}

static js_value call(js_value function, js_value self, const js_value arguments[], int count,
                     js_value new_target)
{
    js_value *top = js.top, old_target = js.new_target, result;
    js_check_stack();
    if (!js_is_function(function))
        fail_call(function);
    struct js_object *object = js_as_object(function);
    if (object->class == CLASS_PROXY) {
        result = js_proxy_call(object, self, arguments, count, new_target);
    } else if (object->class == CLASS_BOUND) {
        int bound = (int)object->bound_count;
        need_stack(top, (size_t)(bound + count));
        memcpy(top, object->bound + 1, (size_t)bound * sizeof(js_value));
        if (count > 0)
            memcpy(top + bound, arguments, (size_t)count * sizeof(js_value));
        js.top = top + bound + count;
        js_value target = js_from_object(object->target);
        result = call(target, object->bound[0], top, bound + count,
                      new_target == function ? target : new_target);
    } else {
        need_stack(top, (size_t)count + 2);
        top[0] = self;
        top[1] = function;
        if (count > 0)
            memcpy(top + 2, arguments, (size_t)count * sizeof(js_value));
        js.top = top + 2 + count;
        if (object->class == CLASS_NATIVE) {
            result = call_native(object, self, top + 2, count, new_target);
        } else {
            struct js_frame *frame = open_frame(object, self, top + 2, count, new_target);
            frame->is_entry = true;
            result = run(frame, false);
        }
    }
    js.top = top;
    js.new_target = old_target;
    return result;
}

js_value js_call(js_value function, js_value self, const js_value arguments[], int count)
{
    return call(function, self, arguments, count, JS_UNDEFINED);
}

js_value js_construct(js_value function, const js_value arguments[], int count, js_value target)
{
    if (!js_is(function, JS_OBJECT) || !js_as_object(function)->is_constructor)
        js_throw(JS_TYPE_ERROR, "what is used with new is no constructor");
    return call(function, JS_UNDEFINED, arguments, count, target);
}

struct js_object *js_make(enum js_class class, struct js_object *prototype)
{
    if (js_is(js.new_target, JS_OBJECT)) {
        js_value other = js_get_atom(js.new_target, js.names.prototype);
        if (js_is(other, JS_OBJECT))
            prototype = js_as_object(other);
    }
    return js_object_new(class, prototype);
}

js_value js_call_method(js_value object, const char *name, const js_value arguments[], int count)
{
    return js_call(js_get(object, name), object, arguments, count);
}

static js_value closure(struct js_code *code, struct js_frame *frame)
{
    struct js_object *prototype = code->is_async ? js.async_function_prototype
                                : code->is_generator ? js.generator_function_prototype
                                                     : js.function_prototype;
    struct js_object *function = js_object_new(CLASS_FUNCTION, prototype);
    function->code = code;
    function->is_constructor = code->is_class || !(code->is_arrow || code->is_method ||
                                                   code->is_async || code->is_generator);
    if (code->box_count > 0) {
        function->boxes = js_memory_get((size_t)code->box_count * sizeof(function->boxes[0]));
        function->box_count = (uint32_t)code->box_count;
        for (int i = 0; i < code->box_count; i++) {
            const struct js_capture *capture = &code->captures[i];
            function->boxes[i] = capture->is_slot
                                     ? (struct js_box *)slots_of(frame)[capture->index]
                                     : frame->function->boxes[capture->index];
        }
    }
    if (code->is_arrow && frame)
        function->home = frame->function->home;
    return js_from_object(function);
}

js_value js_run_code(struct js_code *code)
{
    return js_call(closure(code, NULL), js_from_object(js.global), NULL, 0);
}

/* --- Going through things --------------------------------------------------------------------- */

void js_start_iteration(js_value iterable, js_value state[3])
{
    state[2] = marker(MARK_ITERATOR, 0);
    if (js_array_is_simple(iterable)) { /* then the position is enough */
        state[0] = iterable;
        state[1] = js_number(0);
        return;
    }
    js_value method = js_is_nothing(iterable)
                          ? JS_UNDEFINED
                          : js_get_property(iterable, js_from_symbol(js.iterator));
    if (!js_is_function(method))
        js_throw(JS_TYPE_ERROR, "%s cannot be gone through, as it has no iterator",
                 iterable == JS_UNDEFINED ? "undefined" : iterable == JS_NULL ? "null"
                 : js_is(iterable, JS_OBJECT) ? "the object" : "the value");
    js_value iterator = js_call(method, iterable, NULL, 0);
    js_need_object(iterator);
    state[0] = iterator;
    state[1] = js_get_atom(iterator, js.names.next);
}

static js_value next_value(js_value iterator, js_value next, bool *is_done)
{
    js_value value;
    if (next == js.iterator_next && js_is_class(iterator, CLASS_ITERATOR)) {
        *is_done = !js_iterator_next(js_as_object(iterator), &value);
        return value;
    }
    if (next == js.generator_next && js_is_class(iterator, CLASS_GENERATOR) &&
        js_as_object(iterator)->generator)
        return js_resume(js_as_object(iterator), RESUME_NEXT, JS_UNDEFINED, is_done);
    js_value result = js_call(next, iterator, NULL, 0);
    js_need_object(result);
    *is_done = js_to_boolean(js_get_atom(result, js.names.done));
    return *is_done ? JS_UNDEFINED : js_get_atom(result, js.names.value);
}

bool js_next_iteration(js_value state[3], js_value *value)
{
    *value = JS_UNDEFINED;
    if (marker_type(state[2]) == MARK_ITERATOR_DONE)
        return false;
    if (js_is_number(state[1])) {
        const struct js_object *array = js_as_object(state[0]);
        uint32_t index = (uint32_t)js_as_number(state[1]);
        if (index >= array->length) {
            state[2] = marker(MARK_ITERATOR_DONE, 0);
            return false;
        }
        if (index < array->item_room && array->items[index] != JS_EMPTY)
            *value = array->items[index];
        state[1] = js_number(index + 1);
        return true;
    }
    bool is_done = true;
    state[2] = marker(MARK_ITERATOR_DONE, 0); /* in case that this fails */
    js_value next = next_value(state[0], state[1], &is_done);
    if (is_done)
        return false;
    state[2] = marker(MARK_ITERATOR, 0);
    *value = next;
    return true;
}

/* For yield*: the iterator gets the value that has been sent to the generator, and what it returns
 * at the end matters as well. */
static bool send(js_value state[3], js_value sent, js_value *value)
{
    if (js_is_number(state[1]))
        return js_next_iteration(state, value);
    state[2] = marker(MARK_ITERATOR_DONE, 0);
    js_value result = js_call(state[1], state[0], &sent, 1);
    js_need_object(result);
    bool is_done = js_to_boolean(js_get_atom(result, js.names.done));
    *value = js_get_atom(result, js.names.value);
    if (!is_done)
        state[2] = marker(MARK_ITERATOR, 0);
    return !is_done;
}

void js_end_iteration(js_value state[3])
{
    if (marker_type(state[2]) == MARK_ITERATOR_DONE || js_is_number(state[1]))
        return;
    state[2] = marker(MARK_ITERATOR_DONE, 0);
    js_value method = js_get_atom(state[0], js.names.return_word);
    if (!js_is_nothing(method))
        js_call(method, state[0], NULL, 0);
}

js_value js_iterator_result(js_value value, bool is_done)
{
    struct js_object *result = js_object_new(CLASS_OBJECT, js.object_prototype);
    js_put(result, js_from_string(js.names.value), value, PROPERTY_USUAL);
    js_put(result, js_from_string(js.names.done), js_boolean(is_done), PROPERTY_USUAL);
    return js_from_object(result);
}

/* The names for for-in, the first one at the end. Those of prototypes come last. The object itself
 * is where the prototype would be. */
static js_value start_names(js_value value)
{
    struct js_object *list = js_object_new(CLASS_ENUMERATOR, NULL);
    if (js_is_nothing(value))
        return js_from_object(list);
    struct js_object *object = js_to_object(value), *names = js_list_names(object, NAMES_STRINGS);
    list->prototype = object;
    for (struct js_object *other = object->prototype; other; other = other->prototype) {
        const struct js_object *more = js_list_names(other, NAMES_STRINGS);
        for (uint32_t i = 0; i < more->length; i++) {
            js_value name = js_to_name(more->items[i]);
            struct js_description description;
            struct js_object *lower = object;
            while (lower != other && !js_describe(lower, name, &description))
                lower = lower->prototype;
            if (lower == other)
                js_array_push(names, more->items[i]);
        }
    }
    for (uint32_t i = 0; i < names->length / 2; i++) {
        js_value name = names->items[i];
        names->items[i] = names->items[names->length - 1 - i];
        names->items[names->length - 1 - i] = name;
    }
    list->items = names->items;
    list->length = names->length;
    list->item_room = names->item_room;
    names->items = NULL;
    names->length = names->item_room = 0;
    return js_from_object(list);
}

static bool next_name(js_value names, js_value *name)
{
    struct js_object *list = js_as_object(names);
    while (list->length > 0) {
        *name = list->items[--list->length];
        if (js_has(list->prototype, js_to_name(*name))) /* it may have been deleted */
            return true;
    }
    return false;
}

static void copy_all(struct js_object *object, js_value other)
{
    if (js_is_nothing(other))
        return;
    struct js_object *from = js_to_object(other);
    const struct js_object *names = js_list_names(from, NAMES_STRINGS | NAMES_SYMBOLS);
    for (uint32_t i = 0; i < names->length; i++) {
        js_value name = js_to_name(names->items[i]);
        js_put(object, name, js_get_from(from, name, other), PROPERTY_USUAL);
    }
}

static js_value copy_rest(js_value other, const struct js_object *without)
{
    js_value copy = js_new_object();
    copy_all(js_as_object(copy), other);
    for (uint32_t i = 0; i < without->length; i++)
        js_delete(js_as_object(copy), js_to_name(without->items[i]));
    return copy;
}

/* --- Generators ------------------------------------------------------------------------------- */

/* Put the part of the stack that belongs to a function aside. */
static void save_frame(struct js_generator *generator, const struct js_frame *frame,
                       const js_value *top)
{
    const js_value *start = frame->arguments - 2;
    generator->frame_offset = (size_t)((const js_value *)frame - start);
    generator->saved_count = (size_t)(top - start);
    generator->saved = js_memory_get(generator->saved_count * sizeof(js_value));
    memcpy(generator->saved, start, generator->saved_count * sizeof(js_value));
}

static void end_generator(struct js_generator *generator)
{
    js_memory_free(generator->saved, generator->saved_count * sizeof(js_value));
    generator->saved = NULL;
    generator->saved_count = 0;
    generator->state = GENERATOR_DONE;
}

/* The function that runs becomes a generator, or an asynchronous function that can wait. */
static js_value start_generator(struct js_frame *frame, const js_value *top)
{
    const struct js_code *code = frame->code;
    if (code->is_async && code->is_generator)
        js_throw(JS_TYPE_ERROR, "asynchronous generators are not supported");
    js_value prototype = code->is_async ? JS_UNDEFINED
                                        : js_get_atom(js_from_object(frame->function),
                                                      js.names.prototype);
    struct js_object *object = js_object_new(CLASS_GENERATOR,
                                             js_is(prototype, JS_OBJECT) ? js_as_object(prototype)
                                                                         : js.generator_prototype);
    struct js_generator *generator = js_memory_get(sizeof(*generator));
    *generator = (struct js_generator){ .state = GENERATOR_START, .promise = JS_UNDEFINED,
                                        .leaving = JS_UNDEFINED };
    object->generator = generator;
    frame->generator = object;
    save_frame(generator, frame, top);
    if (code->is_async)
        generator->promise = js_new_promise();
    return js_from_object(object);
}

struct resumption {
    struct js_frame *frame;
    bool has_thrown;
    js_value result;
};

static void resume(void *context)
{
    struct resumption *resumption = context;
    resumption->result = run(resumption->frame, resumption->has_thrown);
}

js_value js_resume(struct js_object *object, enum js_resume how, js_value value, bool *is_done)
{
    struct js_generator *generator = object->generator;
    js_check_stack();
    if (generator->state == GENERATOR_RUNNING)
        js_throw(JS_TYPE_ERROR, "the generator is running already");
    if (generator->state == GENERATOR_START && how != RESUME_NEXT)
        end_generator(generator);
    if (generator->state == GENERATOR_DONE) {
        if (how == RESUME_THROW)
            js_throw_value(value);
        *is_done = true;
        return how == RESUME_RETURN ? value : JS_UNDEFINED;
    }

    js_value *start = js.top, *top = start + generator->saved_count;
    struct js_frame *frame = (struct js_frame *)(start + generator->frame_offset);
    struct js_frame *outer = js.frame;
    need_stack(top, 0);
    memcpy(start, generator->saved, generator->saved_count * sizeof(js_value));
    need_stack(top, (size_t)frame->code->slot_count + (size_t)frame->code->stack_size);
    frame->arguments = start + 2;
    frame->outer = outer;
    frame->is_entry = true;
    js_memory_free(generator->saved, generator->saved_count * sizeof(js_value));
    generator->saved = NULL;
    generator->saved_count = 0;
    if (generator->state == GENERATOR_WAITING && how == RESUME_NEXT)
        *top++ = value;
    generator->state = GENERATOR_RUNNING;
    js.frame = frame;
    js.top = top;
    if (how == RESUME_THROW)
        js.thrown = value;
    if (how == RESUME_RETURN) {
        js.thrown = marker(MARK_LEAVING, 0);
        generator->leaving = value;
    }

    struct resumption resumption = { .frame = frame, .has_thrown = how != RESUME_NEXT };
    js_value error;
    bool is_fine = js_attempt(resume, &resumption, &error);
    js.top = start;
    js.frame = outer;
    if (!is_fine) {
        end_generator(generator);
        if (js_is(error, JS_MARKER)) { /* it has been left as it should */
            *is_done = true;
            return generator->leaving;
        }
        js_throw_value(error);
    }
    *is_done = generator->state != GENERATOR_WAITING;
    if (*is_done)
        end_generator(generator);
    return resumption.result;
}

/* --- Calculating ------------------------------------------------------------------------------ */

static js_value add(js_value a, js_value b)
{
    a = js_to_primitive(a, false);
    b = js_to_primitive(b, false);
    if (!js_is(a, JS_STRING) && !js_is(b, JS_STRING))
        return js_number(js_to_number(a) + js_to_number(b));
    struct js_string *first = js_to_string(a);
    return js_from_string(js_string_join(first, js_to_string(b)));
}

static double remainder_of(double a, double b)
{
    if (a > 0 && a <= 0x7FFFFFFF && b >= 1 && b <= 0x7FFFFFFF && a == (int32_t)a &&
        b == (int32_t)b)
        return (int32_t)a % (int32_t)b;
    return fmod(a, b);
}

/* A date is a number here, although it is a text otherwise. */
static js_value to_comparable(js_value value)
{
    return js_is_class(value, CLASS_DATE) ? js_number(js_to_number(value))
                                          : js_to_primitive(value, false);
}

static bool is_less(js_value a, js_value b, bool is_swapped, bool other)
{
    /* The left one has to be looked at first, as that can run a function of a script. */
    if (is_swapped) {
        b = to_comparable(b);
        a = to_comparable(a);
    } else {
        a = to_comparable(a);
        b = to_comparable(b);
    }
    if (js_is(a, JS_STRING) && js_is(b, JS_STRING))
        return (js_string_compare(js_as_string(a), js_as_string(b)) < 0) != other;
    double x = js_to_number(a), y = js_to_number(b);
    return x == x && y == y && (x < y) != other;
}

static js_value compare(enum instruction instruction, js_value a, js_value b)
{
    switch (instruction) {
    case DO_LESS:
        return js_boolean(is_less(a, b, false, false));
    case DO_GREATER:
        return js_boolean(is_less(b, a, true, false));
    case DO_LESS_EQUAL:
        return js_boolean(is_less(b, a, true, true));
    default:
        return js_boolean(is_less(a, b, false, true));
    }
}

/* --- Variables at the top of scripts ---------------------------------------------------------- */

static js_value get_global(js_value name, bool must_exist)
{
    const struct js_property *property = js_find(js.variables, js_address(name));
    if (!property)
        property = js_find(js.global, js_address(name));
    if (property && !(property->name & PROPERTY_ACCESSOR)) {
        if (property->value != JS_EMPTY)
            return property->value;
        js_throw(JS_REFERENCE_ERROR, "%s is used before it has a value",
                 js_as_string(name)->bytes);
    }
    if (!property && !js_has(js.global, name)) {
        size_t length;
        js_value value;
        const char *text = js_to_text(name, &length);
        if (js.host.find(text, &value))
            return value;
        if (must_exist)
            js_throw(JS_REFERENCE_ERROR, "%s is not defined", text);
        return JS_UNDEFINED;
    }
    return js_get_property(js_from_object(js.global), name);
}

static void put_global(js_value name, js_value value, bool is_strict)
{
    size_t length;
    struct js_property *property = js_find(js.variables, js_address(name));
    if (!property) {
        if (is_strict && !js_has(js.global, name))
            js_throw(JS_REFERENCE_ERROR, "%s is not defined", js_to_text(name, &length));
        js_set_property(js_from_object(js.global), name, value, is_strict);
        return;
    }
    if (property->value == JS_EMPTY)
        js_throw(JS_REFERENCE_ERROR, "%s is used before it has a value",
                 js_to_text(name, &length));
    if (!(property->name & PROPERTY_WRITABLE))
        js_throw(JS_TYPE_ERROR, "%s is a constant", js_to_text(name, &length));
    property->value = value;
}

static void declare_global(js_value name, bool is_let)
{
    size_t length;
    if (js_find(js.variables, js_address(name)))
        js_throw(JS_SYNTAX_ERROR, "%s is declared already", js_to_text(name, &length));
    if (is_let)
        js_put(js.variables, name, JS_EMPTY, PROPERTY_USUAL);
    else if (!js_has(js.global, name))
        js_put(js.global, name, JS_UNDEFINED, PROPERTY_WRITABLE | PROPERTY_ENUMERABLE);
}

/* --- Classes ---------------------------------------------------------------------------------- */

static js_value make_class(js_value parent, js_value constructor, bool has_parent)
{
    struct js_object *function = js_as_object(constructor), *above = js.object_prototype;
    if (has_parent && parent == JS_NULL) {
        above = NULL;
    } else if (has_parent) {
        if (!js_is(parent, JS_OBJECT) || !js_as_object(parent)->is_constructor)
            js_throw(JS_TYPE_ERROR, "a class can only extend another one");
        js_value prototype = js_get_atom(parent, js.names.prototype);
        above = js_is(prototype, JS_OBJECT) ? js_as_object(prototype) : NULL;
        function->prototype = js_as_object(parent);
    }
    struct js_object *prototype = js_object_new(CLASS_OBJECT, above);
    js_put(prototype, js_from_string(js.names.constructor), constructor, PROPERTY_HIDDEN);
    js_put(function, js_from_string(js.names.prototype), js_from_object(prototype), 0);
    function->home = prototype;
    return js_from_object(prototype);
}

static void add_field(struct js_object *constructor, js_value name, js_value function)
{
    const struct js_property *property = js_find(constructor, js.fields);
    struct js_object *fields = property ? js_as_object(property->value) : js_array_new(0);
    if (!property)
        js_put(constructor, js_from_symbol(js.fields), js_from_object(fields), 0);
    js_array_push(fields, js_to_name(name));
    js_array_push(fields, function);
}

static void start_field(js_value constructor, js_value name, js_value function)
{
    if (name != JS_EMPTY)
        name = js_to_name(name);
    js_value value = function == JS_UNDEFINED ? JS_UNDEFINED
                                              : js_call(function, constructor, NULL, 0);
    if (name != JS_EMPTY)
        js_put(js_as_object(constructor), name, value, PROPERTY_USUAL);
}

/* A method is told where it belongs, and gets its name if that had to be calculated. */
static void set_home(js_value object, js_value name, js_value method)
{
    struct js_object *function = js_as_object(method);
    function->home = js_as_object(object);
    if (!function->code->name && js_is(name, JS_STRING))
        js_put(function, js_from_string(js.names.name), name, PROPERTY_CONFIGURABLE);
}

static js_value call_super(const struct js_frame *frame, js_value *arguments, int count)
{
    const struct js_object *home = frame->function->home;
    const struct js_property *property = home ? js_find(home, js.names.constructor) : NULL;
    js_value target = arguments[-2];
    if (!property || target == JS_UNDEFINED)
        js_throw(JS_SYNTAX_ERROR, "super() can only be used in a constructor");
    struct js_object *constructor = js_as_object(property->value);
    js_value self = js_construct(js_from_object(constructor->prototype), arguments, count, target);
    start_fields(constructor, self);
    return self;
}

static struct js_object *above_home(const struct js_frame *frame)
{
    const struct js_object *home = frame->function->home;
    if (!home)
        js_throw(JS_SYNTAX_ERROR, "super can only be used in a method");
    return home->prototype;
}

static js_value make_arguments(const struct js_frame *frame)
{
    struct js_object *object = js_array_from(frame->arguments, (uint32_t)frame->argument_count);
    object->class = CLASS_ARGUMENTS;
    object->prototype = js.object_prototype;
    js_put(object, js_from_string(js.names.length), js_number(frame->argument_count),
           PROPERTY_HIDDEN);
    js_put(object, js_from_symbol(js.iterator), js.array_values, PROPERTY_HIDDEN);
    if (!frame->code->is_strict)
        js_put(object, js_from_string(js.names.callee), js_from_object(frame->function),
               PROPERTY_HIDDEN);
    return js_from_object(object);
}

/* --- The machine ------------------------------------------------------------------------------ */

static inline uint32_t read_32(const uint8_t *at)
{
    uint32_t value;
    memcpy(&value, at, sizeof(value));
    return value;
}

static inline uint16_t read_16(const uint8_t *at)
{
    uint16_t value;
    memcpy(&value, at, sizeof(value));
    return value;
}

/* Put the items of an array on the stack instead of the array. Returns how many. */
static int spread(js_value *place)
{
    const struct js_object *array = js_as_object(*place);
    uint32_t length = array->length;
    if (length > JS_STACK_VALUES)
        js_throw(JS_RANGE_ERROR, "too many arguments");
    need_stack(place, length);
    for (uint32_t i = 0; i < length; i++)
        place[i] = i < array->item_room && array->items[i] != JS_EMPTY ? array->items[i]
                                                                       : JS_UNDEFINED;
    return (int)length;
}

/* Run the function that is the current one, until the one that C has called returns. */
__attribute__((noinline)) static js_value execute(void)
{
    struct js_frame *frame = js.frame;
    const uint8_t *at = frame->at;
    js_value *top = js.top, *slots = slots_of(frame), *constants = frame->code->constants;
    js_value value;
    int count;

#define NUMBERS() (js_is_number(top[-1]) && js_is_number(top[-2]))
#define CALCULATE(calculation) /* with the numbers a and b */                                    \
    do {                                                                                         \
        double a = js_to_number(top[-2]), b = js_to_number(top[-1]);                             \
        top--;                                                                                   \
        top[-1] = js_number(calculation);                                                        \
        at++;                                                                                    \
    } while (0)
#define CALCULATE_BITS(calculation)                                                              \
    do {                                                                                         \
        int32_t a = js_to_int32(top[-2]), b = js_to_int32(top[-1]);                              \
        top--;                                                                                   \
        top[-1] = js_number(calculation);                                                        \
        at++;                                                                                    \
    } while (0)
#define COMPARE(operator)                                                                        \
    do {                                                                                         \
        value = NUMBERS() ? js_boolean(js_as_number(top[-2]) operator js_as_number(top[-1]))     \
                          : compare((enum instruction)*at, top[-2], top[-1]);                    \
        top--;                                                                                   \
        top[-1] = value;                                                                         \
        at++;                                                                                    \
    } while (0)
#define CONSTANT() constants[read_32(at + 1)]
#define GO_TO()    (at = frame->code->instructions + read_32(at + 1))

    for (;;) {
        frame->at = at;
        js.top = top;
        switch ((enum instruction)*at) {
        case DO_UNDEFINED:
            *top++ = JS_UNDEFINED;
            at++;
            break;
        case DO_NULL:
            *top++ = JS_NULL;
            at++;
            break;
        case DO_TRUE:
            *top++ = JS_TRUE;
            at++;
            break;
        case DO_FALSE:
            *top++ = JS_FALSE;
            at++;
            break;
        case DO_EMPTY:
            *top++ = JS_EMPTY;
            at++;
            break;
        case DO_SMALL:
            *top++ = js_number((int8_t)at[1]);
            at += 2;
            break;
        case DO_CONSTANT:
            *top++ = CONSTANT();
            at += 5;
            break;
        case DO_POP:
            top--;
            at++;
            break;
        case DO_COPY:
            top[0] = top[-1];
            top++;
            at++;
            break;
        case DO_COPY_TWO:
            top[0] = top[-2];
            top[1] = top[-1];
            top += 2;
            at++;
            break;
        case DO_SWAP:
            value = top[-1];
            top[-1] = top[-2];
            top[-2] = value;
            at++;
            break;
        case DO_SINK_TWO:
            value = top[-1];
            top[-1] = top[-2];
            top[-2] = top[-3];
            top[-3] = value;
            at++;
            break;
        case DO_SINK_THREE:
            value = top[-1];
            top[-1] = top[-2];
            top[-2] = top[-3];
            top[-3] = top[-4];
            top[-4] = value;
            at++;
            break;
        case DO_THIS:
            *top++ = frame->self;
            at++;
            break;
        case DO_NEW_TARGET:
            *top++ = frame->new_target;
            at++;
            break;
        case DO_CALLEE:
            *top++ = js_from_object(frame->function);
            at++;
            break;
        case DO_ARGUMENTS:
            *top++ = make_arguments(frame);
            at++;
            break;
        case DO_REST:
            count = frame->argument_count - read_16(at + 1);
            *top++ = js_from_object(js_array_from(frame->arguments + read_16(at + 1),
                                                  count > 0 ? (uint32_t)count : 0));
            at += 3;
            break;

        case DO_GET_SLOT:
            *top++ = slots[read_16(at + 1)];
            at += 3;
            break;
        case DO_PUT_SLOT:
            slots[read_16(at + 1)] = *--top;
            at += 3;
            break;
        case DO_GET_BOX:
            *top++ = ((struct js_box *)slots[read_16(at + 1)])->value;
            at += 3;
            break;
        case DO_PUT_BOX:
            ((struct js_box *)slots[read_16(at + 1)])->value = *--top;
            at += 3;
            break;
        case DO_GET_OUTER:
            *top++ = frame->function->boxes[read_16(at + 1)]->value;
            at += 3;
            break;
        case DO_PUT_OUTER:
            frame->function->boxes[read_16(at + 1)]->value = *--top;
            at += 3;
            break;
        case DO_MAKE_BOX:
        case DO_RENEW_BOX: {
            js_value *slot = &slots[read_16(at + 1)];
            struct js_box *box = js_cell_get(KIND_BOX, sizeof(*box));
            box->value = *at == DO_MAKE_BOX ? *slot : ((struct js_box *)*slot)->value;
            *slot = (js_value)box;
            at += 3;
            break;
        }
        case DO_CHECK:
            if (top[-1] == JS_EMPTY) {
                size_t length;
                js_throw(JS_REFERENCE_ERROR, "%s is used before it has a value",
                         js_to_text(CONSTANT(), &length));
            }
            at += 5;
            break;
        case DO_FAIL_CONSTANT: {
            size_t length;
            js_throw(JS_TYPE_ERROR, "%s is a constant", js_to_text(CONSTANT(), &length));
        }
        case DO_GET_GLOBAL:
        case DO_FIND_GLOBAL:
            value = get_global(CONSTANT(), *at == DO_GET_GLOBAL);
            *top++ = value;
            at += 5;
            break;
        case DO_PUT_GLOBAL:
            put_global(CONSTANT(), top[-1], frame->code->is_strict);
            top--;
            at += 5;
            break;
        case DO_DECLARE_VAR:
        case DO_DECLARE_LET:
            declare_global(CONSTANT(), *at == DO_DECLARE_LET);
            at += 5;
            break;
        case DO_START_LET:
        case DO_START_CONST:
            js_put(js.variables, CONSTANT(), top[-1],
                   *at == DO_START_LET ? PROPERTY_USUAL : PROPERTY_ENUMERABLE);
            top--;
            at += 5;
            break;

        case DO_GET_MEMBER:
            top[-1] = js_get_property(top[-1], CONSTANT());
            at += 5;
            break;
        case DO_GET_METHOD:
            value = js_get_property(top[-1], CONSTANT());
            *top++ = value;
            at += 5;
            break;
        case DO_PUT_MEMBER:
            js_set_property(top[-2], CONSTANT(), top[-1], frame->code->is_strict);
            top[-2] = top[-1];
            top--;
            at += 5;
            break;
        case DO_GET_ITEM:
        case DO_GET_ITEM_METHOD: {
            const struct js_object *array = js_as_object(top[-2]);
            value = JS_EMPTY;
            if (js_is_number(top[-1]) && js_is_class(top[-2], CLASS_ARRAY)) {
                double number = js_as_number(top[-1]);
                uint32_t index = number >= 0 && number < NO_INDEX ? (uint32_t)number : NO_INDEX;
                if (index == number && index < array->length && index < array->item_room)
                    value = array->items[index];
            } else if (js_is_number(top[-1]) && js_is_class(top[-2], CLASS_VIEW)) {
                double number = js_as_number(top[-1]);
                if (number >= 0 && number < array->view_length && number == (uint32_t)number)
                    value = js_view_get(array, (uint32_t)number);
            }
            if (value == JS_EMPTY) {
                if (js_is_nothing(top[-2])) /* before a function for the name is called */
                    js_get_property(top[-2], js_is(top[-1], JS_OBJECT) ? js_number(0)
                                                                       : js_to_name(top[-1]));
                value = js_get_property(top[-2], js_to_name(top[-1]));
            }
            if (*at == DO_GET_ITEM)
                top--;
            top[-1] = value;
            at++;
            break;
        }
        case DO_PUT_ITEM: {
            struct js_object *array = js_as_object(top[-3]);
            double number = js_is_number(top[-2]) ? js_as_number(top[-2]) : -1;
            uint32_t index = number >= 0 && number < NO_INDEX ? (uint32_t)number : NO_INDEX;
            if (js_is_class(top[-3], CLASS_ARRAY) && index == number && index < array->length &&
                index < array->item_room && !array->is_closed)
                array->items[index] = top[-1];
            else if (js_is_class(top[-3], CLASS_VIEW) && index == number)
                js_view_set(array, index, top[-1]);
            else
                js_set_property(top[-3], js_to_name(top[-2]), top[-1], frame->code->is_strict);
            top[-3] = top[-1];
            top -= 2;
            at++;
            break;
        }
        case DO_GET_SUPER:
            value = js_get_from(above_home(frame), js_to_name(top[-1]), top[-2]);
            top--;
            top[-1] = value;
            at++;
            break;
        case DO_PUT_SUPER: {
            struct js_object *above = above_home(frame);
            js_set_from(above ? above : js.object_prototype, js_to_name(top[-2]), top[-1],
                        top[-3]);
            top[-3] = top[-1];
            top -= 2;
            at++;
            break;
        }
        case DO_DELETE: {
            size_t length;
            js_value name = js_to_name(top[-1]);
            bool is_deleted = js_delete(js_to_object(top[-2]), name);
            if (!is_deleted && frame->code->is_strict)
                js_throw(JS_TYPE_ERROR, "\"%s\" cannot be deleted",
                         js_is(name, JS_SYMBOL) ? "a symbol" : js_to_text(name, &length));
            top--;
            top[-1] = js_boolean(is_deleted);
            at++;
            break;
        }

        case DO_NEW_OBJECT:
            *top++ = js_new_object();
            at++;
            break;
        case DO_NEW_ARRAY:
            *top++ = js_new_array();
            at++;
            break;
        case DO_APPEND:
            js_array_push(js_as_object(top[-2]), top[-1]);
            top--;
            at++;
            break;
        case DO_APPEND_HOLE:
            js_array_push(js_as_object(top[-1]), JS_EMPTY);
            at++;
            break;
        case DO_APPEND_ALL: {
            js_value state[3], item;
            js_start_iteration(top[-1], state);
            while (js_next_iteration(state, &item)) {
                js_array_push(js_as_object(top[-2]), item);
                js_check_time();
            }
            top--;
            at++;
            break;
        }
        case DO_DEFINE:
            js_put(js_as_object(top[-2]), CONSTANT(), top[-1], PROPERTY_USUAL);
            top--;
            at += 5;
            break;
        case DO_DEFINE_ITEM:
        case DO_DEFINE_METHOD:
            js_put(js_as_object(top[-3]), js_to_name(top[-2]), top[-1],
                   *at == DO_DEFINE_ITEM ? PROPERTY_USUAL : PROPERTY_HIDDEN);
            top -= 2;
            at++;
            break;
        case DO_DEFINE_ACCESSOR:
            js_put_accessor(js_as_object(top[-3]), js_to_name(top[-2]), top[-1], at[1] & 1,
                            at[1] & 2 ? PROPERTY_ENUMERABLE | PROPERTY_CONFIGURABLE
                                      : PROPERTY_CONFIGURABLE);
            top -= 2;
            at += 2;
            break;
        case DO_SET_PROTOTYPE:
            if (js_is(top[-1], JS_OBJECT))
                js_as_object(top[-2])->prototype = js_as_object(top[-1]);
            else if (top[-1] == JS_NULL)
                js_as_object(top[-2])->prototype = NULL;
            top--;
            at++;
            break;
        case DO_SET_HOME:
            set_home(top[-3], top[-2], top[-1]);
            at++;
            break;
        case DO_COPY_ALL:
            copy_all(js_as_object(top[-2]), top[-1]);
            top--;
            at++;
            break;
        case DO_COPY_REST:
            value = copy_rest(top[-2], js_as_object(top[-1]));
            top--;
            top[-1] = value;
            at++;
            break;
        case DO_CLASS:
            value = make_class(top[-2], top[-1], at[1]);
            top[-2] = top[-1];
            top[-1] = value;
            at += 2;
            break;
        case DO_ADD_FIELD:
            add_field(js_as_object(top[-4]), top[-2], top[-1]);
            top -= 2;
            at++;
            break;
        case DO_START_FIELD:
            start_field(top[-3], top[-2], top[-1]);
            top -= 2;
            at++;
            break;
        case DO_CLOSURE:
            *top++ = closure(js_address(CONSTANT()), frame);
            at += 5;
            break;
        case DO_REGEXP:
            value = js_regexp_new(js_as_string(CONSTANT()),
                                  js_as_string(constants[read_32(at + 5)]));
            *top++ = value;
            at += 9;
            break;

        case DO_BIT_OR:
            CALCULATE_BITS(a | b);
            break;
        case DO_BIT_XOR:
            CALCULATE_BITS(a ^ b);
            break;
        case DO_BIT_AND:
            CALCULATE_BITS(a & b);
            break;
        case DO_EQUAL:
        case DO_UNEQUAL:
            value = js_boolean(js_is_equal(top[-2], top[-1]) == (*at == DO_EQUAL));
            top--;
            top[-1] = value;
            at++;
            break;
        case DO_SAME:
        case DO_NOT_SAME:
            value = js_boolean(js_is_same(top[-2], top[-1]) == (*at == DO_SAME));
            top--;
            top[-1] = value;
            at++;
            break;
        case DO_LESS:
            COMPARE(<);
            break;
        case DO_GREATER:
            COMPARE(>);
            break;
        case DO_LESS_EQUAL:
            COMPARE(<=);
            break;
        case DO_GREATER_EQUAL:
            COMPARE(>=);
            break;
        case DO_INSTANCEOF:
            value = js_boolean(js_is_instance(top[-2], top[-1]));
            top--;
            top[-1] = value;
            at++;
            break;
        case DO_TO_OBJECT:
            value = js_from_object(js_to_object(top[-1]));
            top[-1] = value;
            at++;
            break;
        case DO_FIND_WITH:
            value = js_boolean(js_has(js_as_object(top[-1]), CONSTANT()));
            *top++ = value;
            at += 5;
            break;
        case DO_IN:
            if (!js_is(top[-1], JS_OBJECT))
                js_throw(JS_TYPE_ERROR, "the right side of in is no object");
            value = js_boolean(js_has(js_as_object(top[-1]), js_to_name(top[-2])));
            top--;
            top[-1] = value;
            at++;
            break;
        case DO_SHIFT_LEFT:
            CALCULATE_BITS((int32_t)((uint32_t)a << (b & 31)));
            break;
        case DO_SHIFT_RIGHT:
            CALCULATE_BITS(a >> (b & 31));
            break;
        case DO_SHIFT_UNSIGNED:
            CALCULATE_BITS((uint32_t)a >> (b & 31));
            break;
        case DO_ADD:
            value = NUMBERS() ? js_number(js_as_number(top[-2]) + js_as_number(top[-1]))
                              : add(top[-2], top[-1]);
            top--;
            top[-1] = value;
            at++;
            break;
        case DO_SUBTRACT:
            CALCULATE(a - b);
            break;
        case DO_MULTIPLY:
            CALCULATE(a * b);
            break;
        case DO_DIVIDE:
            CALCULATE(a / b);
            break;
        case DO_MODULO:
            CALCULATE(remainder_of(a, b));
            break;
        case DO_POWER:
            CALCULATE(js_power(a, b));
            break;
        case DO_NOT:
            top[-1] = js_boolean(!js_to_boolean(top[-1]));
            at++;
            break;
        case DO_BIT_NOT:
            top[-1] = js_number(~js_to_int32(top[-1]));
            at++;
            break;
        case DO_NEGATE:
            top[-1] = js_number(-js_to_number(top[-1]));
            at++;
            break;
        case DO_TO_NUMBER:
            top[-1] = js_number(js_to_number(top[-1]));
            at++;
            break;
        case DO_TO_TEXT:
            top[-1] = js_from_string(js_to_string(top[-1]));
            at++;
            break;
        case DO_TYPE_OF:
            top[-1] = js_from_string(js_word_atom(js_type_name(top[-1])));
            at++;
            break;
        case DO_INCREMENT:
            top[-1] = js_number(js_to_number(top[-1]) + 1);
            at++;
            break;
        case DO_DECREMENT:
            top[-1] = js_number(js_to_number(top[-1]) - 1);
            at++;
            break;

        case DO_LOOP:
            js_collect_maybe();
            js_check_time();
            GO_TO();
            break;
        case DO_JUMP:
            GO_TO();
            break;
        case DO_JUMP_TRUE:
        case DO_JUMP_FALSE:
            top--;
            if (js_to_boolean(*top) == (*at == DO_JUMP_TRUE))
                GO_TO();
            else
                at += 5;
            break;
        case DO_KEEP_TRUE:
        case DO_KEEP_FALSE:
            if (js_to_boolean(top[-1]) == (*at == DO_KEEP_TRUE)) {
                GO_TO();
            } else {
                top--;
                at += 5;
            }
            break;
        case DO_KEEP_PRESENT:
        case DO_KEEP_DEFINED:
            if (top[-1] != JS_UNDEFINED && (*at == DO_KEEP_DEFINED || top[-1] != JS_NULL)) {
                GO_TO();
            } else {
                top--;
                at += 5;
            }
            break;
        case DO_JUMP_PRESENT:
            if (!js_is_nothing(top[-1]))
                GO_TO();
            else
                at += 5;
            break;

        case DO_CALL:
        case DO_CALL_ALL:
        case DO_NEW:
        case DO_NEW_ALL: {
            bool is_new = *at == DO_NEW || *at == DO_NEW_ALL;
            if (*at == DO_CALL || *at == DO_NEW) {
                count = read_16(at + 1);
            } else {
                count = spread(top - 1);
                top += count - 1;
            }
            js.top = top;
            js_collect_maybe();
            js_check_time();
            js_value *arguments = top - count, function = arguments[-1];
            struct js_object *object = js_as_object(function);
            if (is_new && (!js_is(function, JS_OBJECT) || !object->is_constructor))
                js_throw(JS_TYPE_ERROR, "what is used with new is no constructor");
            if (js_is_class(function, CLASS_FUNCTION)) {
                frame = open_frame(object, arguments[-2], arguments, count,
                                   is_new ? function : JS_UNDEFINED);
                at = frame->at;
                top = js.top;
                slots = slots_of(frame);
                constants = frame->code->constants;
                break;
            }
            if (js_is_class(function, CLASS_NATIVE))
                value = call_native(object, arguments[-2], arguments, count,
                                    is_new ? function : JS_UNDEFINED);
            else
                value = call(function, arguments[-2], arguments, count,
                             is_new ? function : JS_UNDEFINED);
            top = arguments - 1;
            top[-1] = value;
            at += 1 + (*at == DO_CALL || *at == DO_NEW ? 2 : 0);
            break;
        }
        case DO_SUPER:
        case DO_SUPER_ALL: {
            bool is_plain = *at == DO_SUPER;
            if (is_plain) {
                count = read_16(at + 1);
            } else {
                count = spread(top - 1);
                top += count - 1;
            }
            js.top = top;
            value = call_super(frame, top - count, count);
            top -= count + 1;
            top[-1] = value;
            at += is_plain ? 3 : 1;
            break;
        }
        case DO_CHOOSE_RESULT:
            if (!js_is(top[-2], JS_OBJECT)) {
                if (top[-2] != JS_UNDEFINED)
                    js_throw(JS_TYPE_ERROR, "a constructor can only return an object");
                if (top[-1] == JS_EMPTY)
                    js_throw(JS_REFERENCE_ERROR, "the constructor has not called super()");
                top[-2] = top[-1];
            }
            top--;
            at++;
            break;
        case DO_START_GENERATOR:
            frame->at = at + 1;
            value = start_generator(frame, top);
            if (frame->code->is_async) {
                struct js_object *generator = js_as_object(value);
                value = generator->generator->promise;
                js_go_on(generator, RESUME_NEXT, JS_UNDEFINED);
            }
            goto leave;
        case DO_YIELD:
        case DO_AWAIT:
            value = top[-1];
            frame->at = at + 1;
            save_frame(frame->generator->generator, frame, top - 1);
            frame->generator->generator->state = GENERATOR_WAITING;
            goto leave;
        case DO_RETURN:
            value = top[-1];
            if (frame->new_target != JS_UNDEFINED && !js_is(value, JS_OBJECT))
                value = frame->self;
        leave: {
            bool is_entry = frame->is_entry;
            js.top = frame->arguments - 2;
            js.frame = frame->outer;
            if (is_entry)
                return value;
            frame = js.frame;
            top = js.top;
            *top++ = value;
            at = frame->at;
            at += 1 + (*at == DO_CALL || *at == DO_NEW ? 2 : 0);
            slots = slots_of(frame);
            constants = frame->code->constants;
            break;
        }

        case DO_TRY:
        case DO_TRY_FINALLY:
            *top++ = marker(*at == DO_TRY ? MARK_CATCH : MARK_FINALLY, read_32(at + 1));
            at += 5;
            break;
        case DO_END_TRY:
            top--;
            at++;
            break;
        case DO_THROW:
            js_throw_value(top[-1]);
        case DO_VISIT:
            *top++ = marker(MARK_WAY_BACK, (uint32_t)(at + 5 - frame->code->instructions));
            GO_TO();
            break;
        case DO_LEAVE:
            at = frame->code->instructions + (uint32_t)*--top;
            break;

        case DO_START_IN:
            top[-1] = start_names(top[-1]);
            at++;
            break;
        case DO_NEXT_IN:
            if (next_name(top[-1], &value)) {
                *top++ = value;
                at += 5;
            } else {
                GO_TO();
            }
            break;
        case DO_START_OF: {
            js_value state[3];
            js_start_iteration(top[-1], state);
            memcpy(top - 1, state, sizeof(state));
            top += 2;
            at++;
            break;
        }
        case DO_NEXT_OF:
            if (js_next_iteration(top - 3, &value)) {
                *top++ = value;
                at += 5;
            } else {
                GO_TO();
            }
            break;
        case DO_NEXT_WITH: {
            bool has_more = send(top - 4, top[-1], &value);
            top[-1] = value;
            if (has_more)
                at += 5;
            else
                GO_TO();
            break;
        }
        case DO_TAKE:
            js_next_iteration(top - 3, &value);
            *top++ = value;
            at++;
            break;
        case DO_TAKE_ALL: {
            js_value item, all = js_new_array();
            while (js_next_iteration(top - 3, &item)) {
                js_append(all, item);
                js_check_time();
            }
            *top++ = all;
            at++;
            break;
        }
        case DO_END_OF:
            js_end_iteration(top - 3);
            top -= 3;
            at++;
            break;
        case INSTRUCTION_COUNT:
            break;
        }
    }
}

static void end_iteration(void *state)
{
    js_end_iteration(state);
}

/* Look where an exception is caught. Returns false if C has to deal with it. */
static bool find_handler(const struct js_frame *entry)
{
    for (;;) {
        struct js_frame *frame = js.frame;
        js_value *first = slots_of(frame) + frame->code->slot_count;
        while (js.top > first) {
            js_value value = *--js.top;
            if (!js_is(value, JS_MARKER))
                continue;
            enum marker type = marker_type(value);
            if (type == MARK_FINALLY || (type == MARK_CATCH && !js_is(js.thrown, JS_MARKER))) {
                *js.top++ = js.thrown;
                js.thrown = JS_UNDEFINED;
                frame->at = frame->code->instructions + (uint32_t)value;
                return true;
            }
            if (type == MARK_ITERATOR) {
                js_value thrown = js.thrown, ignored;
                js.top++; /* so that it is still found if memory is freed */
                js_attempt(end_iteration, js.top - 3, &ignored);
                js.top -= 3;
                js.thrown = thrown;
            }
        }
        js.top = frame->arguments - 2;
        js.frame = frame->outer;
        if (frame == entry)
            return false;
    }
}

/* Run a function until it returns. `has_thrown`: start with the exception in js.thrown. */
static js_value run(struct js_frame *entry, bool has_thrown)
{
    struct js_attempt attempt = { .outer = js.attempt };
    js.attempt = &attempt;
    if (__builtin_setjmp(attempt.way_out))
        js.attempt->has_thrown = true;
    else
        attempt.has_thrown = has_thrown;
    /* From here on, this is also where exceptions arrive. */
    struct js_attempt *this = js.attempt;
    if (this->has_thrown && !find_handler(entry)) {
        js.attempt = this->outer;
        js_throw_value(js.thrown);
    }
    js_value result = execute();
    js.attempt = this->outer;
    return result;
}
