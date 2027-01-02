#pragma once

#include <javascript.h>
#include <math.h>

/*
 * What the parts of the library have in common. A script goes through them in this order:
 *
 *   lexer.c     splits the text into words, numbers and so on, for...
 *   parser.c    ...which makes a tree of it
 *   compiler.c  turns the tree into instructions for a machine with a stack, which...
 *   run.c       ...carries them out
 *
 * They use memory from heap.c, which also finds out what is not needed any more, strings.c for
 * text, numbers.c for writing and reading numbers, and objects.c for objects and their properties.
 * What scripts find there from the start is in the files whose names start with "global_", and
 * regular expressions are in regexp.c. world.c starts and ends everything.
 */

/* --- heap.c ------------------------------------------------------------------ */

/* Everything that scripts can reach is a cell: a structure that starts with its kind, and a mark
 * for those that are still needed. */
enum js_kind {
    KIND_FREE, /* it is not used */
    KIND_STRING,
    KIND_SYMBOL,
    KIND_OBJECT,
    KIND_BOX,
    KIND_ACCESSOR,
    KIND_CODE,
    KIND_SOURCE,
};

struct js_cell {
    uint8_t kind;
    bool is_marked;
};

#define MAX_CELL 512

/* So many bytes are used before the first search for what is not needed any more. */
#define JS_FIRST_LIMIT (8ul << 20)

/* Get a cell of up to MAX_CELL bytes, which are zeros. This and the next ones never return NULL, as
 * the scripts end if there is not enough memory. Nothing is freed by them either. */
void *js_cell_get(enum js_kind kind, size_t size);
/* Memory that belongs to a cell, or that is only needed for a time. Whoever frees it has to know
 * the size. It is not filled with zeros. */
void *js_memory_get(size_t size);
void js_memory_free(void *memory, size_t size);
void *js_memory_resize(void *memory, size_t old_size, size_t size);

/* Look for what is not needed any more, if it is time for that. This may only be called where
 * nothing but the stack refers to new cells. */
void js_collect_maybe(void);
void js_mark_cell(const void *cell); /* or NULL */
/* Mark everything in a part of the memory that looks like a value or an address. */
void js_mark_words(const void *start, const void *end);
void js_strings_forget(void); /* in strings.c, for atoms that are not marked */
void js_heap_close(void);

/* --- strings.c --------------------------------------------------------------- */

/* A text in UTF-16. If there are only ASCII characters, each takes one byte, and otherwise two. So
 * the same texts always have the same form. A string can also consist of two others, which are only
 * put together when somebody looks at it. An atom is a string that is only there once, so that two
 * of them can be compared by their addresses. */
struct js_string {
    struct js_cell cell;
    bool is_wide, is_atom;
    bool is_split;   /* `left` and `right` are what counts */
    bool is_outside; /* the characters are not in the cell itself */
    bool is_private; /* an atom for a #name of a class, which is another one than that of the text */
    uint32_t length;
    uint32_t hash;  /* for atoms */
    uint32_t index; /* the number if this is one that arrays can have as an index, or NO_INDEX */
    union {
        struct {
            union {
                char *bytes;
                uint16_t *units;
            };
            struct js_string *next; /* atom in the same list */
        };
        struct {
            struct js_string *left, *right;
        };
    };
    char inside[];
};

#define NO_INDEX   0xFFFFFFFFu
#define MAX_LENGTH 0x1FFFFFFFu

struct js_symbol {
    struct js_cell cell;
    struct js_string *description; /* or NULL */
};

static inline js_value js_from_symbol(const struct js_symbol *symbol)
{
    return (js_value)JS_SYMBOL << 48 | (js_value)symbol;
}

static inline struct js_symbol *js_as_symbol(js_value value)
{
    return js_address(value);
}

static inline struct js_string *js_as_string(js_value value)
{
    return js_address(value);
}

/* An empty string of this length, to be filled by whoever calls this. If it is wide, something in
 * it has to be. */
