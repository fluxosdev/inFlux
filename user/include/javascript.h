#pragma once

#include <influx.h>

/*
 * The library for JavaScript, which is in user/javascript. It knows the language and what belongs
 * to it, such as arrays and regular expressions, but nothing about web pages. Those add functions
 * and objects of their own.
 *
 * There is one world of scripts at a time, between js_open() and js_close(). Everything in it is
 * freed at the end, and before that by looking now and then for what cannot be reached any more.
 * That only happens while a script is running, and everything that is on the stack of this process
 * is kept. So functions written in C can have values in local variables. Values that are elsewhere
 * have to be marked by the function `mark` of the host.
 *
 * A function that fails throws an exception, which means that it does not return. It goes on where
 * the script catches it, or else js_attempt() returns false.
 */

/* Anything that a script can have in a variable. A number is a double as it is. Everything else has
 * a pattern that no result of a calculation has: 16 bits for the type, and then maybe an
 * address. */
typedef uint64_t js_value;

enum js_type {
    JS_SPECIAL = 0xFFF9, /* the ones below */
    JS_STRING = 0xFFFA,
    JS_SYMBOL = 0xFFFB,
    JS_OBJECT = 0xFFFC,
    JS_MARKER = 0xFFFD,  /* only on the stack of run.c */
};

#define JS_UNDEFINED ((js_value)JS_SPECIAL << 48)
#define JS_NULL      (JS_UNDEFINED + 1)
#define JS_FALSE     (JS_UNDEFINED + 2)
#define JS_TRUE      (JS_UNDEFINED + 3)
#define JS_EMPTY     (JS_UNDEFINED + 4) /* there is nothing. Scripts never see this. */

struct js_string;
struct js_object;

static inline bool js_is(js_value value, enum js_type type)
{
    return value >> 48 == type;
}

static inline bool js_is_number(js_value value)
{
    return value < (js_value)JS_SPECIAL << 48;
}

static inline bool js_is_nothing(js_value value) /* undefined or null */
{
    return value == JS_UNDEFINED || value == JS_NULL;
}

static inline js_value js_number(double number)
{
    js_value value;
    if (number != number)
        number = __builtin_nan(""); /* there are many, and some look like other values */
    memcpy(&value, &number, sizeof(value));
    return value;
}

static inline double js_as_number(js_value value)
{
    double number;
    memcpy(&number, &value, sizeof(number));
    return number;
}

static inline js_value js_boolean(bool value)
{
    return value ? JS_TRUE : JS_FALSE;
}

static inline void *js_address(js_value value)
{
    return (void *)(value & 0xFFFFFFFFFFFF);
}

static inline struct js_object *js_as_object(js_value value)
{
    return js_address(value);
}

static inline js_value js_from_object(const struct js_object *object)
{
    return (js_value)JS_OBJECT << 48 | (js_value)object;
}

static inline js_value js_from_string(const struct js_string *string)
{
    return (js_value)JS_STRING << 48 | (js_value)string;
}

/* --- The world ------------------------------------------------------------- */

enum js_failure { JS_NO_MEMORY, JS_NO_TIME };

/* What the program does for the scripts. */
struct js_host {
    void *(*get_memory)(size_t size); /* as malloc() */
    /* The scripts cannot go on. This must not return, and js_close() is all that works after it. */
    void (*fail)(enum js_failure failure) __attribute__((noreturn));
    void (*mark)(void);               /* call js_mark() for all values that are still needed */
    /* The next two are about objects from js_host_object(): one can still be reached, so call
     * js_mark() for what belongs to it, and one is freed. */
    void (*reached)(void *data, int type);
    void (*lost)(void *data, int type);
    /* Get the value of a global variable that no script has. Returns false if there is none. */
    bool (*find)(const char *name, js_value *value);
    /* Something has been thrown that no script catches. */
    void (*report)(const char *message);
    char *stack_start, *stack_end;    /* what scripts can use of the stack. It starts at the lowest
                                       * address, and what is above the end is not looked at. */
    int time_limit;                   /* in milliseconds, for everything that is done at once */
};

/* The structure has to stay where it is. */
void js_open(const struct js_host *host);
void js_close(void);

/* Start to count the time. This is for whoever calls scripts, and not for what these call. */
void js_start_time(void);

/* Read and run a script. It is UTF-8. `line` is where it starts in its file. */
js_value js_run(const char *text, size_t length, const char *name, int line);

/* `changed` reports phase changes and must not be NULL. Nested calls and evals count as execution. */
enum js_phase { JS_PARSE, JS_COMPILE, JS_EXECUTE, JS_PHASE_END };
typedef void (*js_phase_changed)(enum js_phase phase, void *context);
js_value js_run_traced(const char *text, size_t length, const char *name, int line,
                       js_phase_changed changed, void *context);
