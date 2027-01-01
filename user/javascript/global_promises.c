#include "engine.h"

/*
 * Promises, asynchronous functions and generators. What has to be done when a promise is settled is
 * never done at once, but becomes a job. js_run_jobs() does them when no script is running.
 */

/* Something that waits for a promise. */
struct reaction {
    struct reaction *next;
    js_value functions[2]; /* for a value and for an error, or undefined */
    js_value target;       /* the promise for what they return, or a generator that goes on */
};

struct js_promise {
    enum { PROMISE_WAITING, PROMISE_DONE, PROMISE_FAILED } state;
    bool is_handled; /* somebody looks at the error */
    js_value value;
    struct reaction *first, *last;
};

struct job {
    enum { JOB_REACTION, JOB_FOLLOW, JOB_FUNCTION } type;
    bool has_failed;
    js_value function, target, value;
};

static struct {
    struct job *jobs; /* in a ring */
    uint32_t first, count, room;
    js_value *failed; /* promises with an error that nobody had looked at when it came */
    uint32_t failed_count, failed_room;
} queue;

static void add_job(struct job job)
{
    if (queue.count == queue.room) {
        uint32_t room = queue.room ? 2 * queue.room : 16;
        struct job *jobs = js_memory_get(room * sizeof(*jobs));
        for (uint32_t i = 0; i < queue.count; i++)
            jobs[i] = queue.jobs[(queue.first + i) % queue.room];
        js_memory_free(queue.jobs, queue.room * sizeof(*jobs));
        queue.jobs = jobs;
        queue.first = 0;
        queue.room = room;
    }
    queue.jobs[(queue.first + queue.count++) % queue.room] = job;
}

void js_jobs_mark(void)
{
    for (uint32_t i = 0; i < queue.count; i++) {
        const struct job *job = &queue.jobs[(queue.first + i) % queue.room];
        js_mark(job->function);
        js_mark(job->target);
        js_mark(job->value);
    }
    for (uint32_t i = 0; i < queue.failed_count; i++)
        js_mark(queue.failed[i]);
}

void js_jobs_free(void)
{
    memset(&queue, 0, sizeof(queue)); /* the memory is freed with everything else */
}

/* --- Promises --------------------------------------------------------------------------- */

static struct js_object *new_promise(void)
{
    struct js_object *object = js_make(CLASS_PROMISE, js.promise_prototype);
    struct js_promise *promise = js_memory_get(sizeof(*promise));
    *promise = (struct js_promise){ .value = JS_UNDEFINED };
    object->promise = promise;
    return object;
}

js_value js_new_promise(void)
{
    js_value target = js.new_target;
    js.new_target = JS_UNDEFINED;
    struct js_object *promise = new_promise();
    js.new_target = target;
    return js_from_object(promise);
}

void js_promise_mark(const struct js_promise *promise)
{
    if (!promise)
        return;
    js_mark(promise->value);
    for (const struct reaction *reaction = promise->first; reaction; reaction = reaction->next) {
        js_mark(reaction->functions[0]);
        js_mark(reaction->functions[1]);
        js_mark(reaction->target);
    }
}

void js_promise_free(struct js_promise *promise)
{
    while (promise && promise->first) {
        struct reaction *reaction = promise->first;
        promise->first = reaction->next;
        js_memory_free(reaction, sizeof(*reaction));
    }
    js_memory_free(promise, sizeof(*promise));
}

static void add_reaction(js_value promise, js_value on_done, js_value on_failed, js_value target)
{
    struct js_promise *from = js_as_object(promise)->promise;
    from->is_handled = true;
    if (from->state != PROMISE_WAITING) {
        bool has_failed = from->state == PROMISE_FAILED;
        add_job((struct job){ JOB_REACTION, has_failed, has_failed ? on_failed : on_done, target,
                              from->value });
        return;
    }
    struct reaction *reaction = js_memory_get(sizeof(*reaction));
    *reaction = (struct reaction){ NULL, { on_done, on_failed }, target };
    *(from->last ? &from->last->next : &from->first) = reaction;
    from->last = reaction;
}

