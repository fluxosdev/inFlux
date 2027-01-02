#include "instructions.h"
#include "syntax.h"

/* Turning the tree of a script into instructions. */

#define UNKNOWN 0xFFFFFFFFu

/* A place that is jumped to. Before it is known where that is, the places from where are a list:
 * each has the position of the one before instead of the target. */
struct label {
    uint32_t target, last;
};

#define NEW_LABEL ((struct label){ UNKNOWN, UNKNOWN })

/* Something around a statement that matters for leaving it. */
struct control {
    struct control *outer;
    enum {
        CONTROL_LOOP,
        CONTROL_SWITCH,
        CONTROL_LABEL,   /* any other statement with a name */
        CONTROL_TRY,
        CONTROL_FINALLY, /* the part after `finally`, where the stack has the way back */
    } type;
    enum { HAS_NOTHING, HAS_NAMES, HAS_ITERATOR } has; /* what a loop has on the stack */
    const struct syntax *labels; /* the outermost statement with a name for this one, or NULL */
    const struct syntax *statement;
    struct label end, next;
    struct label *finally; /* or NULL */
};

struct chain {
    struct chain *outer;
    int depth; /* of the stack where it starts */
    struct label nothing;
};

struct compiler {
    struct function *function;
    struct js_source *source;
    struct js_code *code;
    int depth;      /* of the stack */
    int slot_count; /* that are used now */
    int line;
    struct control *control;
    struct chain *chain;
    const struct syntax *labels; /* of the next statement */
    struct tree *tree;
};

static struct js_code *compile_function(struct tree *tree, struct function *function,
                                        struct js_source *source);
static void compile(struct compiler *c, const struct syntax *value);
static void compile_statement(struct compiler *c, const struct syntax *statement);

/* --- Writing instructions ------------------------------------------------------------ */

static const int8_t sizes[] = {
#define X(name, size, change) size,
    INSTRUCTIONS(X)
#undef X
};

static const int8_t changes[] = {
#define X(name, size, change) change,
    INSTRUCTIONS(X)
#undef X
};

static _Noreturn void fail(const struct syntax *syntax, const char *message)
{
    js_throw(JS_SYNTAX_ERROR, "%s (line %d)", message, syntax->line);
}

static void change_depth(struct compiler *c, int change)
{
    c->depth += change;
    if (c->depth > c->code->stack_size)
        c->code->stack_size = c->depth;
}

static uint8_t *emit_space(struct compiler *c, enum instruction instruction)
{
    struct js_code *code = c->code;
    if (code->size + 16 > c->code->room) {
        uint32_t room = c->code->room ? 2 * c->code->room : 64;
        code->instructions = js_memory_resize(code->instructions, c->code->room, room);
        c->code->room = room;
    }
    uint8_t *place = code->instructions + code->size;
    *place = (uint8_t)instruction;
    code->size += 1 + (uint32_t)sizes[instruction];
    change_depth(c, changes[instruction]);
    return place + 1;
}

static void emit(struct compiler *c, enum instruction instruction)
{
    emit_space(c, instruction);
}

static void emit_with(struct compiler *c, enum instruction instruction, uint32_t operand)
{
    uint8_t *place = emit_space(c, instruction);
    memcpy(place, &operand, (size_t)sizes[instruction]);
}

static void emit_jump(struct compiler *c, enum instruction instruction, struct label *label)
{
    uint32_t position = c->code->size + 1;
    emit_with(c, instruction, label->target != UNKNOWN ? label->target : label->last);
    if (label->target == UNKNOWN)
        label->last = position;
}

/* The label is here. */
static void set_label(struct compiler *c, struct label *label)
{
    label->target = c->code->size;
    while (label->last != UNKNOWN) {
        uint8_t *place = c->code->instructions + label->last;
        uint32_t before;
        memcpy(&before, place, sizeof(before));
        memcpy(place, &label->target, sizeof(label->target));
        label->last = before;
    }
}

static uint32_t add_constant(struct compiler *c, js_value value)
{
    struct js_code *code = c->code;
    /* Most names that are used twice are close to each other. */
    for (uint32_t i = code->constant_count; i > 0 && i + 32 > code->constant_count; i--) {
        if (code->constants[i - 1] == value)
            return i - 1;
    }
    if (code->constant_count == c->code->constant_room) {
        uint32_t room = c->code->constant_room ? 2 * c->code->constant_room : 4;
        code->constants = js_memory_resize(code->constants,
                                           c->code->constant_room * sizeof(js_value),
                                           room * sizeof(js_value));
        c->code->constant_room = room;
    }
    code->constants[code->constant_count] = value;
    return code->constant_count++;
}

static void emit_name(struct compiler *c, enum instruction instruction, struct js_string *name)
{
    emit_with(c, instruction, add_constant(c, js_from_string(name)));
}

static void emit_constant(struct compiler *c, js_value value)
{
    emit_with(c, DO_CONSTANT, add_constant(c, value));
}

static void emit_number(struct compiler *c, double number)
{
    if (number >= -128 && number <= 127 && js_number((int)number) == js_number(number))
        emit_with(c, DO_SMALL, (uint8_t)(int8_t)number);
    else
        emit_constant(c, js_number(number));
}

/* Take note of the line, for messages. */
static void set_line(struct compiler *c, const struct syntax *syntax)
{
    struct js_code *code = c->code;
    if (syntax->line == c->line)
        return;
    c->line = syntax->line;
    if (code->line_count + 2 > c->code->line_room) {
        uint32_t room = c->code->line_room ? 2 * c->code->line_room : 8;
        code->lines = js_memory_resize(code->lines, c->code->line_room * sizeof(uint32_t),
                                       room * sizeof(uint32_t));
        c->code->line_room = room;
    }
    code->lines[code->line_count++] = code->size;
    code->lines[code->line_count++] = (uint32_t)syntax->line;
}

/* --- Variables ---------------------------------------------------------------------------- */

static int new_slot(struct compiler *c)
{
    if (c->slot_count == UINT16_MAX)
        js_throw(JS_SYNTAX_ERROR, "a function has too many variables");
    int slot = c->slot_count++;
    if (c->slot_count > c->code->slot_count)
        c->code->slot_count = c->slot_count;
    return slot;
}

static struct variable *find_variable(const struct syntax *name)
{
    struct variable *variable = NULL;
    for (const struct scope *scope = name->scope; scope && !variable; scope = scope->outer)
        variable = scope_find(scope, name->string);
    return variable;
}