/* Make a function of a text. `parameters` is a list with commas. */
js_value js_compile_function(const char *parameters, const char *text, size_t length,
                             const char *name, int line);
/* Do what promises have left to do. Problems are reported. */
void js_run_jobs(void);

/* Call a function that can throw an exception. If it does, this returns false. */
bool js_attempt(void (*work)(void *context), void *context, js_value *exception);
/* Tell the host about it. */
void js_report(js_value exception);

void js_mark(js_value value);

/* Throws an exception if the stack is nearly full. This is for functions that call themselves. */
void js_check_stack(void);

/* --- Values ------------------------------------------------------------------ */

js_value js_text(const char *text, size_t length); /* UTF-8 */
js_value js_word(const char *text);
/* The other way round, for any value. There is a terminator. The memory is only valid until the
 * next script runs. */
const char *js_to_text(js_value value, size_t *length);

double js_to_number(js_value value);
double js_to_integer(js_value value); /* without a fraction, and 0 if it is not a number */
int32_t js_to_int32(js_value value);  /* the lowest bits */
bool js_to_boolean(js_value value);

js_value js_get(js_value object, const char *name);
void js_set(js_value object, const char *name, js_value value);
js_value js_get_at(js_value object, uint32_t index);

js_value js_new_object(void);
js_value js_new_array(void);
void js_append(js_value array, js_value value);

js_value js_buffer(const void *bytes, size_t length);
/* The bytes of an ArrayBuffer, or NULL for another kind of value. */
const void *js_buffer_bytes(js_value value, size_t *length);

bool js_is_function(js_value value);
js_value js_call(js_value function, js_value self, const js_value arguments[], int count);

enum js_error { JS_ERROR, JS_TYPE_ERROR, JS_RANGE_ERROR, JS_SYNTAX_ERROR, JS_REFERENCE_ERROR,
                JS_ERRORS };

_Noreturn void js_throw(enum js_error type, const char *format, ...)
    __attribute__((format(printf, 2, 3)));
_Noreturn void js_throw_value(js_value value);

/* --- Functions in C ------------------------------------------------------------ */

/* `arguments` has at least as many values as the function says that it has parameters. `count` is
 * how many there really are. `option` is what the list below says. */
typedef js_value js_native(js_value self, js_value *arguments, int count, int option);

#define JS_FUNCTION(name)                                                                        \
    static js_value name(__attribute__((unused)) js_value self,                                  \
                         __attribute__((unused)) js_value *arguments,                            \
                         __attribute__((unused)) int count, __attribute__((unused)) int option)

/* What a list of members does not need can be left out at the end of each. */
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

struct js_member {
    const char *name; /* "@@" before it means a symbol, such as @@iterator */
    js_native *function; /* or the one to read it, for a property */
    int parameters;      /* or -1 for a property */
    int option;
    js_native *setter;   /* for a property, or NULL */
};

void js_add_members(js_value object, const struct js_member members[], size_t count);
#define JS_ADD_MEMBERS(object, members)                                                          \
    js_add_members(object, members, sizeof(members) / sizeof((members)[0]))

js_value js_new_function(const char *name, js_native *function, int parameters, int option);

/* Add a class to the global object. Objects get what is in its prototype, which this returns. The
 * function makes a new object. If it is NULL, scripts cannot do that. `parent` is another
 * prototype, or JS_UNDEFINED. */
js_value js_add_class(const char *name, js_native *function, int parameters, js_value parent);

js_value js_global(void);
/* Set the global object's interface prototype and fix both prototype links before scripts run. */
void js_set_global_prototype(js_value prototype);

/* An object that stands for something of the host. `type` is any number but 0. */
js_value js_host_object(js_value prototype, void *data, int type);
/* For the function of a class: the prototype for the new object. It is another one than that of the
 * class if a class of a script extends it. */
js_value js_made_prototype(js_value prototype);
/* Returns NULL if it is not such an object, or of another type. */
void *js_host_data(js_value value, int type);
/* Whether the script has added anything to an object. */
bool js_has_properties(js_value object);

/* An object whose properties are not known before. Both functions return false if it is none of
 * theirs, and then the object works like any other. `value` is JS_EMPTY to delete it. */
struct js_names {
    bool (*get)(void *data, const char *name, js_value *value);
    bool (*set)(void *data, const char *name, js_value value);
    void (*list)(void *data, js_value array); /* append all names, or NULL */
};

void js_set_names(js_value object, const struct js_names *names);