struct js_string *js_string_new(size_t length, bool is_wide);
struct js_string *js_string_from(const char *text, size_t length); /* UTF-8 */
struct js_string *js_string_from_units(const uint16_t *units, size_t length);
struct js_string *js_string_from_unit(uint16_t unit);
struct js_string *js_string_part(struct js_string *string, size_t start, size_t length);
struct js_string *js_string_join(struct js_string *a, struct js_string *b);
/* Put the parts together if it is split. This has to come before its characters are used. */
struct js_string *js_string_whole(struct js_string *string);
bool js_string_equal(struct js_string *a, struct js_string *b);
int js_string_compare(struct js_string *a, struct js_string *b);
/* The position of a text from a position on, or -1. The last one looks for the last one that is not
 * after it. */
int64_t js_string_find(struct js_string *string, struct js_string *wanted, size_t from);
int64_t js_string_find_last(struct js_string *string, struct js_string *wanted, size_t from);

static inline uint16_t js_unit(const struct js_string *string, size_t index)
{
    return string->is_wide ? string->units[index] : (uint8_t)string->bytes[index];
}

/* The character at a position, which can be two units. */
uint32_t js_character(const struct js_string *string, size_t index, size_t *length);

struct js_string *js_atom(const char *text, size_t length); /* UTF-8 */
struct js_string *js_word_atom(const char *text);
struct js_string *js_atom_from(struct js_string *string);
struct js_string *js_atom_from_index(uint32_t index);
/* The one for a #name of a class. Scripts must not get it as a value. */
struct js_string *js_private_atom(struct js_string *string);

bool js_is_space(uint32_t unit); /* a blank or the end of a line */
bool js_is_name_start(uint32_t character);
bool js_is_name_part(uint32_t character);
uint32_t js_lower(uint32_t character);
uint32_t js_upper(uint32_t character);
/* Where a character is among some ASCII characters, or NULL. */
const char *js_find_letter(const char *letters, uint32_t character);

/* A text that is put together. */
struct js_builder {
    uint16_t *units; /* or NULL as long as everything is ASCII */
    char *bytes;
    size_t length, room;
};

void js_put_unit(struct js_builder *builder, uint16_t unit);
void js_put_character(struct js_builder *builder, uint32_t character);
void js_put_text(struct js_builder *builder, const char *text); /* ASCII */
void js_put_string(struct js_builder *builder, struct js_string *string);
void js_put_part(struct js_builder *builder, struct js_string *string, size_t start, size_t length);
/* This also frees the memory of it. */
struct js_string *js_builder_finish(struct js_builder *builder);
void js_builder_free(struct js_builder *builder);

/* --- numbers.c --------------------------------------------------------------- */

#define MAX_NUMBER_TEXT 128

/* Write a number in the shortest way from which it can be read again. Returns the length. */
size_t js_write_number(double number, char text[MAX_NUMBER_TEXT]);
#define MAX_DIGITS_TEXT 1200
size_t js_write_number_in(double number, int base, char text[MAX_DIGITS_TEXT]);
enum js_number_form { NUMBER_FIXED, NUMBER_EXPONENT, NUMBER_PRECISION };
/* With this many digits, at most 100: after the point, or in all. */
size_t js_write_number_as(double number, enum js_number_form form, int digits, char text[512]);

/* Read a number at the start of a text. Returns how many characters it has, or 0. */
size_t js_read_number(const char *text, size_t length, double *number);
/* All of the text, with blanks around it, also such as 0x1F. Returns a NaN if it is something
 * else. */
double js_read_all(const char *text, size_t length);
double js_read_digits(const char *text, size_t length, int base);

/* --- objects.c ---------------------------------------------------------------- */

enum js_class {
    CLASS_OBJECT,
    CLASS_ARRAY,
    CLASS_ARGUMENTS,
    CLASS_FUNCTION,
    CLASS_NATIVE,
    CLASS_BOUND,
    CLASS_ERROR,
    CLASS_PRIMITIVE, /* a number, string, boolean or symbol as an object */
    CLASS_DATE,
    CLASS_REGEXP,
    CLASS_MAP,
    CLASS_SET,
    CLASS_ITERATOR,
    CLASS_ENUMERATOR, /* for for-in, which scripts never see */
    CLASS_PROMISE,
    CLASS_GENERATOR,
    CLASS_BUFFER,
    CLASS_VIEW,       /* numbers in a buffer, such as a Uint8Array */
    CLASS_DATA_VIEW,
    CLASS_PROXY,
    CLASS_HOST,
};