/* The number of a variable of another function among the boxes that this one gets. */
static int find_used(struct tree *tree, struct function *function, struct variable *variable)
{
    for (int i = 0; i < function->used_count; i++) {
        if (function->used[i].variable == variable)
            return i;
    }
    bool is_slot = variable->scope->function == function->outer;
    int index = is_slot ? variable->slot : find_used(tree, function->outer, variable);
    if (function->used_count == function->used_room) {
        int room = function->used_room ? 2 * function->used_room : 8;
        struct used_variable *used = tree_get(tree, (size_t)room * sizeof(*used));
        if (function->used_count > 0)
            memcpy(used, function->used, (size_t)function->used_count * sizeof(*used));
        function->used = used;
        function->used_room = room;
    }
    if (function->used_count == UINT16_MAX)
        js_throw(JS_SYNTAX_ERROR, "a function uses too many variables");
    function->used[function->used_count] = (struct used_variable){ variable, { is_slot, index } };
    return function->used_count++;
}

static void get_variable(struct compiler *c, struct variable *variable)
{
    if (variable->scope->function != c->function)
        emit_with(c, DO_GET_OUTER, (uint32_t)find_used(c->tree, c->function, variable));
    else
        emit_with(c, variable->is_boxed ? DO_GET_BOX : DO_GET_SLOT, (uint32_t)variable->slot);
}

static void put_variable(struct compiler *c, struct variable *variable)
{
    if (variable->scope->function != c->function)
        emit_with(c, DO_PUT_OUTER, (uint32_t)find_used(c->tree, c->function, variable));
    else
        emit_with(c, variable->is_boxed ? DO_PUT_BOX : DO_PUT_SLOT, (uint32_t)variable->slot);
}

/* The next scope outwards from here whose names may be properties of the object of a `with`. NULL
 * if the variable that is called so is further inside. */
static const struct scope *find_with(const struct scope *scope, struct js_string *name)
{
    if (name == js.names.this_word || name == js.names.new_target)
        return NULL;
    for (; scope && !scope_find(scope, name); scope = scope->outer) {
        if (scope->object)
            return scope;
    }
    return NULL;
}

enum use { USE_GET, USE_PUT, USE_CALL };

/* For a name inside of `with`: try the objects first, and jump to `done` if one has it. */
static void use_objects(struct compiler *c, const struct syntax *name, enum use use,
                        struct label *done)
{
    const struct scope *scope = find_with(name->scope, name->string);
    if (scope)
        set_line(c, name);
    for (; scope; scope = find_with(scope->outer, name->string)) {
        struct label other = NEW_LABEL;
        get_variable(c, scope->object);
        emit_name(c, DO_FIND_WITH, name->string);
        emit_jump(c, DO_JUMP_FALSE, &other);
        int depth = c->depth;
        if (use == USE_PUT) {
            emit(c, DO_SWAP);
            emit_name(c, DO_PUT_MEMBER, name->string);
            emit(c, DO_POP);
        } else {
            emit_name(c, use == USE_CALL ? DO_GET_METHOD : DO_GET_MEMBER, name->string);
        }
        emit_jump(c, DO_JUMP, done);
        set_label(c, &other);
        c->depth = depth;
        emit(c, DO_POP);
    }
}

static void get_plain_name(struct compiler *c, const struct syntax *name)
{
    struct variable *variable = find_variable(name);
    if (!variable || variable->is_global) {
        set_line(c, name);
        emit_name(c, DO_GET_GLOBAL, name->string);
        return;
    }
    get_variable(c, variable);
    if (name->flags & FLAG_CHECKED) {
        set_line(c, name);
        emit_name(c, DO_CHECK, name->string);
    }
}

static void get_name(struct compiler *c, const struct syntax *name)
{
    struct label done = NEW_LABEL;
    use_objects(c, name, USE_GET, &done);
    get_plain_name(c, name);
    set_label(c, &done);
}

/* Take a value from the stack. `is_first`: it is the one that the variable is declared with. */
static void put_name(struct compiler *c, const struct syntax *name, bool is_first)
{
    struct label done = NEW_LABEL;
    use_objects(c, name, USE_PUT, &done);
    struct variable *variable = find_variable(name);
    bool is_constant = variable && (variable->kind == VARIABLE_CONST ||
                                    variable->kind == VARIABLE_FUNCTION);
    if (variable && variable->is_global && is_first && variable->kind >= VARIABLE_LET) {
        emit_name(c, is_constant ? DO_START_CONST : DO_START_LET, name->string);
    } else if (!variable || variable->is_global) {
        set_line(c, name);
        emit_name(c, DO_PUT_GLOBAL, name->string);
    } else if (is_constant && !is_first) {
        if (variable->kind == VARIABLE_CONST)
            emit_name(c, DO_FAIL_CONSTANT, name->string);
        emit(c, DO_POP);
    } else {
        if (name->flags & FLAG_CHECKED && !is_first) {
            get_plain_name(c, name);
            emit(c, DO_POP);
        }
        put_variable(c, variable);
    }
    set_label(c, &done);
}

/* Get slots for the variables of a scope, and give values to the functions in it. Returns how many
 * slots were used before, for leave_scope(). */
static int enter_scope(struct compiler *c, const struct scope *scope)
{
    int before = c->slot_count;
    for (struct variable *variable = scope->first; variable; variable = variable->next) {
        if (variable->is_global) {
            emit_name(c, variable->kind >= VARIABLE_LET ? DO_DECLARE_LET : DO_DECLARE_VAR,
                      variable->name);
            continue;
        }
        if (variable->kind == VARIABLE_PARAMETER && variable->slot >= 0)
            continue;
        variable->slot = new_slot(c);
        if (variable->is_checked || variable->is_boxed) { /* the slot may have been used before */
            emit(c, variable->is_checked ? DO_EMPTY : DO_UNDEFINED);
            emit_with(c, DO_PUT_SLOT, (uint32_t)variable->slot);
        }
        if (variable->is_boxed)
            emit_with(c, DO_MAKE_BOX, (uint32_t)variable->slot);
    }
    for (const struct syntax *value = scope->functions; value; value = value->next) {
        compile(c, value);
        if (value->b) {
            emit(c, DO_COPY);
            put_name(c, value->b, true);
        }
        put_name(c, value->a, true);
    }
    return before;
}

static void leave_scope(struct compiler *c, int before)
{
    c->slot_count = before;
}

/* --- Assigning -------------------------------------------------------------------------------- */

static void compile_key(struct compiler *c, const struct syntax *property)
{
    if (property->a->type == SYNTAX_STRING && !(property->flags & FLAG_COMPUTED))
        emit_constant(c, js_to_name(js_from_string(property->a->string)));
    else
        compile(c, property->a);
}