/* The promise has its final value. */
static void finish(js_value promise, js_value value, bool has_failed)
{
    struct js_promise *target = js_as_object(promise)->promise;
    if (target->state != PROMISE_WAITING)
        return;
    target->state = has_failed ? PROMISE_FAILED : PROMISE_DONE;
    target->value = value;
    while (target->first) {
        struct reaction *reaction = target->first;
        add_job((struct job){ JOB_REACTION, has_failed, reaction->functions[has_failed],
                              reaction->target, value });
        target->first = reaction->next;
        js_memory_free(reaction, sizeof(*reaction));
    }
    target->last = NULL;
    if (!has_failed || target->is_handled)
        return;
    if (queue.failed_count == queue.failed_room) {
        uint32_t room = queue.failed_room ? 2 * queue.failed_room : 8;
        queue.failed = js_memory_resize(queue.failed, queue.failed_room * sizeof(js_value),
                                        room * sizeof(js_value));
        queue.failed_room = room;
    }
    queue.failed[queue.failed_count++] = promise;
}

static void get_then(void *context)
{
    js_value *value = context;
    *value = js_get_atom(*value, js.names.then);
}

void js_settle(js_value promise, js_value value, bool is_rejected)
{
    js_value then = value, error;
    if (is_rejected || !js_is(value, JS_OBJECT)) {
        finish(promise, value, is_rejected);
    } else if (value == promise) {
        finish(promise, js_error_new(JS_TYPE_ERROR, js_word_atom("a promise waits for itself")),
               true);
    } else if (!js_attempt(get_then, &then, &error)) {
        finish(promise, error, true);
    } else if (js_is_function(then)) { /* it is a promise itself, so the value of that counts */
        add_job((struct job){ JOB_FOLLOW, false, then, promise, value });
    } else {
        finish(promise, value, false);
    }
}

/* One of the two functions that settle a promise. Only the first call of either counts, for which
 * they share an object. */
JS_FUNCTION(settle)
{
    struct js_object *shared = js_as_object(arguments[0]);
    if (shared->primitive == JS_FALSE) {
        shared->primitive = JS_TRUE;
        js_settle(self, arguments[1], option);
    }
    return JS_UNDEFINED;
}

static void make_functions(js_value promise, js_value functions[2])
{
    struct js_object *shared = js_object_new(CLASS_PRIMITIVE, NULL);
    shared->primitive = JS_FALSE;
    js_value value = js_from_object(shared);
    functions[0] = js_bind(js_new_function("resolve", settle, 2, 0), promise, &value, 1);
    functions[1] = js_bind(js_new_function("reject", settle, 2, 1), promise, &value, 1);
}

static js_value to_promise(js_value value)
{
    if (js_is_class(value, CLASS_PROMISE))
        return value;
    js_value promise = js_new_promise();
    js_settle(promise, value, false);
    return promise;
}

static js_value then(js_value promise, js_value on_done, js_value on_failed)
{
    js_value result = js_new_promise();
    add_reaction(promise, on_done, on_failed, result);
    return result;
}

/* --- Asynchronous functions ----------------------------------------------------------------- */

struct step {
    struct js_object *generator;
    enum js_resume how;
    js_value value;
    bool is_done;
};

static void do_step(void *context)
{
    struct step *step = context;
    step->value = js_resume(step->generator, step->how, step->value, &step->is_done);
}

void js_go_on(struct js_object *generator, enum js_resume how, js_value value)
{
    struct step step = { generator, how, value, false };
    js_value promise = generator->generator->promise, error;
    if (!js_attempt(do_step, &step, &error))
        js_settle(promise, error, true);
    else if (step.is_done)
        js_settle(promise, step.value, false);
    else
        add_reaction(to_promise(step.value), JS_UNDEFINED, JS_UNDEFINED,
                     js_from_object(generator));
}

/* --- Jobs ------------------------------------------------------------------------------------- */

static void do_job(void *context)
{
    struct job *job = context;
    js_value functions[2];
    switch (job->type) {
    case JOB_FUNCTION:
        js_call(job->function, JS_UNDEFINED, NULL, 0);
        break;
    case JOB_FOLLOW:
        make_functions(job->target, functions);
        js_call(job->function, job->value, functions, 2);
        break;
    case JOB_REACTION:
        if (js_is_class(job->target, CLASS_GENERATOR))
            js_go_on(js_as_object(job->target), job->has_failed ? RESUME_THROW : RESUME_NEXT,
                     job->value);
        else if (js_is_function(job->function))
            js_settle(job->target, js_call(job->function, JS_UNDEFINED, &job->value, 1), false);
        else
            js_settle(job->target, job->value, job->has_failed);
        break;
    }
}