#define PROPERTY_WRITABLE     1
#define PROPERTY_ENUMERABLE   2
#define PROPERTY_CONFIGURABLE 4
#define PROPERTY_ACCESSOR     8 /* the value is a struct js_accessor */
#define PROPERTY_FLAGS        15
#define PROPERTY_USUAL        (PROPERTY_WRITABLE | PROPERTY_ENUMERABLE | PROPERTY_CONFIGURABLE)
#define PROPERTY_HIDDEN       (PROPERTY_WRITABLE | PROPERTY_CONFIGURABLE)

/* The address of an atom or symbol as the name, with the flags in the lowest bits, which are always
 * 0 there. The name is 0 if the property has been deleted. */
struct js_property {
    uintptr_t name;
    js_value value;
};

struct js_accessor {
    struct js_cell cell;
    js_value getter, setter; /* or JS_UNDEFINED */
};

/* A variable that functions inside of the one that it belongs to can use as well. */
struct js_box {
    struct js_cell cell;
    js_value value;
};

struct js_object {
    struct js_cell cell;
    uint8_t class;
    bool is_closed;      /* no properties can be added */
    bool fixed_prototype;
    bool is_constructor;
    uint32_t count, room; /* of the properties. The first one includes those that are deleted */
    struct js_object *prototype; /* or NULL */
    struct js_property *properties; /* if there is room for many, a table to find them follows */
    union {
        struct {
            js_value *items; /* some can be JS_EMPTY, and so are those after `item_room` */
            uint32_t length, item_room;
        };
        struct {
            struct js_code *code;
            struct js_box **boxes;  /* the variables of other functions that it uses */
            struct js_object *home; /* where a method belongs, or NULL */
            uint32_t box_count;
        };
        struct {
            js_native *native;
            int parameters, option;
        };
        struct {
            struct js_object *target;
            js_value *bound; /* `self`, and then the arguments */
            uint32_t bound_count;
        };
        js_value primitive;
        double time; /* of a date, in milliseconds since 1970, or a NaN */
        struct {
            struct js_string *source;
            struct js_program *program;
        };
        struct js_table *table;     /* of a map or set */
        struct {
            js_value iterated;      /* or JS_UNDEFINED when it is at the end */
            uint32_t position;
            uint8_t iterator, yields; /* see global_arrays.c */
        };
        struct js_promise *promise;
        struct js_generator *generator;
        struct {
            struct js_object *proxied, *handler; /* the latter is NULL after the end */
        };
        struct {
            uint8_t *bytes;
            uint32_t byte_count;
        };
        struct {
            struct js_object *buffer;
            uint32_t offset, view_length; /* in bytes, and how many numbers there are */
            uint8_t view;                 /* an enum js_view_kind */
        };
        struct {
            void *data;
            const struct js_names *names; /* or NULL */
            int type;
        };
    };
};

struct js_object *js_object_new(enum js_class class, struct js_object *prototype);
struct js_object *js_array_new(uint32_t length);
struct js_object *js_array_from(const js_value values[], uint32_t count);
void js_array_push(struct js_object *array, js_value value);
void js_array_resize(struct js_object *array, uint32_t length);
/* For heap.c: free what belongs to it, and mark what it refers to. */
void js_object_free(struct js_object *object);
void js_object_mark(const struct js_object *object);

/* The name of a property: an atom, a symbol, or an index as a number. */
js_value js_to_name(js_value value);

/* The value of a property of the object itself, or NULL. Not for items of arrays and the like. */
struct js_property *js_find(const struct js_object *object, const void *name);

js_value js_get_property(js_value object, js_value name);
js_value js_get_atom(js_value object, struct js_string *name);
/* The same where `object` may be a prototype of `self`. */
js_value js_get_from(struct js_object *object, js_value name, js_value self);
/* Returns false if that is not allowed. */
bool js_set_from(struct js_object *object, js_value name, js_value value, js_value self);
/* `is_strict`: throw an exception then. */
void js_set_property(js_value object, js_value name, js_value value, bool is_strict);
bool js_delete(struct js_object *object, js_value name);
bool js_has(struct js_object *object, js_value name);