/* Take a value from the stack and put it into what is on the left side of an assignment. */
static void put_target(struct compiler *c, const struct syntax *target, bool is_first)
{
    js_check_stack();
    switch (target->type) {
    case SYNTAX_NAME:
        put_name(c, target, is_first);
        return;
    case SYNTAX_DEFAULT: {
        struct label defined = NEW_LABEL;
        emit_jump(c, DO_KEEP_DEFINED, &defined);
        compile(c, target->b);
        set_label(c, &defined);
        put_target(c, target->a, is_first);
        return;
    }
    case SYNTAX_MEMBER:
        if (target->a->type == SYNTAX_SUPER)
            fail(target, "super cannot be used in this way");
        compile(c, target->a);
        if (target->b) {
            compile(c, target->b);
            emit(c, DO_SINK_TWO);
            emit(c, DO_SINK_TWO);
            emit(c, DO_PUT_ITEM);
        } else {
            emit(c, DO_SWAP);
            emit_name(c, DO_PUT_MEMBER, target->string);
        }
        emit(c, DO_POP);
        return;
    case SYNTAX_ARRAY:
        set_line(c, target);
        emit(c, DO_START_OF);
        for (const struct syntax *part = target->list; part; part = part->next) {
            emit(c, part->type == SYNTAX_SPREAD ? DO_TAKE_ALL : DO_TAKE);
            if (part->type == SYNTAX_HOLE)
                emit(c, DO_POP);
            else
                put_target(c, part->type == SYNTAX_SPREAD ? part->a : part, is_first);
        }
        emit(c, DO_END_OF);
        return;
    case SYNTAX_OBJECT:
        set_line(c, target);
        for (const struct syntax *part = target->list; part; part = part->next) {
            emit(c, DO_COPY);
            if (part->type == SYNTAX_SPREAD) {
                emit(c, DO_NEW_ARRAY); /* the names that are not meant */
                for (const struct syntax *other = target->list; other != part;
                     other = other->next) {
                    compile_key(c, other);
                    emit(c, DO_APPEND);
                }
                emit(c, DO_COPY_REST);
                put_target(c, part->a, is_first);
                continue;
            }
            compile_key(c, part);
            emit(c, DO_GET_ITEM);
            put_target(c, part->b, is_first);
        }
        emit(c, DO_POP);
        return;
    default:
        fail(target, "nothing can be assigned to this");
    }
}

/* Get what a member needs on the stack before its value, and a copy of that. */
static void prepare_member(struct compiler *c, const struct syntax *member)
{
    compile(c, member->a);
    if (member->b) {
        compile(c, member->b);
        emit(c, DO_COPY_TWO);
    } else {
        emit(c, DO_COPY);
    }
}

static void get_member(struct compiler *c, const struct syntax *member)
{
    set_line(c, member);
    if (member->a->type == SYNTAX_SUPER) {
        if (!member->b)
            emit_constant(c, js_from_string(member->string));
        else
            compile(c, member->b);
        emit(c, DO_GET_SUPER);
    } else if (member->b) {
        emit(c, DO_GET_ITEM);
    } else {
        emit_name(c, DO_GET_MEMBER, member->string);
    }
}

static void put_member(struct compiler *c, const struct syntax *member)
{
    set_line(c, member);
    if (member->b)
        emit(c, DO_PUT_ITEM);
    else
        emit_name(c, DO_PUT_MEMBER, member->string);
}

static enum instruction instruction_of(enum token operator)
{
    return (enum instruction)(DO_BIT_OR + (operator - TOKEN_BIT_OR));
}

static enum instruction keep_of(enum token operator)
{
    return operator == TOKEN_AND ? DO_KEEP_FALSE : operator == TOKEN_OR ? DO_KEEP_TRUE
                                                                       : DO_KEEP_PRESENT;
}

/* `is_needed`: the value is used for something else as well, and stays on the stack. */
static void compile_assign(struct compiler *c, const struct syntax *value, bool is_needed)
{
    const struct syntax *target = value->a;
    enum token operator = (enum token)value->operator;
    bool is_logical = operator == TOKEN_AND || operator == TOKEN_OR || operator == TOKEN_COALESCE;
    bool is_super = target->type == SYNTAX_MEMBER && target->a->type == SYNTAX_SUPER;
    struct label kept = NEW_LABEL, end = NEW_LABEL;
    if (is_super) {
        if (operator != TOKEN_ASSIGN)
            fail(value, "super cannot be used in this way");
        compile(c, target->a->a);
        if (target->b)
            compile(c, target->b);
        else
            emit_constant(c, js_from_string(target->string));
        compile(c, value->b);
        emit(c, DO_PUT_SUPER);
    } else if (target->type == SYNTAX_MEMBER) {
        if (operator == TOKEN_ASSIGN) {
            compile(c, target->a);
            if (target->b)
                compile(c, target->b);
            compile(c, value->b);
            put_member(c, target);
        } else {
            prepare_member(c, target);
            get_member(c, target);
            if (is_logical)
                emit_jump(c, keep_of(operator), &kept);
            compile(c, value->b);
            if (!is_logical)
                emit(c, instruction_of(operator));
            put_member(c, target);
            if (is_logical) { /* without the assignment, more is still on the stack */
                int depth = c->depth;
                emit_jump(c, DO_JUMP, &end);
                set_label(c, &kept);
                change_depth(c, target->b ? 2 : 1);
                emit(c, target->b ? DO_SINK_TWO : DO_SWAP);
                emit(c, DO_POP);
                if (target->b)
                    emit(c, DO_POP);
                c->depth = depth;
                set_label(c, &end);
            }
        }
    } else if (operator == TOKEN_ASSIGN) {
        compile(c, value->b);
        if (is_needed)
            emit(c, DO_COPY);
        put_target(c, target, false);
        return;
    } else {
        get_name(c, target);
        if (is_logical)
            emit_jump(c, keep_of(operator), &kept);
        compile(c, value->b);
        if (!is_logical)
            emit(c, instruction_of(operator));
        emit(c, DO_COPY);
        put_name(c, target, false);
        set_label(c, &kept);
    }
    if (!is_needed)
        emit(c, DO_POP);
}

/* ++ and --. */
static void compile_update(struct compiler *c, const struct syntax *value, bool is_needed)
{
    const struct syntax *target = value->a;
    enum instruction step = value->operator == TOKEN_INCREMENT ? DO_INCREMENT : DO_DECREMENT;
    bool is_after = value->flags & FLAG_AFTER && is_needed;
    if (target->type == SYNTAX_NAME) {
        get_name(c, target);
        if (is_after) {
            emit(c, DO_TO_NUMBER);
            emit(c, DO_COPY);
        }
        emit(c, step);
        if (is_needed && !is_after)
            emit(c, DO_COPY);
        put_name(c, target, false);
        return;
    }
    if (target->a->type == SYNTAX_SUPER)
        fail(value, "super cannot be used in this way");
    prepare_member(c, target);
    get_member(c, target);
    if (is_after) {
        emit(c, DO_TO_NUMBER);
        emit(c, DO_COPY);
        emit(c, target->b ? DO_SINK_THREE : DO_SINK_TWO);
    }
    emit(c, step);
    put_member(c, target);
    if (is_after || !is_needed)
        emit(c, DO_POP);
}

/* --- Calls ------------------------------------------------------------------------------------ */

/* With ?. there is nothing to do if the value is undefined or null. */
static void check_optional(struct compiler *c, const struct syntax *value)
{
    struct label present = NEW_LABEL;
    if (!(value->flags & FLAG_OPTIONAL))
        return;
    int depth = c->depth;
    emit_jump(c, DO_JUMP_PRESENT, &present);
    while (c->depth > c->chain->depth)
        emit(c, DO_POP);
    emit_jump(c, DO_JUMP, &c->chain->nothing);
    c->depth = depth;
    set_label(c, &present);
}