void js_run_jobs(void)
{
    js_value error;
    do {
        while (queue.count > 0) {
            struct job job = queue.jobs[queue.first];
            queue.first = (queue.first + 1) % queue.room;
            queue.count--;
            js_check_time();
            if (js_attempt(do_job, &job, &error))
                continue;
            if (job.type == JOB_FUNCTION)
                js_report(error);
            else
                js_settle(job.target, error, true);
        }
        for (uint32_t i = 0; i < queue.failed_count; i++) {
            js_value promise = queue.failed[i];
            if (!js_as_object(promise)->promise->is_handled)
                js_report(js_as_object(promise)->promise->value);
        }
        queue.failed_count = 0;
    } while (queue.count > 0);
}

/* --- What scripts see ------------------------------------------------------------------------- */

static js_value need_promise(js_value self)
{
    if (!js_is_class(self, CLASS_PROMISE) || !js_as_object(self)->promise)
        js_throw(JS_TYPE_ERROR, "this is no promise");
    return self;
}

struct starting {
    js_value function;
    js_value functions[2];
};

static void start(void *context)
{
    struct starting *starting = context;
    js_call(starting->function, JS_UNDEFINED, starting->functions, 2);
}

JS_FUNCTION(promise_new)
{
    if (js.new_target == JS_UNDEFINED || !js_is_function(arguments[0]))
        js_throw(JS_TYPE_ERROR, "a promise has to be made with new and a function");
    js_value promise = js_from_object(new_promise()), error;
    struct starting starting = { .function = arguments[0] };
    make_functions(promise, starting.functions);
    if (!js_attempt(start, &starting, &error))
        js_call(starting.functions[1], JS_UNDEFINED, &error, 1);
    return promise;
}

JS_FUNCTION(promise_then)
{
    return then(need_promise(self), arguments[0], arguments[1]);
}

JS_FUNCTION(promise_catch)
{
    js_value values[2] = { JS_UNDEFINED, arguments[0] };
    return js_call_method(self, "then", values, 2);
}

/* `self` is the value from before. */
JS_FUNCTION(give_back)
{
    if (option)
        js_throw_value(self);
    return self;
}

/* `self` is the function for finally(). Its value does not matter, but it can be a promise. */
JS_FUNCTION(do_finally)
{
    js_value result = to_promise(js_call(self, JS_UNDEFINED, NULL, 0));
    js_value function = js_bind(js_new_function("", give_back, 0, option), arguments[0], NULL, 0);
    return then(result, function, JS_UNDEFINED);
}

JS_FUNCTION(promise_finally)
{
    need_promise(self);
    if (!js_is_function(arguments[0]))
        return then(self, arguments[0], arguments[0]);
    return then(self, js_bind(js_new_function("", do_finally, 1, 0), arguments[0], NULL, 0),
                js_bind(js_new_function("", do_finally, 1, 1), arguments[0], NULL, 0));
}

JS_FUNCTION(promise_resolve)
{
    if (!option)
        return to_promise(arguments[0]);
    js_value promise = js_new_promise();
    js_settle(promise, arguments[0], true);
    return promise;
}

JS_FUNCTION(promise_with_functions)
{
    js_value result = js_new_object(), promise = js_new_promise(), functions[2];
    make_functions(promise, functions);
    js_set(result, "promise", promise);
    js_set(result, "resolve", functions[0]);
    js_set(result, "reject", functions[1]);
    return result;
}

enum { COMBINE_ALL, COMBINE_ALL_SETTLED, COMBINE_ANY, COMBINE_RACE };

/* `self` is an array: the promise for everything, the values, and how many are missing. The first
 * argument is which one it is, the second one the way, as above with 8 for an error. */
JS_FUNCTION(combine_step)
{
    struct js_object *shared = js_as_object(self), *values = js_as_object(shared->items[1]);
    uint32_t index = (uint32_t)js_as_number(arguments[0]);
    int way = (int)js_as_number(arguments[1]);
    bool has_failed = way & 8;
    js_value value = arguments[2];
    way &= 7;
    if (way == COMBINE_RACE || way == (has_failed ? COMBINE_ALL : COMBINE_ANY)) {
        js_settle(shared->items[0], value, has_failed); /* one is enough */
        return JS_UNDEFINED;
    }
    if (way == COMBINE_ALL_SETTLED) {
        js_value entry = js_new_object();
        js_set(entry, "status", js_word(has_failed ? "rejected" : "fulfilled"));
        js_set(entry, has_failed ? "reason" : "value", value);
        value = entry;
    }
    values->items[index] = value;
    double missing = js_as_number(shared->items[2]) - 1;
    shared->items[2] = js_number(missing);
    if (missing > 0)
        return JS_UNDEFINED;
    if (way == COMBINE_ANY) {
        js_value error = js_error_new(JS_ERROR, js_word_atom("all promises have failed"));
        js_set(error, "name", js_word("AggregateError"));
        js_set(error, "errors", shared->items[1]);
        js_settle(shared->items[0], error, true);
    } else {
        js_settle(shared->items[0], shared->items[1], false);
    }
    return JS_UNDEFINED;
}