/* What is known about a property of the object itself. */
struct js_description {
    js_value value, getter, setter; /* JS_EMPTY if it is not said */
    int flags, known;               /* the latter are the flags that are said */
};

bool js_describe(struct js_object *object, js_value name, struct js_description *description);
/* From an object such as { value: 1, writable: true }, and the other way round. These are in
 * global_objects.c. */
void js_read_description(js_value from, struct js_description *description);
js_value js_write_description(const struct js_description *description);
/* Add a property, or change it. Returns false if that is not allowed. */
bool js_define(struct js_object *object, js_value name, const struct js_description *description);
/* The same for a plain value, whatever there is. */
void js_put(struct js_object *object, js_value name, js_value value, int flags);
void js_put_word(struct js_object *object, const char *name, js_value value, int flags);
void js_put_accessor(struct js_object *object, js_value name, js_value function, bool is_setter,
                     int flags);

/* The names of all properties in the right order, as an array of strings or symbols. */
enum { NAMES_STRINGS = 1, NAMES_SYMBOLS = 2, NAMES_HIDDEN = 4 /* also those not enumerable */ };
struct js_object *js_list_names(struct js_object *object, int which);

js_value js_to_primitive(js_value value, bool prefers_string);
struct js_string *js_to_string(js_value value);
struct js_object *js_to_object(js_value value);
/* Throws an exception if it is no object. */
struct js_object *js_need_object(js_value value);
uint32_t js_to_length(js_value value); /* from 0 up */
/* An index where negative ones count from the end, limited to the length. */
uint32_t js_to_position(js_value value, uint32_t length, uint32_t other);

const char *js_type_name(js_value value);
bool js_is_same(js_value a, js_value b);     /* === */
bool js_is_equal(js_value a, js_value b);    /* == */
bool js_is_identical(js_value a, js_value b, bool has_signs); /* NaN is itself. With `has_signs`,
                                                               * 0 and -0 are different. */
bool js_is_instance(js_value value, js_value constructor);

static inline bool js_is_class(js_value value, enum js_class class)
{
    return js_is(value, JS_OBJECT) && js_as_object(value)->class == class;
}

/* --- lexer.c, parser.c and compiler.c ------------------------------------------- */

/* The text of a script, for functions that are asked for theirs. */
struct js_source {
    struct js_cell cell;
    char *text;
    size_t length;
    char name[64];
};

/* A function, or a script as a whole, that can be run. */
struct js_code {
    struct js_cell cell;
    bool is_arrow, is_async, is_generator, is_strict, is_method, is_class, is_derived;
    struct js_string *name;
    struct js_source *source;
    uint32_t start, end; /* where it is in there */
    uint8_t *instructions;
    uint32_t size, room;
    js_value *constants; /* also the code of the functions in it, as JS_MARKER */
    uint32_t constant_count, constant_room;
    uint32_t *lines; /* pairs of a position in the instructions and a line */
    uint32_t line_count, line_room;
    int parameter_count; /* that have a slot */
    int length;          /* what scripts get as the number of parameters */
    int slot_count;      /* for parameters and variables */
    int stack_size;      /* what it needs at most besides that */
    int box_count;
    struct js_capture {
        bool is_slot; /* of the function around it, or else one of its boxes */
        int index;
    } *captures;
};

struct js_code *js_compile(struct js_source *source, int line, bool is_function,
                           js_phase_changed changed, void *context);
struct js_source *js_source_new(const char *text, size_t length, const char *name);
void js_code_free(struct js_code *code);
void js_code_mark(const struct js_code *code);

/* --- run.c -------------------------------------------------------------------- */

struct js_frame;

/* Run a script. Returns its last value. */
js_value js_run_code(struct js_code *code);
js_value js_construct(js_value function, const js_value arguments[], int count, js_value target);
/* For functions in C that are used with `new`: an object with the prototype that belongs there. */
struct js_object *js_make(enum js_class class, struct js_object *prototype);
js_value js_call_method(js_value object, const char *name, const js_value arguments[], int count);

/* Go through something as for-of does. Here are the iterator, how to get the next value, and a
 * marker for what has to be done if there is an exception. */