static void compile_member(struct compiler *c, const struct syntax *value)
{
    compile(c, value->a->type == SYNTAX_SUPER ? value->a->a : value->a);
    check_optional(c, value);
    if (value->b && value->a->type != SYNTAX_SUPER)
        compile(c, value->b);
    get_member(c, value);
}

/* Put what `this` will be and the function on the stack. */
static void compile_callee(struct compiler *c, const struct syntax *callee)
{
    if (callee->type == SYNTAX_NAME) {
        struct label done = NEW_LABEL;
        use_objects(c, callee, USE_CALL, &done);
        emit(c, DO_UNDEFINED);
        get_plain_name(c, callee);
        set_label(c, &done);
        return;
    }
    if (callee->type != SYNTAX_MEMBER) {
        emit(c, DO_UNDEFINED);
        compile(c, callee);
        return;
    }
    if (callee->a->type == SYNTAX_SUPER) {
        compile(c, callee->a->a);
        compile_member(c, callee);
        return;
    }
    compile(c, callee->a);
    check_optional(c, callee);
    if (callee->b) {
        compile(c, callee->b);
        set_line(c, callee);
        emit(c, DO_GET_ITEM_METHOD);
    } else {
        set_line(c, callee);
        emit_name(c, DO_GET_METHOD, callee->string);
    }
}

static void compile_items(struct compiler *c, const struct syntax *list)
{
    emit(c, DO_NEW_ARRAY);
    for (const struct syntax *item = list; item; item = item->next) {
        if (item->type == SYNTAX_HOLE) {
            emit(c, DO_APPEND_HOLE);
            continue;
        }
        compile(c, item->type == SYNTAX_SPREAD ? item->a : item);
        emit(c, item->type == SYNTAX_SPREAD ? DO_APPEND_ALL : DO_APPEND);
    }
}

/* The arguments, and the call itself. The instruction for those in an array comes after the
 * other. */
static void compile_arguments(struct compiler *c, const struct syntax *value,
                              enum instruction instruction)
{
    int count = 0;
    bool has_spread = false;
    for (const struct syntax *argument = value->list; argument; argument = argument->next) {
        has_spread |= argument->type == SYNTAX_SPREAD;
        count++;
    }
    if (has_spread || count > 1000) {
        compile_items(c, value->list);
        set_line(c, value);
        emit(c, instruction + 1);
        return;
    }
    for (const struct syntax *argument = value->list; argument; argument = argument->next)
        compile(c, argument);
    set_line(c, value);
    emit_with(c, instruction, (uint32_t)count);
    c->depth -= count + 1;
}

static void compile_call(struct compiler *c, const struct syntax *value)
{
    if (value->type == SYNTAX_NEW) {
        emit(c, DO_UNDEFINED);
        compile(c, value->a);
        compile_arguments(c, value, DO_NEW);
    } else if (value->a->type == SYNTAX_SUPER) {
        const struct syntax *this = value->a->a;
        if (this->type != SYNTAX_NAME)
            fail(value, "super() can only be used in a constructor");
        compile(c, value->a->b);
        emit(c, DO_UNDEFINED);
        compile_arguments(c, value, DO_SUPER);
        emit(c, DO_COPY);
        put_name(c, this, true);
    } else {
        compile_callee(c, value->a);
        check_optional(c, value);
        compile_arguments(c, value, DO_CALL);
    }
}

static void compile_chain(struct compiler *c, const struct syntax *value, bool is_delete)
{
    struct chain chain = { c->chain, c->depth, NEW_LABEL };
    struct label end = NEW_LABEL;
    c->chain = &chain;
    if (is_delete) {
        compile(c, value->a);
        check_optional(c, value);
        if (value->b)
            compile(c, value->b);
        else
            emit_constant(c, js_from_string(value->string));
        emit(c, DO_DELETE);
    } else {
        compile(c, value);
    }
    c->chain = chain.outer;
    emit_jump(c, DO_JUMP, &end);
    set_label(c, &chain.nothing);
    c->depth--;
    emit(c, is_delete ? DO_TRUE : DO_UNDEFINED);
    set_label(c, &end);
}

/* --- Objects, classes and functions ----------------------------------------------------------- */

static void compile_closure(struct compiler *c, const struct syntax *value)
{
    struct js_code *code = compile_function(c->tree, value->function, c->source);
    emit_with(c, DO_CLOSURE, add_constant(c, (js_value)JS_MARKER << 48 | (js_value)code));
}

static bool is_accessor(const struct syntax *property)
{
    return property->flags & (FLAG_GETTER | FLAG_SETTER);
}

static void compile_object(struct compiler *c, const struct syntax *value)
{
    emit(c, DO_NEW_OBJECT);
    for (const struct syntax *property = value->list; property; property = property->next) {
        if (property->type == SYNTAX_SPREAD) {
            compile(c, property->a);
            emit(c, DO_COPY_ALL);
            continue;
        }
        bool is_name = property->a->type == SYNTAX_STRING && !(property->flags & FLAG_COMPUTED);
        js_value name = is_name ? js_to_name(js_from_string(property->a->string)) : JS_UNDEFINED;
        if (property->flags & FLAG_METHOD) {
            compile_key(c, property);
            compile(c, property->b);
            emit(c, DO_SET_HOME);
            if (is_accessor(property))
                emit_with(c, DO_DEFINE_ACCESSOR, property->flags & FLAG_SETTER ? 3 : 2);
            else
                emit(c, DO_DEFINE_ITEM);
        } else if (js_is(name, JS_STRING)) {
            compile(c, property->b);
            if (js_as_string(name) == js.names.proto && !(property->flags & FLAG_SHORT))
                emit(c, DO_SET_PROTOTYPE);
            else
                emit_name(c, DO_DEFINE, js_as_string(name));
        } else {
            compile_key(c, property);
            compile(c, property->b);
            emit(c, DO_DEFINE_ITEM);
        }
    }
}