struct combining {
    js_value iterable, shared;
    int way;
};

static void combine(void *context)
{
    const struct combining *combining = context;
    struct js_object *shared = js_as_object(combining->shared);
    struct js_object *values = js_as_object(shared->items[1]);
    js_value state[3], item;
    js_value function = js_new_function("", combine_step, 3, 0);
    js_start_iteration(combining->iterable, state);
    for (uint32_t i = 0; js_next_iteration(state, &item); i++) {
        js_value functions[2];
        js_check_time();
        for (int has_failed = 0; has_failed < 2; has_failed++) {
            js_value first[2] = { js_number(i), js_number(combining->way | 8 * has_failed) };
            functions[has_failed] = js_bind(function, combining->shared, first, 2);
        }
        js_array_push(values, JS_UNDEFINED);
        shared->items[2] = js_number(js_as_number(shared->items[2]) + 1);
        js_call_method(to_promise(item), "then", functions, 2);
    }
    if (values->length == 0 && combining->way != COMBINE_RACE)
        js_settle(shared->items[0], shared->items[1], false);
}

JS_FUNCTION(promise_combine)
{
    js_value parts[3] = { js_new_promise(), js_new_array(), js_number(0) }, error;
    struct combining combining = { arguments[0], js_from_object(js_array_from(parts, 3)),
                                   option };
    if (!js_attempt(combine, &combining, &error))
        js_settle(parts[0], error, true);
    return parts[0];
}

JS_FUNCTION(queue_function)
{
    if (!js_is_function(arguments[0]))
        js_throw(JS_TYPE_ERROR, "queueMicrotask() needs a function");
    add_job((struct job){ JOB_FUNCTION, false, arguments[0], JS_UNDEFINED, JS_UNDEFINED });
    return JS_UNDEFINED;
}

/* `option` is how it goes on. */
JS_FUNCTION(generator_resume)
{
    bool is_done = true;
    if (!js_is_class(self, CLASS_GENERATOR) || !js_as_object(self)->generator)
        js_throw(JS_TYPE_ERROR, "this is no generator");
    js_value value = js_resume(js_as_object(self), (enum js_resume)option, arguments[0], &is_done);
    return js_iterator_result(value, is_done);
}

void js_add_promises(void)
{
    static const struct js_member functions[] = {
        { "resolve", promise_resolve, 1 },
        { "reject", promise_resolve, 1, 1 },
        { "all", promise_combine, 1, COMBINE_ALL },
        { "allSettled", promise_combine, 1, COMBINE_ALL_SETTLED },
        { "any", promise_combine, 1, COMBINE_ANY },
        { "race", promise_combine, 1, COMBINE_RACE },
        { "withResolvers", promise_with_functions, 0 },
    };
    static const struct js_member members[] = {
        { "then", promise_then, 2 },
        { "catch", promise_catch, 1 },
        { "finally", promise_finally, 1 },
    };
    static const struct js_member generator_members[] = {
        { "next", generator_resume, 1, RESUME_NEXT },
        { "return", generator_resume, 1, RESUME_RETURN },
        { "throw", generator_resume, 1, RESUME_THROW },
    };
    struct js_object *constructor = js_add_class_for("Promise", promise_new, 1,
                                                     js.promise_prototype);
    js_value generator = js_from_object(js.generator_prototype);
    JS_ADD_MEMBERS(js_from_object(constructor), functions);
    JS_ADD_MEMBERS(js_from_object(js.promise_prototype), members);
    js_put(js.promise_prototype, js_from_symbol(js.to_string_tag), js_word("Promise"),
           PROPERTY_CONFIGURABLE);
    js_put_word(js.global, "queueMicrotask",
                js_new_function("queueMicrotask", queue_function, 1, 0), PROPERTY_HIDDEN);
    JS_ADD_MEMBERS(generator, generator_members);
    js_put(js.generator_prototype, js_from_symbol(js.to_string_tag), js_word("Generator"),
           PROPERTY_CONFIGURABLE);
    js.generator_next = js_get_atom(generator, js.names.next);
}