void js_start_iteration(js_value iterable, js_value state[3]);
bool js_next_iteration(js_value state[3], js_value *value); /* returns false at the end */
void js_end_iteration(js_value state[3]);
js_value js_iterator_result(js_value value, bool is_done);

/* Ends the scripts if they take too long. */
void js_check_time(void);

/* A function that has been left, to go on later. */
struct js_generator {
    enum { GENERATOR_START, GENERATOR_WAITING, GENERATOR_RUNNING, GENERATOR_DONE } state;
    js_value *saved; /* its part of the stack */
    size_t saved_count, frame_offset;
    js_value promise; /* for an asynchronous function */
    js_value leaving; /* what it gives back at the end if it has been told to return */
};

enum js_resume { RESUME_NEXT, RESUME_THROW, RESUME_RETURN };
/* Returns what it gives back, and whether that was the last time. This is also in run.c. */
js_value js_resume(struct js_object *generator, enum js_resume how, js_value value, bool *is_done);
void js_stack_mark(void);
void js_describe_place(struct js_builder *builder); /* where the script is now, for errors */

/* --- regexp.c ------------------------------------------------------------------ */

struct js_program *js_regexp_compile(struct js_string *source, struct js_string *flags);
void js_regexp_free(struct js_program *program);
int js_regexp_groups(const struct js_program *program); /* with that for everything */
struct js_string *js_regexp_group_name(const struct js_program *program, int group); /* or NULL */
bool js_regexp_has_flag(const struct js_program *program, char flag);
void js_regexp_mark(const struct js_program *program);
/* Look for a match from a position on. `groups` gets the start and end of each group, or -1. */
bool js_regexp_match(const struct js_program *program, struct js_string *text, size_t start,
                     int *groups);

/* --- global_buffers.c ------------------------------------------------------------ */

enum js_view_kind { VIEW_INT8, VIEW_UINT8, VIEW_CLAMPED, VIEW_INT16, VIEW_UINT16, VIEW_INT32,
                    VIEW_UINT32, VIEW_FLOAT32, VIEW_FLOAT64, VIEW_KINDS };

js_value js_view_get(const struct js_object *view, uint32_t index); /* it has to be there */
void js_view_set(struct js_object *view, uint32_t index, js_value value);

/* --- global_proxy.c -------------------------------------------------------------- */

/* The functions above do these for a proxy. */
js_value js_proxy_get(struct js_object *proxy, js_value name, js_value self);
bool js_proxy_set(struct js_object *proxy, js_value name, js_value value, js_value self);
bool js_proxy_has(struct js_object *proxy, js_value name);
bool js_proxy_delete(struct js_object *proxy, js_value name);
bool js_proxy_describe(struct js_object *proxy, js_value name, struct js_description *description);
bool js_proxy_define(struct js_object *proxy, js_value name,
                     const struct js_description *description);
struct js_object *js_proxy_names(struct js_object *proxy, int which);
js_value js_proxy_prototype(const struct js_object *proxy);
js_value js_proxy_call(const struct js_object *proxy, js_value self, const js_value arguments[],
                       int count, js_value new_target);
/* What the proxy stands for. Any other object is that itself. */
struct js_object *js_proxied(struct js_object *object);
bool js_is_array(js_value value); /* also behind a proxy */

/* --- The global objects -------------------------------------------------------- */

void js_add_objects(void);     /* global_objects.c: Object, Function, Symbol, Error, Boolean */
void js_add_arrays(void);      /* global_arrays.c: Array, and iterators */
void js_add_strings(void);     /* global_strings.c: String and RegExp */
void js_add_numbers(void);     /* global_numbers.c: Number and Math */
void js_add_dates(void);       /* global_dates.c */
void js_add_collections(void); /* global_collections.c: Map and Set */
void js_add_promises(void);    /* global_promises.c: Promise and generators */
void js_add_json(void);        /* global_json.c */
void js_add_buffers(void);     /* global_buffers.c: ArrayBuffer and what belongs to it */
void js_add_proxy(void);       /* global_proxy.c */