static void compile_class(struct compiler *c, const struct syntax *value)
{
    int slots = enter_scope(c, value->scope);
    if (value->a)
        compile(c, value->a);
    else
        emit(c, DO_UNDEFINED);
    compile_closure(c, value->b);
    set_line(c, value);
    emit_with(c, DO_CLASS, value->a != NULL);
    for (int fields = 0; fields < 2; fields++) { /* they come last, as they can use the methods */
        for (const struct syntax *member = value->list; member; member = member->next) {
            bool is_field = member->flags & (FLAG_FIELD | FLAG_BLOCK);
            bool is_static = member->flags & FLAG_STATIC;
            if (is_field != (fields == 1))
                continue;
            if (is_static)
                emit(c, DO_SWAP);
            if (member->flags & FLAG_BLOCK)
                emit(c, DO_EMPTY);
            else
                compile_key(c, member);
            if (member->b) {
                compile(c, member->b);
                emit(c, DO_SET_HOME);
            } else {
                emit(c, DO_UNDEFINED);
            }
            if (is_field)
                emit(c, is_static ? DO_START_FIELD : DO_ADD_FIELD);
            else if (is_accessor(member))
                emit_with(c, DO_DEFINE_ACCESSOR, member->flags & FLAG_SETTER ? 1 : 0);
            else
                emit(c, DO_DEFINE_METHOD);
            if (is_static)
                emit(c, DO_SWAP);
        }
        if (fields == 0 && value->c) { /* from here on, the class has its name */
            emit(c, DO_SWAP);
            emit(c, DO_COPY);
            put_name(c, value->c, true);
            emit(c, DO_SWAP);
        }
    }
    emit(c, DO_POP);
    leave_scope(c, slots);
}

/* --- Values ----------------------------------------------------------------------------------- */

static void compile_template(struct compiler *c, const struct syntax *value)
{
    const struct syntax *part = value->list;
    if (!value->a) {
        emit_constant(c, js_from_string(part->string));
        for (part = part->next; part; part = part->next) {
            bool is_text = part->type == SYNTAX_STRING && part->raw;
            if (is_text && part->string->length == 0)
                continue;
            compile(c, part);
            if (!is_text)
                emit(c, DO_TO_TEXT);
            emit(c, DO_ADD);
        }
        return;
    }
    struct js_object *strings = js_array_new(0), *raw = js_array_new(0);
    compile_callee(c, value->a);
    emit_constant(c, js_from_object(strings));
    int count = 1;
    for (bool is_text = true; part; part = part->next, is_text = !is_text) {
        if (!is_text) {
            compile(c, part);
            count++;
            continue;
        }
        js_array_push(strings, part->string ? js_from_string(part->string) : JS_UNDEFINED);
        js_array_push(raw, js_from_string(part->raw));
    }
    js_put(strings, js_from_string(js.names.raw), js_from_object(raw), 0);
    set_line(c, value);
    emit_with(c, DO_CALL, (uint32_t)count);
    c->depth -= count + 1;
}

static void compile_unary(struct compiler *c, const struct syntax *value)
{
    const struct syntax *inner = value->a;
    switch ((enum token)value->operator) {
    case TOKEN_TYPEOF:
        if (inner->type == SYNTAX_NAME) {
            struct variable *variable = find_variable(inner);
            if (!variable || variable->is_global) {
                struct label done = NEW_LABEL;
                use_objects(c, inner, USE_GET, &done);
                emit_name(c, DO_FIND_GLOBAL, inner->string);
                set_label(c, &done);
                emit(c, DO_TYPE_OF);
                return;
            }
        }
        compile(c, inner);
        emit(c, DO_TYPE_OF);
        return;
    case TOKEN_VOID:
        compile(c, inner);
        emit(c, DO_POP);
        emit(c, DO_UNDEFINED);
        return;
    case TOKEN_DELETE:
        if (inner->type == SYNTAX_CHAIN)
            inner = inner->a;
        if (inner->type == SYNTAX_MEMBER && inner->a->type != SYNTAX_SUPER) {
            compile_chain(c, inner, true);
            return;
        }
        if (inner->type == SYNTAX_NAME) {
            emit(c, DO_FALSE);
            return;
        }
        compile(c, inner);
        emit(c, DO_POP);
        emit(c, DO_TRUE);
        return;
    default:
        compile(c, inner);
        emit(c, value->operator == TOKEN_PLUS ? DO_TO_NUMBER
                : value->operator == TOKEN_MINUS ? DO_NEGATE
                : value->operator == TOKEN_NOT ? DO_NOT : DO_BIT_NOT);
    }
}

static void compile_yield(struct compiler *c, const struct syntax *value)
{
    if (!(value->flags & FLAG_ALL)) {
        if (value->a)
            compile(c, value->a);
        else
            emit(c, DO_UNDEFINED);
        emit(c, DO_YIELD);
        return;
    }
    struct label start = NEW_LABEL, end = NEW_LABEL;
    compile(c, value->a);
    set_line(c, value);
    emit(c, DO_START_OF);
    emit(c, DO_UNDEFINED);
    set_label(c, &start);
    emit_jump(c, DO_NEXT_WITH, &end);
    emit(c, DO_YIELD);
    emit_jump(c, DO_LOOP, &start);
    set_label(c, &end);
    emit(c, DO_SINK_THREE);
    emit(c, DO_END_OF);
}

/* Put a value on the stack. */
static void compile(struct compiler *c, const struct syntax *value)
{
    struct label other = NEW_LABEL, end = NEW_LABEL;
    js_check_stack();
    switch ((enum syntax_type)value->type) {
    case SYNTAX_NUMBER:
        emit_number(c, value->number);
        break;
    case SYNTAX_STRING:
        emit_constant(c, js_from_string(value->string));
        break;
    case SYNTAX_TEMPLATE:
        compile_template(c, value);
        break;
    case SYNTAX_REGEXP: {
        set_line(c, value);
        js_regexp_free(js_regexp_compile(value->string, value->raw)); /* to find mistakes now */
        uint32_t source = add_constant(c, js_from_string(value->string));
        uint32_t operands[2] = { source, add_constant(c, js_from_string(value->raw)) };
        memcpy(emit_space(c, DO_REGEXP), operands, sizeof(operands));
        break;
    }
    case SYNTAX_NAME:
        get_name(c, value);
        break;
    case SYNTAX_THIS:
        emit(c, DO_THIS);
        break;
    case SYNTAX_NEW_TARGET:
        emit(c, DO_NEW_TARGET);
        break;
    case SYNTAX_CONSTANT:
        emit(c, value->operator == TOKEN_NULL ? DO_NULL : value->operator == TOKEN_TRUE ? DO_TRUE
                                                                                       : DO_FALSE);
        break;
    case SYNTAX_ARRAY:
        compile_items(c, value->list);
        break;
    case SYNTAX_OBJECT:
        compile_object(c, value);
        break;
    case SYNTAX_FUNCTION:
        compile_closure(c, value);
        break;
    case SYNTAX_CLASS:
        compile_class(c, value);
        break;
    case SYNTAX_UNARY:
        compile_unary(c, value);
        break;
    case SYNTAX_UPDATE:
        compile_update(c, value, true);
        break;
    case SYNTAX_BINARY:
        compile(c, value->a);
        compile(c, value->b);
        set_line(c, value);
        emit(c, instruction_of((enum token)value->operator));
        break;
    case SYNTAX_LOGICAL:
        compile(c, value->a);
        emit_jump(c, keep_of((enum token)value->operator), &end);
        compile(c, value->b);
        set_label(c, &end);
        break;
    case SYNTAX_ASSIGN:
        compile_assign(c, value, true);
        break;
    case SYNTAX_CONDITION:
        compile(c, value->a);
        emit_jump(c, DO_JUMP_FALSE, &other);
        compile(c, value->b);
        emit_jump(c, DO_JUMP, &end);
        set_label(c, &other);
        c->depth--;
        compile(c, value->c);
        set_label(c, &end);
        break;
    case SYNTAX_CALL:
    case SYNTAX_NEW:
        compile_call(c, value);
        break;
    case SYNTAX_MEMBER:
        compile_member(c, value);
        break;
    case SYNTAX_CHAIN:
        compile_chain(c, value->a, false);
        break;
    case SYNTAX_SEQUENCE:
        compile(c, value->a);
        emit(c, DO_POP);
        compile(c, value->b);
        break;
    case SYNTAX_YIELD:
        compile_yield(c, value);
        break;
    case SYNTAX_AWAIT:
        compile(c, value->a);
        set_line(c, value);
        emit(c, DO_AWAIT);
        break;
    default:
        fail(value, "this is not expected here");
    }
}

/* The same if nobody needs the value. */
static void compile_effect(struct compiler *c, const struct syntax *value)
{
    if (value->type == SYNTAX_ASSIGN) {
        compile_assign(c, value, false);
    } else if (value->type == SYNTAX_UPDATE) {
        compile_update(c, value, false);
    } else {
        compile(c, value);
        emit(c, DO_POP);
    }
}

/* --- Leaving statements ----------------------------------------------------------------------- */

/* Put the stack in order for going out of a statement. */
static void leave_control(struct compiler *c, struct control *control)
{
    switch (control->type) {
    case CONTROL_LOOP:
        if (control->has == HAS_NAMES)
            emit(c, DO_POP);
        else if (control->has == HAS_ITERATOR)
            emit(c, DO_END_OF);
        break;
    case CONTROL_TRY: {
        emit(c, DO_END_TRY);
        if (!control->finally)
            break;
        /* What comes after `finally` is not in this statement. */
        struct control *before = c->control;
        c->control = control->outer;
        emit_jump(c, DO_VISIT, control->finally);
        c->control = before;
        break;
    }
    case CONTROL_FINALLY:
        emit(c, DO_POP);
        break;
    case CONTROL_SWITCH:
    case CONTROL_LABEL:
        break;
    }
}

static bool has_label(const struct control *control, const struct js_string *name)
{
    for (const struct syntax *label = control->labels; label && label != control->statement;
         label = label->a) {
        if (label->string == name)
            return true;
    }
    return false;
}

static void compile_jump(struct compiler *c, const struct syntax *statement)
{
    bool is_break = statement->type == SYNTAX_BREAK;
    int depth = c->depth;
    for (struct control *control = c->control; control; control = control->outer) {
        bool is_loop = control->type == CONTROL_LOOP;
        bool is_target = statement->string
                             ? has_label(control, statement->string) && (is_break || is_loop)
                             : is_loop || (is_break && control->type == CONTROL_SWITCH);
        if (!is_target) {
            leave_control(c, control);
            continue;
        }
        emit_jump(c, DO_JUMP, is_break ? &control->end : &control->next);
        c->depth = depth;
        return;
    }
    fail(statement, is_break ? "there is nothing to break" : "there is nothing to continue");
}

static void compile_return(struct compiler *c, const struct syntax *value)
{
    int depth = c->depth, slots = c->slot_count;
    if (value)
        compile(c, value);
    else
        emit(c, DO_UNDEFINED);
    if (value && c->function->is_async && c->function->is_generator)
        emit(c, DO_AWAIT);
    if (c->control) {
        int slot = new_slot(c);
        emit_with(c, DO_PUT_SLOT, (uint32_t)slot);
        for (struct control *control = c->control; control; control = control->outer)
            leave_control(c, control);
        emit_with(c, DO_GET_SLOT, (uint32_t)slot);
    }
    if (c->function->is_derived) {
        get_variable(c, scope_find(c->function->scope, js.names.this_word));
        emit(c, DO_CHOOSE_RESULT);
    }
    emit(c, DO_RETURN);
    c->depth = depth;
    c->slot_count = slots;
}

static void open_control(struct compiler *c, struct control *control,
                         const struct syntax *statement)
{
    control->outer = c->control;
    control->labels = c->labels;
    control->statement = statement;
    control->end = control->next = NEW_LABEL;
    c->labels = NULL;
    c->control = control;
}

static void close_control(struct compiler *c)
{
    c->control = c->control->outer;
}

/* --- Statements ------------------------------------------------------------------------------- */

static void compile_list(struct compiler *c, const struct syntax *list)
{
    for (; list; list = list->next)
        compile_statement(c, list);
}

static void compile_declaration(struct compiler *c, const struct syntax *statement)
{
    for (const struct syntax *part = statement->list; part; part = part->next) {
        if (part->type == SYNTAX_ASSIGN) {
            compile(c, part->b);
            put_target(c, part->a, true);
        } else if (statement->operator != VARIABLE_VAR) {
            emit(c, DO_UNDEFINED);
            put_target(c, part, true);
        }
    }
}

/* Each time, the variables of a loop are new ones, which matters if functions keep them. */
static void renew_variables(struct compiler *c, const struct scope *scope)
{
    for (const struct variable *variable = scope->first; variable; variable = variable->next) {
        if (variable->is_boxed && !variable->is_global && variable->kind >= VARIABLE_LET)
            emit_with(c, DO_RENEW_BOX, (uint32_t)variable->slot);
    }
}

static void compile_loop(struct compiler *c, const struct syntax *loop)
{
    struct control control = { .type = CONTROL_LOOP };
    struct label start = NEW_LABEL, condition = NEW_LABEL;
    open_control(c, &control, loop);
    int slots = loop->scope ? enter_scope(c, loop->scope) : c->slot_count;
    if (loop->type == SYNTAX_FOR && loop->a)
        compile_statement(c, loop->a);
    if (loop->type != SYNTAX_DO)
        emit_jump(c, DO_JUMP, &condition);
    set_label(c, &start);
    compile_statement(c, loop->d);
    set_label(c, &control.next);
    if (loop->type == SYNTAX_FOR) {
        renew_variables(c, loop->scope);
        if (loop->c)
            compile_effect(c, loop->c);
    }
    set_label(c, &condition);
    const struct syntax *test = loop->type == SYNTAX_FOR ? loop->b : loop->a;
    if (test) {
        compile(c, test);
        emit_jump(c, DO_JUMP_FALSE, &control.end);
    }
    emit_jump(c, DO_LOOP, &start);
    set_label(c, &control.end);
    leave_scope(c, slots);
    close_control(c);
}