struct js_object *js_new_iterator(js_value iterated, int iterator, int yields);
bool js_collection_next(struct js_object *iterator, js_value *value);
bool js_match_next(struct js_object *iterator, js_value *value);
enum { ITERATE_ARRAY, ITERATE_STRING, ITERATE_COLLECTION, ITERATE_MATCHES };
enum { YIELD_VALUES, YIELD_KEYS, YIELD_BOTH };
/* All values of something as an array, as Array.from() does it. */
js_value js_list_of(js_value value);
/* Whether nobody has changed how arrays are gone through. */
bool js_array_is_simple(js_value value);
/* The next value of a CLASS_ITERATOR. Returns false at the end. */
bool js_iterator_next(struct js_object *iterator, js_value *value);

void js_collection_mark(const struct js_table *table);
void js_collection_free(struct js_table *table);
void js_promise_mark(const struct js_promise *promise);
void js_promise_free(struct js_promise *promise);
js_value js_new_promise(void);
void js_settle(js_value promise, js_value value, bool is_rejected);
/* Go on with an asynchronous function, up to where it waits again. */
void js_go_on(struct js_object *generator, enum js_resume how, js_value value);
void js_jobs_mark(void);
void js_jobs_free(void);

struct js_string *js_regexp_text(struct js_object *regexp);
js_value js_regexp_new(struct js_string *source, struct js_string *flags);
/* A function that calls another one with its own `this` and first arguments. */
js_value js_bind(js_value function, js_value self, const js_value arguments[], int count);
js_value js_error_new(enum js_error type, struct js_string *message);

/* --- world.c ----------------------------------------------------------------------- */

/* Add a class whose prototype is there already, and return its constructor. */
struct js_object *js_add_class_for(const char *name, js_native *function, int parameters,
                                   struct js_object *prototype);
double js_power(double base, double exponent); /* in global_numbers.c */

/* As js_compile_function(), where `begin` is the word at the start, such as "async function". */
js_value js_compile_kind(const char *begin, const char *parameters, const char *text, size_t length,
                         const char *name, int line);

/* Names that the library needs itself. */
#define JS_ATOMS(X)                                                                              \
    X(length) X(prototype) X(constructor) X(name) X(message) X(stack) X(cause) X(value) X(done) \
    X(next) X(get) X(set) X(enumerable) X(configurable) X(writable) X(index) X(input) X(groups) \
    X(lastIndex) X(raw) X(callee) X(then) X(join) X(errors)

struct js_names_known {
#define X(name) struct js_string *name;
    JS_ATOMS(X)
#undef X
    struct js_string *empty, *this_word, *new_target, *arguments_word, *return_word, *throw_word,
                     *undefined_word, *null_word, *true_word, *false_word, *to_string, *value_of,
                     *proto, *default_word;
};

struct js_attempt {
    void *way_out[5]; /* for the builtin functions */
    struct js_attempt *outer;
    struct js_frame *frame;
    js_value *top;
    bool has_thrown;
};

#define JS_STACK_VALUES 0x20000

extern struct js_engine {
    struct js_host host;
    struct js_names_known names;
    struct js_symbol *iterator, *has_instance, *to_primitive, *to_string_tag, *async_iterator,
                     *fields;
    struct js_object *global;
    struct js_object *variables; /* those at the top of scripts that are not in the global object */
    struct js_object *object_prototype, *function_prototype, *array_prototype, *string_prototype,
                     *number_prototype, *boolean_prototype, *symbol_prototype, *iterator_prototype,
                     *array_iterator_prototype, *promise_prototype, *regexp_prototype,
                     *generator_prototype, *buffer_prototype, *view_prototypes[VIEW_KINDS],
                     *async_function_prototype, *generator_function_prototype,
                     *error_prototypes[JS_ERRORS];
    js_value array_values; /* the function with which arrays are gone through at first */
    js_value iterator_next, generator_next; /* and those of iterators and generators */

    /* For run.c. */
    js_value *stack, *stack_limit, *top;
    struct js_frame *frame; /* the function that runs, or NULL */
    js_value new_target;    /* for a function in C: what has been used with `new`, or undefined */
    struct js_attempt *attempt;
    js_value thrown;
    uint64_t start_time;
    uint32_t ticks;

    size_t used, limit; /* of the memory, in bytes, and when to look for what is not needed */
    bool is_open;
} js;