static void compile_for_each(struct compiler *c, const struct syntax *loop)
{
    bool is_of = loop->type == SYNTAX_FOR_OF;
    struct label start = NEW_LABEL;
    compile(c, loop->b);
    set_line(c, loop);
    emit(c, is_of ? DO_START_OF : DO_START_IN);
    struct control control = { .type = CONTROL_LOOP, .has = is_of ? HAS_ITERATOR : HAS_NAMES };
    open_control(c, &control, loop);
    set_label(c, &start);
    control.next = start;
    emit_jump(c, is_of ? DO_NEXT_OF : DO_NEXT_IN, &control.end);
    if (loop->flags & FLAG_ALL)
        emit(c, DO_AWAIT);
    int slots = enter_scope(c, loop->scope);
    put_target(c, loop->a, loop->flags & FLAG_DECLARED);
    compile_statement(c, loop->d);
    leave_scope(c, slots);
    emit_jump(c, DO_LOOP, &start);
    set_label(c, &control.end);
    leave_control(c, &control);
    close_control(c);
}

static void compile_switch(struct compiler *c, const struct syntax *statement)
{
    struct control control = { .type = CONTROL_SWITCH };
    int before = c->slot_count, slot = new_slot(c);
    compile(c, statement->a);
    emit_with(c, DO_PUT_SLOT, (uint32_t)slot);
    open_control(c, &control, statement);
    enter_scope(c, statement->scope);
    int count = 0;
    for (const struct syntax *part = statement->list; part; part = part->next)
        count++;
    struct label *labels = tree_get(c->tree, (size_t)(count + 1) * sizeof(*labels));
    struct label *other = &control.end;
    int i = 0;
    for (const struct syntax *part = statement->list; part; part = part->next, i++) {
        labels[i] = NEW_LABEL;
        if (!part->a) {
            other = &labels[i];
            continue;
        }
        emit_with(c, DO_GET_SLOT, (uint32_t)slot);
        compile(c, part->a);
        emit(c, DO_SAME);
        emit_jump(c, DO_JUMP_TRUE, &labels[i]);
    }
    emit_jump(c, DO_JUMP, other);
    i = 0;
    for (const struct syntax *part = statement->list; part; part = part->next) {
        set_label(c, &labels[i++]);
        compile_list(c, part->list);
    }
    set_label(c, &control.end);
    close_control(c);
    leave_scope(c, before);
}

/* The part after `catch`. The exception is on the stack. */
static void compile_catch(struct compiler *c, const struct syntax *statement)
{
    int slots = enter_scope(c, statement->scope);
    if (statement->b)
        put_target(c, statement->b, true);
    else
        emit(c, DO_POP);
    compile_statement(c, statement->c);
    leave_scope(c, slots);
}

static void compile_try_catch(struct compiler *c, const struct syntax *statement)
{
    struct control control = { .type = CONTROL_TRY };
    struct label handler = NEW_LABEL, end = NEW_LABEL;
    emit_jump(c, DO_TRY, &handler);
    open_control(c, &control, statement);
    compile_statement(c, statement->a);
    close_control(c);
    emit(c, DO_END_TRY);
    emit_jump(c, DO_JUMP, &end);
    set_label(c, &handler);
    change_depth(c, 1);
    compile_catch(c, statement);
    set_label(c, &end);
}

static void compile_try(struct compiler *c, const struct syntax *statement)
{
    if (!statement->d) {
        compile_try_catch(c, statement);
        return;
    }
    /* What follows `finally` is used from several places, and goes back to where it came from. */
    struct label handler = NEW_LABEL, finally = NEW_LABEL, end = NEW_LABEL;
    struct control control = { .type = CONTROL_TRY, .finally = &finally };
    emit_jump(c, DO_TRY_FINALLY, &handler);
    open_control(c, &control, statement);
    if (statement->c)
        compile_try_catch(c, statement);
    else
        compile_statement(c, statement->a);
    close_control(c);
    emit(c, DO_END_TRY);
    emit_jump(c, DO_VISIT, &finally);
    emit_jump(c, DO_JUMP, &end);

    int before = c->slot_count, slot = new_slot(c);
    set_label(c, &handler);
    change_depth(c, 1);
    emit_with(c, DO_PUT_SLOT, (uint32_t)slot);
    emit_jump(c, DO_VISIT, &finally);
    emit_with(c, DO_GET_SLOT, (uint32_t)slot);
    emit(c, DO_THROW);

    set_label(c, &finally);
    change_depth(c, 1);
    struct control inside = { .type = CONTROL_FINALLY };
    open_control(c, &inside, statement);
    compile_statement(c, statement->d);
    close_control(c);
    emit(c, DO_LEAVE);
    c->slot_count = before;
    set_label(c, &end);
}

static void compile_label(struct compiler *c, const struct syntax *statement)
{
    const struct syntax *labels = c->labels ? c->labels : statement, *inner = statement->a;
    c->labels = labels;
    switch (inner->type) {
    case SYNTAX_LABEL:
    case SYNTAX_FOR:
    case SYNTAX_FOR_IN:
    case SYNTAX_FOR_OF:
    case SYNTAX_WHILE:
    case SYNTAX_DO:
        compile_statement(c, inner); /* they can be continued with this name */
        return;
    default:
        break;
    }
    struct control control = { .type = CONTROL_LABEL };
    open_control(c, &control, inner);
    compile_statement(c, inner);
    set_label(c, &control.end);
    close_control(c);
}

static void compile_statement(struct compiler *c, const struct syntax *statement)
{
    js_check_stack();
    switch ((enum syntax_type)statement->type) {
    case SYNTAX_EMPTY:
        break;
    case SYNTAX_EXPRESSION:
        compile_effect(c, statement->a);
        break;
    case SYNTAX_DECLARE:
        compile_declaration(c, statement);
        break;
    case SYNTAX_BLOCK: {
        int slots = enter_scope(c, statement->scope);
        compile_list(c, statement->list);
        leave_scope(c, slots);
        break;
    }
    case SYNTAX_IF: {
        struct label other = NEW_LABEL, end = NEW_LABEL;
        compile(c, statement->a);
        emit_jump(c, DO_JUMP_FALSE, &other);
        compile_statement(c, statement->b);
        if (statement->c) {
            emit_jump(c, DO_JUMP, &end);
            set_label(c, &other);
            compile_statement(c, statement->c);
            set_label(c, &end);
        } else {
            set_label(c, &other);
        }
        break;
    }
    case SYNTAX_FOR:
    case SYNTAX_WHILE:
    case SYNTAX_DO:
        compile_loop(c, statement);
        break;
    case SYNTAX_FOR_IN:
    case SYNTAX_FOR_OF:
        compile_for_each(c, statement);
        break;
    case SYNTAX_RETURN:
        compile_return(c, statement->a);
        break;
    case SYNTAX_BREAK:
    case SYNTAX_CONTINUE:
        compile_jump(c, statement);
        break;
    case SYNTAX_THROW:
        compile(c, statement->a);
        set_line(c, statement);
        emit(c, DO_THROW);
        break;
    case SYNTAX_TRY:
        compile_try(c, statement);
        break;
    case SYNTAX_SWITCH:
        compile_switch(c, statement);
        break;
    case SYNTAX_LABEL:
        compile_label(c, statement);
        break;
    case SYNTAX_WITH: {
        compile(c, statement->a);
        set_line(c, statement);
        emit(c, DO_TO_OBJECT);
        int slots = enter_scope(c, statement->scope);
        put_variable(c, statement->scope->object);
        compile_statement(c, statement->d);
        leave_scope(c, slots);
        break;
    }
    default:
        fail(statement, "this is not expected here");
    }
}

/* --- Functions -------------------------------------------------------------------------------- */

/* The name that a parameter consists of, or NULL if it is a pattern. */
static const struct syntax *parameter_name(const struct syntax *parameter)
{
    if (parameter->type == SYNTAX_DEFAULT)
        parameter = parameter->a;
    return parameter->type == SYNTAX_NAME ? parameter : NULL;
}

/* Give slots to the parameters, in their order. */
static void place_parameters(struct compiler *c)
{
    struct function *function = c->function;
    bool has_default = false;
    for (struct variable *variable = function->scope->first; variable; variable = variable->next)
        variable->slot = -1;
    for (const struct syntax *parameter = function->parameters;
         parameter && parameter->type != SYNTAX_SPREAD; parameter = parameter->next) {
        const struct syntax *name = parameter_name(parameter);
        int slot = new_slot(c);
        if (name)
            scope_find(function->scope, name->string)->slot = slot;
        has_default |= parameter->type == SYNTAX_DEFAULT;
        c->code->length += !has_default;
    }
    c->code->parameter_count = c->slot_count;
    for (const struct variable *variable = function->scope->first; variable;
         variable = variable->next) {
        if (variable->kind == VARIABLE_PARAMETER && variable->slot >= 0 && variable->is_boxed)
            emit_with(c, DO_MAKE_BOX, (uint32_t)variable->slot);
    }
}

/* Defaults, patterns, and the last parameter if it gets all that is left. */
static void compile_parameters(struct compiler *c)
{
    int slot = 0;
    for (const struct syntax *parameter = c->function->parameters; parameter;
         parameter = parameter->next, slot++) {
        if (parameter->type == SYNTAX_NAME)
            continue;
        if (parameter->type == SYNTAX_SPREAD) {
            emit_with(c, DO_REST, (uint32_t)slot);
            put_target(c, parameter->a, true);
            continue;
        }
        if (parameter_name(parameter))
            get_name(c, parameter_name(parameter));
        else
            emit_with(c, DO_GET_SLOT, (uint32_t)slot);
        put_target(c, parameter, true);
    }
}

/* Variables for what is special in a function, if they are used. */
static void compile_special(struct compiler *c, struct js_string *name, enum instruction get)
{
    struct variable *variable = scope_find(c->function->scope, name);
    if (!variable || variable->kind == VARIABLE_PARAMETER)
        return;
    emit(c, get);
    put_variable(c, variable);
}

static struct js_code *compile_function(struct tree *tree, struct function *function,
                                        struct js_source *source)
{
    struct js_code *code = js_cell_get(KIND_CODE, sizeof(*code));
    struct compiler compiler = { .function = function, .source = source, .code = code,
                                 .tree = tree }, *c = &compiler;
    js_check_stack();
    code->is_arrow = function->is_arrow;
    code->is_async = function->is_async;
    code->is_generator = function->is_generator;
    code->is_strict = function->is_strict;
    code->is_method = function->is_method;
    code->is_class = function->is_class;
    code->is_derived = function->is_derived;
    code->name = function->name;
    code->source = source;
    code->start = function->start;
    code->end = function->end;

    if (!function->is_script)
        place_parameters(c);
    enter_scope(c, function->scope);
    if (!function->is_script && !function->is_arrow) {
        if (!function->is_derived)
            compile_special(c, js.names.this_word, DO_THIS);
        compile_special(c, js.names.new_target, DO_NEW_TARGET);
        if (function->uses_arguments)
            compile_special(c, js.names.arguments_word, DO_ARGUMENTS);
    }
    if (function->self) {
        emit(c, DO_CALLEE);
        put_variable(c, function->self);
    }
    bool is_generator = function->is_generator || function->is_async;
    if (function->is_async)
        emit(c, DO_START_GENERATOR);
    if (!function->has_plain_parameters)
        compile_parameters(c);
    if (is_generator && !function->is_async)
        emit(c, DO_START_GENERATOR);
    if (function->is_expression) {
        compile_return(c, function->body);
    } else {
        compile_list(c, function->body);
        compile_return(c, NULL);
    }

    code->instructions = js_memory_resize(code->instructions, code->room, code->size);
    code->room = code->size;
    code->box_count = function->used_count;
    code->captures = js_memory_get((size_t)code->box_count * sizeof(code->captures[0]));
    for (int i = 0; i < code->box_count; i++)
        code->captures[i] = function->used[i].capture;
    return code;
}

void js_code_free(struct js_code *code)
{
    js_memory_free(code->instructions, code->room);
    js_memory_free(code->constants, code->constant_room * sizeof(js_value));
    js_memory_free(code->lines, code->line_room * sizeof(uint32_t));
    js_memory_free(code->captures, (size_t)code->box_count * sizeof(code->captures[0]));
}

void js_code_mark(const struct js_code *code)
{
    js_mark_cell(code->name);
    js_mark_cell(code->source);
    for (uint32_t i = 0; i < code->constant_count; i++) {
        if (js_is(code->constants[i], JS_MARKER))
            js_mark_cell(js_address(code->constants[i]));
        else
            js_mark(code->constants[i]);
    }
}

/* --- Everything ------------------------------------------------------------------------------- */

struct js_source *js_source_new(const char *text, size_t length, const char *name)
{
    struct js_source *source = js_cell_get(KIND_SOURCE, sizeof(*source));
    char *copy = js_memory_get(length + 1);
    memcpy(copy, text, length);
    copy[length] = '\0';
    source->text = copy;
    source->length = length;
    snprintf(source->name, sizeof(source->name), "%s", name);
    return source;
}

struct work {
    struct tree tree;
    struct js_source *source;
    int line;
    bool is_function;
    struct js_code *code;
    js_phase_changed changed;
    void *trace;
};

static void work(void *context)
{
    struct work *work = context;
    if (work->changed)
        work->changed(JS_PARSE, work->trace);
    struct function *function = parse(&work->tree, work->source, work->line, work->is_function);
    if (work->changed)
        work->changed(JS_COMPILE, work->trace);
    work->code = compile_function(&work->tree, function, work->source);
}

struct js_code *js_compile(struct js_source *source, int line, bool is_function,
                           js_phase_changed changed, void *context)
{
    struct work job = { .source = source, .line = line, .is_function = is_function,
                        .changed = changed, .trace = context };
    js_value error;
    bool is_done = js_attempt(work, &job, &error);
    if (changed)
        changed(JS_PHASE_END, context);
    tree_free(&job.tree);
    if (!is_done)
        js_throw_value(error);
    return job.code;
}
