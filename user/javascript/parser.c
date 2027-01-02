#include "syntax.h"

/*
 * Making a tree of a script. What the names in it refer to is only found out at the end, as
 * functions can use variables that are declared after them.
 */

#define MAX_LISTED 12 /* scopes with more variables have a table to find them */

struct parser {
    struct lexer lexer;
    struct tree *tree;
    struct js_source *source;
    struct scope *scope;
    struct function *function;
    bool has_no_in; /* `in` is no operator here, as in the first part of a for loop */
    uint32_t *arrows; /* where the brackets are that start arrow functions, in order */
    uint32_t arrow_count;
};

/* --- Memory ---------------------------------------------------------------------- */

#define CHUNK_SIZE 0x8000

struct tree_chunk {
    struct tree_chunk *next;
    size_t size;
};

void *tree_get(struct tree *tree, size_t size)
{
    size = (size + 15) & ~15ul;
    if (size > tree->left) {
        size_t needed = size + sizeof(struct tree_chunk) > CHUNK_SIZE
                            ? size + sizeof(struct tree_chunk) : CHUNK_SIZE;
        struct tree_chunk *chunk = js_memory_get(needed);
        *chunk = (struct tree_chunk){ tree->chunks, needed };
        tree->chunks = chunk;
        tree->left = needed - sizeof(*chunk);
    }
    void *result = (char *)tree->chunks + tree->chunks->size - tree->left;
    tree->left -= size;
    /* Arena allocations are rounded to 16 bytes, so there is no byte tail. */
    void *at = result;
    size_t words = size / sizeof(uint64_t);
    __asm__ volatile("rep stosq" : "+D"(at), "+c"(words) : "a"(0ull) : "memory");
    return result;
}

void tree_free(struct tree *tree)
{
    while (tree->chunks) {
        struct tree_chunk *chunk = tree->chunks;
        tree->chunks = chunk->next;
        js_memory_free(chunk, chunk->size);
    }
}

/* --- Finding arrow functions ---------------------------------------------------------- */

/* In (a, b) => a + b, it only becomes clear at the end what the first bracket is. So all of them
 * are looked at before. The hard part is what a / means, for which it is necessary to know what is
 * in front of it. Where this is wrong in rare cases, the script cannot be read. */

struct bracket {
    enum token token;  /* TOKEN_TEMPLATE for a value in a template */
    uint32_t position;
    bool is_block;     /* { } around statements, or ( ) after a word such as `if` */
};

struct scan {
    struct lexer lexer;
    struct parser *parser;
    struct bracket *brackets; /* those that are open */
    uint32_t bracket_count, bracket_room, arrow_room;
};

static void *grow(struct tree *tree, const void *list, uint32_t count, uint32_t *room, size_t size)
{
    *room = *room ? 2 * *room : 64;
    void *larger = tree_get(tree, *room * size);
    if (count > 0)
        memcpy(larger, list, count * size);
    return larger;
}

static void open_bracket(struct scan *scan, enum token token, bool is_block)
{
    if (scan->bracket_count == scan->bracket_room)
        scan->brackets = grow(scan->parser->tree, scan->brackets, scan->bracket_count,
                              &scan->bracket_room, sizeof(struct bracket));
    scan->brackets[scan->bracket_count++] = (struct bracket){
        token, (uint32_t)(scan->lexer.token_start - scan->lexer.start), is_block };
}

static void add_arrow(struct scan *scan, uint32_t position)
{
    struct parser *parser = scan->parser;
    if (parser->arrow_count == scan->arrow_room)
        parser->arrows = grow(parser->tree, parser->arrows, parser->arrow_count,
                              &scan->arrow_room, sizeof(uint32_t));
    uint32_t i = parser->arrow_count++; /* an inner one can have come before */
    for (; i > 0 && parser->arrows[i - 1] > position; i--)
        parser->arrows[i] = parser->arrows[i - 1];
    parser->arrows[i] = position;
}

/* Whether a { after this token has statements in it. */
static bool starts_block(const struct scan *scan, enum token before)
{
    switch (before) {
    case TOKEN_END:
    case TOKEN_SEMICOLON:
    case TOKEN_OPEN_CURLY:
    case TOKEN_CLOSE_CURLY:
    case TOKEN_CLOSE:
    case TOKEN_ARROW:
    case TOKEN_ELSE:
    case TOKEN_DO:
    case TOKEN_TRY:
    case TOKEN_FINALLY:
    case TOKEN_NAME:
        return true;
    case TOKEN_COLON:
        return scan->bracket_count == 0 || (scan->brackets[scan->bracket_count - 1].is_block &&
                                            scan->brackets[scan->bracket_count - 1].token ==
                                                TOKEN_OPEN_CURLY);
    default:
        return false;
    }
}

/* Whether a value ends with this token, so that a / after it divides. */
static bool ends_value(enum token token, bool was_block)
{
    switch (token) {
    case TOKEN_NAME:
    case TOKEN_HIDDEN:
    case TOKEN_NUMBER:
    case TOKEN_STRING:
    case TOKEN_TEMPLATE:
    case TOKEN_REGEXP:
    case TOKEN_THIS:
    case TOKEN_SUPER:
    case TOKEN_NULL:
    case TOKEN_TRUE:
    case TOKEN_FALSE:
    case TOKEN_INCREMENT:
    case TOKEN_DECREMENT:
    case TOKEN_CLOSE_SQUARE:
        return true;
    case TOKEN_CLOSE:
    case TOKEN_CLOSE_CURLY:
        return !was_block;
    default:
        return false;
    }
}

static void find_arrows(void *context)
{
    struct scan *scan = context;
    struct lexer *lexer = &scan->lexer;
    enum token before = TOKEN_END;
    bool was_block = false; /* the bracket that has been closed by the token before */
    uint32_t closed = 0;    /* where that started */
    lexer_next(lexer);
    while (lexer->token != TOKEN_END) {
        enum token token = lexer->token;
        bool is_block = false;
        struct bracket *last = scan->bracket_count ? &scan->brackets[scan->bracket_count - 1]
                                                   : NULL;
        if ((token == TOKEN_DIVIDE ||
             (token == TOKEN_ASSIGN && lexer->operator == TOKEN_DIVIDE)) &&
            !ends_value(before, was_block)) {
            lexer_read_regexp(lexer);
            token = TOKEN_REGEXP;
        } else if (token == TOKEN_ARROW && before == TOKEN_CLOSE) {
            add_arrow(scan, closed);
        } else if (token == TOKEN_OPEN) {
            open_bracket(scan, token, before == TOKEN_IF || before == TOKEN_WHILE ||
                                          before == TOKEN_FOR || before == TOKEN_WITH);
        } else if (token == TOKEN_OPEN_CURLY) {
            open_bracket(scan, token, starts_block(scan, before));
        } else if (token == TOKEN_OPEN_SQUARE) {
            open_bracket(scan, token, false);
        } else if (token == TOKEN_CLOSE_CURLY && last && last->token == TOKEN_TEMPLATE) {
            scan->bracket_count--;
            lexer_read_template(lexer);
            token = TOKEN_TEMPLATE;
        } else if (last && (token == TOKEN_CLOSE || token == TOKEN_CLOSE_SQUARE ||
                            token == TOKEN_CLOSE_CURLY)) {
            is_block = last->is_block;
            closed = last->position;
            scan->bracket_count--;
        }
        if (token == TOKEN_TEMPLATE && !lexer->is_last) {
            open_bracket(scan, TOKEN_TEMPLATE, false);
            token = TOKEN_OPEN;
        } else if (before == TOKEN_DOT || before == TOKEN_OPTIONAL) {
            token = token == TOKEN_OPEN || token == TOKEN_OPEN_SQUARE ? token
                                                                      : TOKEN_NAME; /* a.if */
        }
        was_block = is_block;
        before = token;
        lexer_next(lexer);
    }
}

static struct syntax *new_syntax(struct parser *parser, enum syntax_type type)
{
    struct syntax *syntax = tree_get(parser->tree, sizeof(*syntax));
    syntax->type = (uint8_t)type;
    syntax->line = parser->lexer.token_line;
    return syntax;
}

/* --- Variables --------------------------------------------------------------------- */

static struct scope *open_scope(struct parser *parser)
{
    struct scope *scope = tree_get(parser->tree, sizeof(*scope));
    scope->outer = parser->scope;
    scope->function = parser->function;
    scope->end = &scope->first;
    scope->functions_end = &scope->functions;
    parser->scope = scope;
    return scope;
}

static void close_scope(struct parser *parser)
{
    parser->scope = parser->scope->outer;
}

static void add_to_table(struct scope *scope, struct variable *variable)
{
    uint32_t place = variable->name->hash & (uint32_t)(scope->table_size - 1);
    while (scope->table[place])
        place = (place + 1) & (uint32_t)(scope->table_size - 1);
    scope->table[place] = variable;
}

struct variable *scope_find(const struct scope *scope, const struct js_string *name)
{
    if (!scope->table) {
        struct variable *variable = scope->first;
        while (variable && variable->name != name)
            variable = variable->next;
        return variable;
    }
    for (uint32_t place = name->hash & (uint32_t)(scope->table_size - 1); scope->table[place];
         place = (place + 1) & (uint32_t)(scope->table_size - 1)) {
        if (scope->table[place]->name == name)
            return scope->table[place];
    }
    return NULL;
}

static bool is_lexical(enum variable_kind kind)
{
    return kind >= VARIABLE_LET;
}

static struct variable *declare_in(struct parser *parser, struct scope *scope,
                                   struct js_string *name, enum variable_kind kind)
{
    struct variable *variable = scope_find(scope, name);
    if (variable) {
        if (is_lexical(kind) || is_lexical(variable->kind))
            lexer_fail(&parser->lexer, "a variable is declared twice");
        return variable;
    }
    variable = tree_get(parser->tree, sizeof(*variable));
    variable->name = name;
    variable->kind = kind;
    variable->scope = scope;
    variable->position = is_lexical(kind) ? UINT32_MAX : 0;
    *scope->end = variable;
    scope->end = &variable->next;
    scope->count++;
    if (scope->count > MAX_LISTED && 2 * scope->count > scope->table_size) {
        scope->table_size = scope->table_size ? 4 * scope->table_size : 64;
        scope->table = tree_get(parser->tree, (size_t)scope->table_size * sizeof(*scope->table));
        for (struct variable *other = scope->first; other; other = other->next)
            add_to_table(scope, other);
    } else if (scope->table) {
        add_to_table(scope, variable);
    }
    return variable;
}

static void declare(struct parser *parser, struct js_string *name, enum variable_kind kind)
{
    bool is_local = is_lexical(kind);
    declare_in(parser, is_local ? parser->scope : parser->function->scope, name, kind);
}

static uint32_t position_of(const struct parser *parser, const char *at)
{
    return (uint32_t)(at - parser->source->text);
}

static struct syntax *new_name(struct parser *parser, struct js_string *name)
{
    struct syntax *syntax = new_syntax(parser, SYNTAX_NAME);
    syntax->string = name;
    syntax->scope = parser->scope;
    syntax->position = position_of(parser, parser->lexer.token_start);
    syntax->a = parser->tree->names;
    parser->tree->names = syntax;
    return syntax;
}

/* The function that `this` and the like belong to, as arrow functions do not have their own. */
static struct function *real_function(const struct parser *parser)
{
    struct function *function = parser->function;
    while (function->is_arrow && function->outer)
        function = function->outer;
    return function;
}

/* Something that arrow functions take from the function around them, in a variable of that. */
static struct syntax *new_shared(struct parser *parser, struct js_string *name,
                                 enum syntax_type type)
{
    struct function *function = real_function(parser);
    if (function == parser->function && !function->is_derived)
        return new_syntax(parser, type);
    if (function->is_script)
        return type == SYNTAX_THIS ? new_name(parser, js_word_atom("globalThis"))
                                   : new_syntax(parser, type);
    if (type == SYNTAX_NEW_TARGET && function == parser->function)
        return new_syntax(parser, type);
    if (!scope_find(function->scope, name))
        declare_in(parser, function->scope, name,
                   type == SYNTAX_THIS && function->is_derived ? VARIABLE_LET : VARIABLE_VAR);
    return new_name(parser, name);
}

/* Find out which variable each name means, and which ones functions inside of others use. */
static void resolve_names(struct tree *tree)
{
    for (struct syntax *name = tree->names; name; name = name->a) {
        const struct scope *scope = name->scope;
        const struct function *function = scope->function;
        struct variable *variable = NULL;
        while (scope && !(variable = scope_find(scope, name->string)))
            scope = scope->outer;
        if (!variable || variable->is_global)
            continue;
        bool is_outside = scope->function != function;
        variable->is_boxed |= is_outside;
        if (is_lexical(variable->kind) &&
            (is_outside || scope->is_switch || name->position < variable->position ||
             variable->position == UINT32_MAX)) {
            name->flags |= FLAG_CHECKED;
            variable->is_checked = true;
        }
    }
}

/* --- Tokens -------------------------------------------------------------------------- */

static bool is_token(const struct parser *parser, enum token token)
{
    return parser->lexer.token == token;
}

static void next(struct parser *parser)
{
    lexer_next(&parser->lexer);
}

static bool skip(struct parser *parser, enum token token)
{
    if (!is_token(parser, token))
        return false;
    next(parser);
    return true;
}

static _Noreturn void fail(const struct parser *parser)
{
    const struct lexer *lexer = &parser->lexer;
    int length = (int)(lexer->at - lexer->token_start);
    if (lexer->token == TOKEN_END)
        lexer_fail(lexer, "the script ends too early");
    js_throw(JS_SYNTAX_ERROR, "\"%.*s\" is not expected here (line %d)",
             length < 40 ? length : 40, lexer->token_start, lexer->token_line);
}

static void expect(struct parser *parser, enum token token)
{
    if (!skip(parser, token))
        fail(parser);
}

/* Whether the token is a word that is only special in some places. */
static bool is_word(const struct parser *parser, const char *word)
{
    const struct js_string *string = parser->lexer.string;
    return is_token(parser, TOKEN_NAME) && !parser->lexer.is_escaped && !string->is_wide &&
           strcmp(string->bytes, word) == 0;
}

static bool is_yield(const struct parser *parser)
{
    return parser->function->is_generator && is_word(parser, "yield");
}

static bool is_await(const struct parser *parser)
{
    return parser->function->is_async && is_word(parser, "await");
}

/* A statement also ends where a line does. */
static void end_statement(struct parser *parser)
{
    if (!skip(parser, TOKEN_SEMICOLON) && !is_token(parser, TOKEN_CLOSE_CURLY) &&
        !is_token(parser, TOKEN_END) && !parser->lexer.is_after_line)
        fail(parser);
}

static struct js_string *read_name(struct parser *parser)
{
    if (!is_token(parser, TOKEN_NAME) || is_yield(parser) || is_await(parser))
        fail(parser);
    struct js_string *name = parser->lexer.string;
    next(parser);
    return name;
}

/* Whether the bracket at the current position is the start of an arrow function. */
static bool is_arrow_function(const struct parser *parser)
{
    uint32_t position = (uint32_t)(parser->lexer.token_start - parser->lexer.start);
    uint32_t low = 0, high = parser->arrow_count;
    while (low < high) {
        uint32_t middle = (low + high) / 2;
        if (parser->arrows[middle] < position)
            low = middle + 1;
        else
            high = middle;
    }
    return low < parser->arrow_count && parser->arrows[low] == position;
}

/* --- Patterns ---------------------------------------------------------------------------- */

static struct syntax *parse_assignment(struct parser *parser);
static struct syntax *parse_expression(struct parser *parser);
static struct syntax *parse_statement(struct parser *parser);
static struct syntax *parse_key(struct parser *parser, struct syntax *property);

/* Check that something can be assigned to a value. Lists and objects become patterns. */
static void make_pattern(struct parser *parser, struct syntax *value)
{
    bool is_list = value->type == SYNTAX_ARRAY || value->type == SYNTAX_OBJECT;
    if (value->type == SYNTAX_NAME || value->type == SYNTAX_MEMBER)
        return;
    if (!is_list || value->flags & FLAG_BRACKETS)
        lexer_fail(&parser->lexer, "nothing can be assigned to this");
    for (struct syntax *part = value->list; part; part = part->next) {
        struct syntax **target = part->type == SYNTAX_PROPERTY ? &part->b
                               : part->type == SYNTAX_SPREAD ? &part->a : NULL;
        struct syntax *inner = target ? *target : part;
        if (part->type == SYNTAX_HOLE || inner->type == SYNTAX_DEFAULT)
            continue;
        if (inner->type == SYNTAX_ASSIGN && inner->operator == TOKEN_ASSIGN &&
            !(inner->flags & FLAG_BRACKETS))
            inner->type = SYNTAX_DEFAULT; /* its left side has been checked already */
        else
            make_pattern(parser, inner);
    }
}

/* Use the name of a variable for a function that has none. */
static void name_function(struct syntax *value, struct js_string *name)
{
    if (value->type == SYNTAX_FUNCTION && !value->function->name)
        value->function->name = name;
    else if (value->type == SYNTAX_CLASS && !value->b->function->name)
        value->b->function->name = name;
}

static struct syntax *parse_binding(struct parser *parser, enum variable_kind kind);

/* A part of a pattern, which can have a default. */
static struct syntax *parse_binding_part(struct parser *parser, enum variable_kind kind)
{
    struct syntax *target = parse_binding(parser, kind);
    if (!is_token(parser, TOKEN_ASSIGN) || parser->lexer.operator != TOKEN_ASSIGN)
        return target;
    next(parser);
    struct syntax *part = new_syntax(parser, SYNTAX_DEFAULT);
    bool has_no_in = parser->has_no_in;
    parser->has_no_in = false;
    part->a = target;
    part->b = parse_assignment(parser);
    parser->has_no_in = has_no_in;
    if (target->type == SYNTAX_NAME)
        name_function(part->b, target->string);
    return part;
}

/* What is declared: a name or a pattern. */
static struct syntax *parse_binding(struct parser *parser, enum variable_kind kind)
{
    js_check_stack();
    bool is_array = is_token(parser, TOKEN_OPEN_SQUARE);
    if (!is_array && !is_token(parser, TOKEN_OPEN_CURLY)) {
        struct syntax *name = new_name(parser, parser->lexer.string);
        declare(parser, read_name(parser), kind);
        return name;
    }
    struct syntax *pattern = new_syntax(parser, is_array ? SYNTAX_ARRAY : SYNTAX_OBJECT);
    struct syntax **end = &pattern->list;
    enum token close = is_array ? TOKEN_CLOSE_SQUARE : TOKEN_CLOSE_CURLY;
    next(parser);
    while (!is_token(parser, close)) {
        struct syntax *part;
        if (is_array && is_token(parser, TOKEN_COMMA)) {
            part = new_syntax(parser, SYNTAX_HOLE);
        } else if (is_token(parser, TOKEN_DOTS)) {
            part = new_syntax(parser, SYNTAX_SPREAD);
            next(parser);
            part->a = parse_binding(parser, kind);
        } else if (is_array) {
            part = parse_binding_part(parser, kind);
        } else {
            part = new_syntax(parser, SYNTAX_PROPERTY);
            bool is_name = is_token(parser, TOKEN_NAME);
            struct lexer before = parser->lexer;
            parse_key(parser, part);
            if (!skip(parser, TOKEN_COLON)) {
                if (!is_name)
                    fail(parser);
                parser->lexer = before;
            }
            part->b = parse_binding_part(parser, kind);
        }
        *end = part;
        end = &part->next;
        if (!is_token(parser, close))
            expect(parser, TOKEN_COMMA);
    }
    next(parser);
    return pattern;
}

/* --- Functions -------------------------------------------------------------------------- */

static struct function *open_function(struct parser *parser, struct js_string *name)
{
    struct function *function = tree_get(parser->tree, sizeof(*function));
    function->outer = parser->function;
    function->name = name;
    function->line = parser->lexer.token_line;
    function->is_strict = parser->function && parser->function->is_strict;
    function->start = position_of(parser, parser->lexer.token_start);
    parser->function = function;
    function->scope = open_scope(parser);
    return function;
}

static void close_function(struct parser *parser, const char *end)
{
    parser->function->end = position_of(parser, end);
    close_scope(parser);
    parser->function = parser->function->outer;
}

/* "use strict" and the like, which is before everything else in a function. */
static void read_directives(struct parser *parser)
{
    struct lexer lexer = parser->lexer;
    while (lexer.token == TOKEN_STRING) {
        bool is_strict = lexer.at - lexer.token_start == 12 &&
                         memcmp(lexer.token_start + 1, "use strict", 10) == 0;
        lexer_next(&lexer);
        if (lexer.token == TOKEN_SEMICOLON)
            lexer_next(&lexer);
        else if (lexer.token != TOKEN_CLOSE_CURLY && !lexer.is_after_line)
            return;
        parser->function->is_strict |= is_strict;
    }
}

static struct syntax *parse_statements(struct parser *parser, enum token end)
{
    struct syntax *first = NULL, **last = &first;
    while (!is_token(parser, end)) {
        *last = parse_statement(parser);
        last = &(*last)->next;
    }
    return first;
}

static void parse_parameters(struct parser *parser)
{
    struct function *function = parser->function;
    struct syntax **end = &function->parameters;
    function->has_plain_parameters = true;
    expect(parser, TOKEN_OPEN);
    while (!is_token(parser, TOKEN_CLOSE)) {
        struct syntax *parameter;
        if (is_token(parser, TOKEN_DOTS)) {
            parameter = new_syntax(parser, SYNTAX_SPREAD);
            next(parser);
            parameter->a = parse_binding(parser, VARIABLE_PARAMETER);
        } else {
            parameter = parse_binding_part(parser, VARIABLE_PARAMETER);
        }
        function->has_plain_parameters &= parameter->type == SYNTAX_NAME;
        *end = parameter;
        end = &parameter->next;
        if (!is_token(parser, TOKEN_CLOSE))
            expect(parser, TOKEN_COMMA);
    }
    next(parser);
}

/* Read the body in curly brackets, and close the function. */
static void parse_body(struct parser *parser)
{
    struct function *function = parser->function;
    bool has_no_in = parser->has_no_in;
    parser->has_no_in = false;
    if (!is_token(parser, TOKEN_OPEN_CURLY))
        fail(parser);
    next(parser);
    read_directives(parser);
    function->body = parse_statements(parser, TOKEN_CLOSE_CURLY);
    const char *end = parser->lexer.at;
    parser->has_no_in = has_no_in;
    close_function(parser, end);
    next(parser);
}

/* The current token is `function`, maybe after `async`, which started at `start`. */
static struct syntax *parse_function(struct parser *parser, const char *start, bool is_async,
                                     bool is_statement)
{
    struct syntax *syntax = new_syntax(parser, SYNTAX_FUNCTION);
    next(parser);
    bool is_generator = skip(parser, TOKEN_TIMES);
    struct js_string *name = NULL;
    if (is_token(parser, TOKEN_NAME)) { /* it can be `yield` or `await` here */
        name = parser->lexer.string;
        next(parser);
    } else if (is_statement) {
        fail(parser);
    }
    struct function *function = open_function(parser, name);
    syntax->function = function;
    function->start = position_of(parser, start);
    function->is_async = is_async;
    function->is_generator = is_generator;
    parse_parameters(parser);
    parse_body(parser);
    /* Its own name can be used in it, unless something else there has the same one. */
    if (name && !is_statement && !scope_find(function->scope, name))
        function->self = declare_in(parser, function->scope, name, VARIABLE_FUNCTION);
    return syntax;
}

static struct syntax *parse_arrow_function(struct parser *parser, const char *start, bool is_async)
{
    struct syntax *syntax = new_syntax(parser, SYNTAX_FUNCTION);
    struct function *function = open_function(parser, NULL);
    syntax->function = function;
    function->start = position_of(parser, start);
    function->is_arrow = true;
    function->is_async = is_async;
    if (is_token(parser, TOKEN_OPEN)) {
        parse_parameters(parser);
    } else {
        function->has_plain_parameters = true;
        function->parameters = parse_binding(parser, VARIABLE_PARAMETER);
    }
    if (!is_token(parser, TOKEN_ARROW) || parser->lexer.is_after_line)
        fail(parser);
    next(parser);
    if (is_token(parser, TOKEN_OPEN_CURLY)) {
        parse_body(parser);
        return syntax;
    }
    function->is_expression = true;
    function->body = parse_assignment(parser);
    close_function(parser, parser->lexer.last_end);
    return syntax;
}

/* A method, whose name has been read already. */
static struct syntax *parse_method(struct parser *parser, const char *start, bool is_async,
                                   bool is_generator, bool is_class, bool is_derived)
{
    struct syntax *syntax = new_syntax(parser, SYNTAX_FUNCTION);
    struct function *function = open_function(parser, NULL);
    syntax->function = function;
    function->start = position_of(parser, start);
    function->is_method = true;
    function->is_async = is_async;
    function->is_generator = is_generator;
    function->is_class = is_class;
    function->is_derived = is_derived;
    if (is_derived)
        new_shared(parser, js.names.this_word, SYNTAX_THIS);
    parse_parameters(parser);
    parse_body(parser);
    return syntax;
}

/* The value of a property of a class, or a block in it, as a function that is called for it. */
static struct syntax *parse_initial_value(struct parser *parser, bool is_block)
{
    struct syntax *syntax = new_syntax(parser, SYNTAX_FUNCTION);
    struct function *function = open_function(parser, js.names.empty);
    syntax->function = function;
    function->is_method = true;
    function->has_plain_parameters = true;
    if (is_block) {
        parse_body(parser);
        return syntax;
    }
    function->is_expression = true;
    function->body = parse_assignment(parser);
    close_function(parser, parser->lexer.last_end);
    return syntax;
}

/* --- Objects and classes ------------------------------------------------------------------- */

/* Read the name of a property into property->a. */
static struct syntax *parse_key(struct parser *parser, struct syntax *property)
{
    struct lexer *lexer = &parser->lexer;
    struct syntax *key;
    if (is_token(parser, TOKEN_OPEN_SQUARE)) {
        next(parser);
        bool has_no_in = parser->has_no_in;
        parser->has_no_in = false;
        key = parse_assignment(parser);
        parser->has_no_in = has_no_in;
        property->flags |= FLAG_COMPUTED;
        if (!is_token(parser, TOKEN_CLOSE_SQUARE))
            fail(parser);
    } else if (is_token(parser, TOKEN_NUMBER)) {
        key = new_syntax(parser, SYNTAX_NUMBER);
        key->number = lexer->number;
    } else if (is_token(parser, TOKEN_NAME) || is_token(parser, TOKEN_STRING) ||
               is_token(parser, TOKEN_HIDDEN) || lexer->token >= TOKEN_BREAK ||
               is_token(parser, TOKEN_IN) || is_token(parser, TOKEN_INSTANCEOF)) {
        key = new_syntax(parser, SYNTAX_STRING);
        key->string = lexer->string;
    } else {
        fail(parser);
    }
    next(parser);
    property->a = key;
    return key;
}

/* Whether a word such as `get` is followed by the name that it is about. */
static bool is_modifier(const struct parser *parser, const char *word)
{
    if (!is_word(parser, word))
        return false;
    struct lexer lexer = parser->lexer;
    lexer_next(&lexer);
    return lexer.token != TOKEN_OPEN && lexer.token != TOKEN_COLON && lexer.token != TOKEN_COMMA &&
           lexer.token != TOKEN_CLOSE_CURLY && lexer.token != TOKEN_ASSIGN &&
           lexer.token != TOKEN_SEMICOLON;
}

/* Read what can be before a name, and the name itself. */
static struct syntax *parse_property_start(struct parser *parser, bool *is_async,
                                           bool *is_generator)
{
    struct syntax *property = new_syntax(parser, SYNTAX_PROPERTY);
    *is_async = is_modifier(parser, "async");
    if (*is_async)
        next(parser);
    *is_generator = skip(parser, TOKEN_TIMES);
    if (!*is_async && !*is_generator) {
        bool is_getter = is_modifier(parser, "get");
        if (is_getter || is_modifier(parser, "set")) {
            property->flags |= is_getter ? FLAG_GETTER : FLAG_SETTER;
            next(parser);
        }
    }
    parse_key(parser, property);
    return property;
}

static void name_property(struct syntax *property)
{
    if (property->a->type == SYNTAX_STRING && !(property->flags & FLAG_COMPUTED))
        name_function(property->b, js_atom_from(property->a->string));
}

static struct syntax *parse_object(struct parser *parser)
{
    struct syntax *object = new_syntax(parser, SYNTAX_OBJECT), **end = &object->list;
    next(parser);
    while (!is_token(parser, TOKEN_CLOSE_CURLY)) {
        struct syntax *property;
        if (is_token(parser, TOKEN_DOTS)) {
            property = new_syntax(parser, SYNTAX_SPREAD);
            next(parser);
            property->a = parse_assignment(parser);
        } else {
            bool is_async, is_generator;
            const char *start = parser->lexer.token_start;
            struct lexer before = parser->lexer;
            property = parse_property_start(parser, &is_async, &is_generator);
            if (is_token(parser, TOKEN_OPEN)) {
                property->flags |= FLAG_METHOD;
                property->b = parse_method(parser, start, is_async, is_generator, false, false);
            } else if (skip(parser, TOKEN_COLON)) {
                property->b = parse_assignment(parser);
            } else { /* {name}, and {name = 1} in a pattern */
                if (before.token != TOKEN_NAME || property->flags)
                    fail(parser);
                parser->lexer = before;
                property->flags = FLAG_SHORT;
                property->b = parse_assignment(parser);
                if (property->b->type == SYNTAX_ASSIGN && property->b->operator == TOKEN_ASSIGN)
                    property->b->type = SYNTAX_DEFAULT;
                else if (property->b->type != SYNTAX_NAME)
                    fail(parser);
            }
            name_property(property);
        }
        *end = property;
        end = &property->next;
        if (!is_token(parser, TOKEN_CLOSE_CURLY))
            expect(parser, TOKEN_COMMA);
    }
    next(parser);
    return object;
}

static bool is_constructor(const struct syntax *property)
{
    return property->a->type == SYNTAX_STRING &&
           !(property->flags & (FLAG_COMPUTED | FLAG_STATIC)) &&
           js_atom_from(property->a->string) == js.names.constructor;
}

static struct syntax *parse_member(struct parser *parser, bool is_derived)
{
    const char *start = parser->lexer.token_start;
    bool is_static = is_modifier(parser, "static"), is_async, is_generator;
    if (is_static)
        next(parser);
    if (is_static && is_token(parser, TOKEN_OPEN_CURLY)) {
        struct syntax *block = new_syntax(parser, SYNTAX_PROPERTY);
        block->flags = FLAG_STATIC | FLAG_BLOCK;
        block->b = parse_initial_value(parser, true);
        return block;
    }
    struct syntax *property = parse_property_start(parser, &is_async, &is_generator);
    property->flags |= is_static ? FLAG_STATIC : 0;
    if (is_token(parser, TOKEN_OPEN)) {
        bool is_class = is_constructor(property);
        property->flags |= FLAG_METHOD;
        property->b = parse_method(parser, start, is_async, is_generator, is_class,
                                   is_class && is_derived);
    } else {
        property->flags |= FLAG_FIELD;
        if (skip(parser, TOKEN_ASSIGN)) {
            property->b = parse_initial_value(parser, false);
            struct function *function = property->b->function;
            if (property->a->type == SYNTAX_STRING && !(property->flags & FLAG_COMPUTED))
                name_function(function->body, js_atom_from(property->a->string));
        }
        end_statement(parser);
    }
    if (property->b && property->flags & FLAG_METHOD)
        name_property(property);
    return property;
}

/* The constructor of a class that does not have one. It calls that of the parent, if there is
 * one. */
static struct syntax *default_constructor(struct parser *parser, bool is_derived)
{
    struct syntax *syntax = new_syntax(parser, SYNTAX_FUNCTION);
    struct function *function = open_function(parser, NULL);
    syntax->function = function;
    function->is_method = function->is_class = function->has_plain_parameters = true;
    function->is_derived = is_derived;
    if (is_derived) {
        struct js_string *name = js_word_atom("values");
        struct syntax *rest = new_syntax(parser, SYNTAX_SPREAD);
        struct syntax *call = new_syntax(parser, SYNTAX_CALL);
        declare(parser, name, VARIABLE_PARAMETER);
        rest->a = new_name(parser, name);
        function->parameters = rest;
        function->has_plain_parameters = false;
        call->a = new_syntax(parser, SYNTAX_SUPER);
        call->a->a = new_shared(parser, js.names.this_word, SYNTAX_THIS);
        call->a->b = new_shared(parser, js.names.new_target, SYNTAX_NEW_TARGET);
        call->list = new_syntax(parser, SYNTAX_SPREAD);
        call->list->a = new_name(parser, name);
        function->body = new_syntax(parser, SYNTAX_EXPRESSION);
        function->body->a = call;
    }
    close_function(parser, parser->lexer.token_start);
    return syntax;
}

static struct syntax *parse_class(struct parser *parser, bool is_statement)
{
    struct syntax *class = new_syntax(parser, SYNTAX_CLASS), **end = &class->list;
    class->position = position_of(parser, parser->lexer.token_start);
    next(parser);
    struct js_string *name = is_token(parser, TOKEN_NAME) ? read_name(parser) : NULL;
    if (is_statement && !name)
        fail(parser);
    bool was_strict = parser->function->is_strict;
    parser->function->is_strict = true;
    class->string = name;
    class->scope = open_scope(parser);
    if (name) {
        declare(parser, name, VARIABLE_CONST);
        class->c = new_name(parser, name); /* to give it its value */
    }
    if (skip(parser, TOKEN_EXTENDS))
        class->a = parse_assignment(parser); /* more than is allowed, but that does no harm */
    expect(parser, TOKEN_OPEN_CURLY);
    while (!is_token(parser, TOKEN_CLOSE_CURLY)) {
        if (skip(parser, TOKEN_SEMICOLON))
            continue;
        struct syntax *member = parse_member(parser, class->a);
        if (member->flags & FLAG_METHOD && is_constructor(member)) {
            class->b = member->b;
            continue;
        }
        *end = member;
        end = &member->next;
    }
    if (!class->b)
        class->b = default_constructor(parser, class->a);
    class->b->function->start = class->position; /* as a text, it is the whole class */
    class->b->function->end = position_of(parser, parser->lexer.at);
    class->b->function->name = name;
    close_scope(parser);
    parser->function->is_strict = was_strict;
    next(parser);
    return class;
}

/* --- Values ----------------------------------------------------------------------------------- */

static struct syntax *parse_template(struct parser *parser, struct syntax *tag)
{
    struct syntax *template = new_syntax(parser, SYNTAX_TEMPLATE), **end = &template->list;
    struct lexer *lexer = &parser->lexer;
    template->a = tag;
    for (;;) {
        struct syntax *part = new_syntax(parser, SYNTAX_STRING);
        part->string = lexer->string;
        part->raw = lexer->raw;
        if (!part->string && !tag)
            lexer_fail(lexer, "a code in a template is not valid");
        *end = part;
        end = &part->next;
        if (lexer->is_last)
            break;
        next(parser);
        bool has_no_in = parser->has_no_in;
        parser->has_no_in = false;
        *end = parse_expression(parser);
        end = &(*end)->next;
        parser->has_no_in = has_no_in;
        if (!is_token(parser, TOKEN_CLOSE_CURLY))
            fail(parser);
        lexer_read_template(lexer);
    }
    next(parser);
    return template;
}

static struct syntax *parse_array(struct parser *parser)
{
    struct syntax *array = new_syntax(parser, SYNTAX_ARRAY), **end = &array->list;
    next(parser);
    while (!is_token(parser, TOKEN_CLOSE_SQUARE)) {
        struct syntax *item;
        if (is_token(parser, TOKEN_COMMA)) {
            item = new_syntax(parser, SYNTAX_HOLE);
        } else if (is_token(parser, TOKEN_DOTS)) {
            item = new_syntax(parser, SYNTAX_SPREAD);
            next(parser);
            item->a = parse_assignment(parser);
        } else {
            item = parse_assignment(parser);
        }
        *end = item;
        end = &item->next;
        if (!is_token(parser, TOKEN_CLOSE_SQUARE))
            expect(parser, TOKEN_COMMA);
    }
    next(parser);
    return array;
}

/* Arguments in brackets, as a list. */
static struct syntax *parse_arguments(struct parser *parser)
{
    struct syntax *first = NULL, **end = &first;
    bool has_no_in = parser->has_no_in;
    parser->has_no_in = false;
    next(parser);
    while (!is_token(parser, TOKEN_CLOSE)) {
        struct syntax *argument;
        if (is_token(parser, TOKEN_DOTS)) {
            argument = new_syntax(parser, SYNTAX_SPREAD);
            next(parser);
            argument->a = parse_assignment(parser);
        } else {
            argument = parse_assignment(parser);
        }
        *end = argument;
        end = &argument->next;
        if (!is_token(parser, TOKEN_CLOSE))
            expect(parser, TOKEN_COMMA);
    }
    next(parser);
    parser->has_no_in = has_no_in;
    return first;
}

static struct syntax *parse_name_value(struct parser *parser)
{
    struct lexer *lexer = &parser->lexer;
    const char *start = lexer->token_start;
    struct lexer after = *lexer;
    lexer_next(&after);
    if (is_word(parser, "async") && !after.is_after_line) {
        if (after.token == TOKEN_FUNCTION) {
            next(parser);
            return parse_function(parser, start, true, false);
        }
        bool is_arrow = after.token == TOKEN_NAME;
        if (after.token == TOKEN_OPEN) {
            struct parser other = *parser;
            other.lexer.token_start = after.token_start;
            is_arrow = is_arrow_function(&other);
        }
        if (is_arrow) {
            next(parser);
            return parse_arrow_function(parser, start, true);
        }
    }
    if (after.token == TOKEN_ARROW && !after.is_after_line)
        return parse_arrow_function(parser, start, false);
    struct syntax *name = new_name(parser, lexer->string);
    struct function *function = real_function(parser);
    if (lexer->string == js.names.arguments_word && !function->is_script &&
        !scope_find(function->scope, lexer->string)) {
        declare_in(parser, function->scope, lexer->string, VARIABLE_VAR);
        function->uses_arguments = true;
    }
    read_name(parser);
    return name;
}

static struct syntax *parse_primary(struct parser *parser)
{
    struct lexer *lexer = &parser->lexer;
    struct syntax *value;
    switch (lexer->token) {
    case TOKEN_NAME:
        return parse_name_value(parser);
    case TOKEN_NUMBER:
        value = new_syntax(parser, SYNTAX_NUMBER);
        value->number = lexer->number;
        break;
    case TOKEN_STRING:
        value = new_syntax(parser, SYNTAX_STRING);
        value->string = lexer->string;
        break;
    case TOKEN_HIDDEN: /* #name in object */
        value = new_syntax(parser, SYNTAX_STRING);
        value->string = lexer->string;
        next(parser);
        if (!is_token(parser, TOKEN_IN))
            fail(parser);
        return value;
    case TOKEN_TEMPLATE:
        return parse_template(parser, NULL);
    case TOKEN_DIVIDE:
    case TOKEN_ASSIGN:
        if (lexer->token == TOKEN_ASSIGN && lexer->operator != TOKEN_DIVIDE)
            fail(parser);
        lexer_read_regexp(lexer);
        value = new_syntax(parser, SYNTAX_REGEXP);
        value->string = lexer->string;
        value->raw = lexer->raw;
        break;
    case TOKEN_NULL:
    case TOKEN_TRUE:
    case TOKEN_FALSE:
        value = new_syntax(parser, SYNTAX_CONSTANT);
        value->operator = (uint8_t)lexer->token;
        break;
    case TOKEN_THIS:
        value = new_shared(parser, js.names.this_word, SYNTAX_THIS);
        break;
    case TOKEN_SUPER:
        value = new_syntax(parser, SYNTAX_SUPER);
        next(parser);
        if (!is_token(parser, TOKEN_OPEN) && !is_token(parser, TOKEN_DOT) &&
            !is_token(parser, TOKEN_OPEN_SQUARE))
            fail(parser);
        value->a = new_shared(parser, js.names.this_word, SYNTAX_THIS);
        if (is_token(parser, TOKEN_OPEN))
            value->b = new_shared(parser, js.names.new_target, SYNTAX_NEW_TARGET);
        return value;
    case TOKEN_IMPORT: /* import() fails when it is used */
        value = new_name(parser, lexer->string);
        next(parser);
        if (!is_token(parser, TOKEN_OPEN))
            lexer_fail(lexer, "modules are not supported");
        return value;
    case TOKEN_OPEN_SQUARE:
    case TOKEN_OPEN_CURLY:
    case TOKEN_OPEN: {
        bool has_no_in = parser->has_no_in;
        if (is_token(parser, TOKEN_OPEN) && is_arrow_function(parser))
            return parse_arrow_function(parser, lexer->token_start, false);
        parser->has_no_in = false;
        if (is_token(parser, TOKEN_OPEN_SQUARE)) {
            value = parse_array(parser);
        } else if (is_token(parser, TOKEN_OPEN_CURLY)) {
            value = parse_object(parser);
        } else {
            next(parser);
            value = parse_expression(parser);
            value->flags |= FLAG_BRACKETS;
            expect(parser, TOKEN_CLOSE);
        }
        parser->has_no_in = has_no_in;
        return value;
    }
    case TOKEN_FUNCTION:
        return parse_function(parser, lexer->token_start, false, false);
    case TOKEN_CLASS:
        return parse_class(parser, false);
    default:
        fail(parser);
    }
    next(parser);
    return value;
}

static struct syntax *parse_new(struct parser *parser)
{
    struct syntax *value = new_syntax(parser, SYNTAX_NEW);
    next(parser);
    if (skip(parser, TOKEN_DOT)) {
        if (!is_word(parser, "target"))
            fail(parser);
        value = new_shared(parser, js.names.new_target, SYNTAX_NEW_TARGET);
        next(parser);
        return value;
    }
    struct syntax *class = is_token(parser, TOKEN_NEW) ? parse_new(parser) : parse_primary(parser);
    for (;;) { /* what follows belongs to the name, up to the first bracket */
        struct syntax *member;
        if (is_token(parser, TOKEN_DOT)) {
            next(parser);
            member = new_syntax(parser, SYNTAX_MEMBER);
            if (is_token(parser, TOKEN_OPEN_SQUARE) || is_token(parser, TOKEN_STRING))
                fail(parser);
            member->string = js_atom_from(parse_key(parser, member)->string);
        } else if (is_token(parser, TOKEN_OPEN_SQUARE)) {
            member = new_syntax(parser, SYNTAX_MEMBER);
            next(parser);
            member->b = parse_expression(parser);
            expect(parser, TOKEN_CLOSE_SQUARE);
        } else {
            break;
        }
        member->a = class;
        class = member;
    }
    value->a = class;
    if (is_token(parser, TOKEN_OPEN))
        value->list = parse_arguments(parser);
    return value;
}

/* A value with everything that can follow it, such as .name, [index] and (arguments). */
static struct syntax *parse_postfix(struct parser *parser)
{
    struct syntax *value = is_token(parser, TOKEN_NEW) ? parse_new(parser) : parse_primary(parser);
    bool is_arrow = value->type == SYNTAX_FUNCTION && value->function->is_arrow &&
                    !(value->flags & FLAG_BRACKETS);
    bool is_chain = false;
    while (!is_arrow) {
        struct syntax *outer;
        bool is_optional = is_token(parser, TOKEN_OPTIONAL);
        if (is_optional) {
            next(parser);
            is_chain = true;
        }
        if (is_token(parser, TOKEN_OPEN)) {
            outer = new_syntax(parser, SYNTAX_CALL);
            outer->list = parse_arguments(parser);
        } else if (is_token(parser, TOKEN_OPEN_SQUARE)) {
            outer = new_syntax(parser, SYNTAX_MEMBER);
            bool has_no_in = parser->has_no_in;
            parser->has_no_in = false;
            next(parser);
            outer->b = parse_expression(parser);
            expect(parser, TOKEN_CLOSE_SQUARE);
            parser->has_no_in = has_no_in;
        } else if (is_optional || skip(parser, TOKEN_DOT)) {
            if (is_token(parser, TOKEN_STRING) || is_token(parser, TOKEN_NUMBER) ||
                is_token(parser, TOKEN_OPEN_SQUARE))
                fail(parser);
            outer = new_syntax(parser, SYNTAX_MEMBER);
            outer->string = js_atom_from(parse_key(parser, outer)->string);
            outer->a = NULL;
        } else if (is_token(parser, TOKEN_TEMPLATE)) {
            value = parse_template(parser, value);
            continue;
        } else {
            break;
        }
        outer->a = value;
        outer->flags = is_optional ? FLAG_OPTIONAL : 0;
        value = outer;
    }
    if (is_chain) {
        struct syntax *chain = new_syntax(parser, SYNTAX_CHAIN);
        chain->a = value;
        return chain;
    }
    return value;
}

static struct syntax *parse_unary(struct parser *parser)
{
    struct lexer *lexer = &parser->lexer;
    enum token token = lexer->token;
    js_check_stack();
    switch (token) {
    case TOKEN_PLUS:
    case TOKEN_MINUS:
    case TOKEN_NOT:
    case TOKEN_BIT_NOT:
    case TOKEN_TYPEOF:
    case TOKEN_VOID:
    case TOKEN_DELETE: {
        struct syntax *value = new_syntax(parser, SYNTAX_UNARY);
        next(parser);
        value->operator = (uint8_t)token;
        value->a = parse_unary(parser);
        if (is_token(parser, TOKEN_POWER))
            lexer_fail(lexer, "it is not clear what the operator before ** belongs to");
        if (token == TOKEN_MINUS && value->a->type == SYNTAX_NUMBER) {
            value->a->number = -value->a->number;
            return value->a;
        }
        return value;
    }
    case TOKEN_INCREMENT:
    case TOKEN_DECREMENT: {
        struct syntax *value = new_syntax(parser, SYNTAX_UPDATE);
        next(parser);
        value->operator = (uint8_t)token;
        value->a = parse_unary(parser);
        if (value->a->type != SYNTAX_NAME && value->a->type != SYNTAX_MEMBER)
            lexer_fail(lexer, "nothing can be assigned to this");
        return value;
    }
    default:
        break;
    }
    if (is_await(parser)) {
        struct syntax *value = new_syntax(parser, SYNTAX_AWAIT);
        next(parser);
        value->a = parse_unary(parser);
        return value;
    }
    struct syntax *value = parse_postfix(parser);
    if ((is_token(parser, TOKEN_INCREMENT) || is_token(parser, TOKEN_DECREMENT)) &&
        !lexer->is_after_line) {
        struct syntax *update = new_syntax(parser, SYNTAX_UPDATE);
        if (value->type != SYNTAX_NAME && value->type != SYNTAX_MEMBER)
            lexer_fail(lexer, "nothing can be assigned to this");
        update->operator = (uint8_t)lexer->token;
        update->flags = FLAG_AFTER;
        update->a = value;
        next(parser);
        return update;
    }
    return value;
}

/* How strongly an operator holds on to what is beside it, or 0. */
static int strength_of(const struct parser *parser)
{
    static const uint8_t strengths[] = { 1, 2, 3, 4, 5, 6, 7, 7, 7, 7, 8, 8, 8, 8, 8, 8, 9, 9, 9,
                                         10, 10, 11, 11, 11, 12 };
    enum token token = parser->lexer.token;
    if (token < TOKEN_COALESCE || token > TOKEN_POWER ||
        (token == TOKEN_IN && parser->has_no_in))
        return 0;
    return strengths[token - TOKEN_COALESCE];
}

static struct syntax *parse_binary(struct parser *parser, int weakest)
{
    struct syntax *left = parse_unary(parser);
    for (int strength; (strength = strength_of(parser)) >= weakest && strength > 0;) {
        enum token token = parser->lexer.token;
        struct syntax *value = new_syntax(parser, token <= TOKEN_AND ? SYNTAX_LOGICAL
                                                                     : SYNTAX_BINARY);
        next(parser);
        value->operator = (uint8_t)token;
        value->a = left;
        value->b = parse_binary(parser, token == TOKEN_POWER ? strength : strength + 1);
        left = value;
    }
    return left;
}

static struct syntax *parse_yield(struct parser *parser)
{
    struct syntax *value = new_syntax(parser, SYNTAX_YIELD);
    next(parser);
    if (parser->lexer.is_after_line)
        return value;
    if (skip(parser, TOKEN_TIMES))
        value->flags = FLAG_ALL;
    enum token token = parser->lexer.token;
    if (value->flags || (token != TOKEN_CLOSE && token != TOKEN_CLOSE_SQUARE &&
                         token != TOKEN_CLOSE_CURLY && token != TOKEN_COMMA &&
                         token != TOKEN_SEMICOLON && token != TOKEN_COLON && token != TOKEN_END &&
                         token != TOKEN_IN))
        value->a = parse_assignment(parser);
    return value;
}

/* A value without commas. */
static struct syntax *parse_assignment(struct parser *parser)
{
    if (is_yield(parser))
        return parse_yield(parser);
    struct syntax *left = parse_binary(parser, 1);
    if (is_token(parser, TOKEN_QUESTION)) {
        struct syntax *value = new_syntax(parser, SYNTAX_CONDITION);
        next(parser);
        value->a = left;
        bool has_no_in = parser->has_no_in;
        parser->has_no_in = false;
        value->b = parse_assignment(parser);
        parser->has_no_in = has_no_in;
        expect(parser, TOKEN_COLON);
        value->c = parse_assignment(parser);
        return value;
    }
    if (!is_token(parser, TOKEN_ASSIGN))
        return left;
    struct syntax *value = new_syntax(parser, SYNTAX_ASSIGN);
    value->operator = (uint8_t)parser->lexer.operator;
    if (value->operator != TOKEN_ASSIGN && left->type != SYNTAX_NAME && left->type != SYNTAX_MEMBER)
        lexer_fail(&parser->lexer, "nothing can be assigned to this");
    make_pattern(parser, left);
    next(parser);
    value->a = left;
    value->b = parse_assignment(parser);
    if (left->type == SYNTAX_NAME)
        name_function(value->b, left->string);
    return value;
}

static struct syntax *parse_expression(struct parser *parser)
{
    struct syntax *value = parse_assignment(parser);
    while (is_token(parser, TOKEN_COMMA)) {
        struct syntax *sequence = new_syntax(parser, SYNTAX_SEQUENCE);
        next(parser);
        sequence->a = value;
        sequence->b = parse_assignment(parser);
        value = sequence;
    }
    return value;
}

/* --- Statements ------------------------------------------------------------------------------- */

/* Whether `let` declares something here, and is no name. */
static bool is_let(const struct parser *parser)
{
    if (!is_word(parser, "let"))
        return false;
    struct lexer lexer = parser->lexer;
    lexer_next(&lexer);
    return lexer.token == TOKEN_NAME || lexer.token == TOKEN_OPEN_SQUARE ||
           lexer.token == TOKEN_OPEN_CURLY;
}

static bool is_declaration(const struct parser *parser)
{
    return is_token(parser, TOKEN_VAR) || is_token(parser, TOKEN_CONST) || is_let(parser);
}

static struct syntax *parse_declaration(struct parser *parser)
{
    struct syntax *statement = new_syntax(parser, SYNTAX_DECLARE), **end = &statement->list;
    enum variable_kind kind = is_token(parser, TOKEN_VAR) ? VARIABLE_VAR
                            : is_token(parser, TOKEN_CONST) ? VARIABLE_CONST : VARIABLE_LET;
    statement->operator = (uint8_t)kind;
    do {
        next(parser);
        struct variable **first = parser->scope->end;
        struct syntax *target = parse_binding(parser, kind), *value = target;
        if (is_token(parser, TOKEN_ASSIGN) && parser->lexer.operator == TOKEN_ASSIGN) {
            value = new_syntax(parser, SYNTAX_ASSIGN);
            value->operator = TOKEN_ASSIGN;
            next(parser);
            value->a = target;
            value->b = parse_assignment(parser);
            if (target->type == SYNTAX_NAME)
                name_function(value->b, target->string);
        } else if ((kind == VARIABLE_CONST || target->type != SYNTAX_NAME) &&
                   !is_word(parser, "of") && !is_token(parser, TOKEN_IN)) {
            lexer_fail(&parser->lexer, "a value is missing in the declaration");
        }
        for (struct variable *variable = *first; variable && is_lexical(kind);
             variable = variable->next)
            variable->position = position_of(parser, parser->lexer.last_end);
        *end = value;
        end = &value->next;
    } while (is_token(parser, TOKEN_COMMA));
    return statement;
}

static struct syntax *parse_for(struct parser *parser)
{
    struct syntax *loop = new_syntax(parser, SYNTAX_FOR);
    next(parser);
    if (is_await(parser)) {
        next(parser);
        loop->flags = FLAG_ALL;
    }
    expect(parser, TOKEN_OPEN);
    loop->scope = open_scope(parser);
    struct syntax *first = NULL;
    bool is_declared = is_declaration(parser);
    parser->has_no_in = true;
    if (is_declared)
        first = parse_declaration(parser);
    else if (!is_token(parser, TOKEN_SEMICOLON))
        first = parse_expression(parser);
    parser->has_no_in = false;
    bool is_of = is_word(parser, "of");
    if (first && (is_of || is_token(parser, TOKEN_IN))) {
        loop->type = is_of ? SYNTAX_FOR_OF : SYNTAX_FOR_IN;
        if (is_declared) {
            loop->operator = first->operator;
            loop->flags |= FLAG_DECLARED;
            first = first->list;
            if (first->next)
                fail(parser);
            if (first->type == SYNTAX_ASSIGN) /* this is allowed in old scripts: var i = 0 in a */
                first = first->a;
        } else {
            make_pattern(parser, first);
        }
        next(parser);
        loop->a = first;
        loop->b = is_of ? parse_assignment(parser) : parse_expression(parser);
    } else {
        loop->a = first;
        if (first && !is_declared) {
            loop->a = new_syntax(parser, SYNTAX_EXPRESSION);
            loop->a->a = first;
        }
        expect(parser, TOKEN_SEMICOLON);
        loop->b = is_token(parser, TOKEN_SEMICOLON) ? NULL : parse_expression(parser);
        expect(parser, TOKEN_SEMICOLON);
        loop->c = is_token(parser, TOKEN_CLOSE) ? NULL : parse_expression(parser);
    }
    expect(parser, TOKEN_CLOSE);
    loop->d = parse_statement(parser);
    close_scope(parser);
    return loop;
}

static struct syntax *parse_block(struct parser *parser)
{
    struct syntax *block = new_syntax(parser, SYNTAX_BLOCK);
    expect(parser, TOKEN_OPEN_CURLY);
    block->scope = open_scope(parser);
    block->list = parse_statements(parser, TOKEN_CLOSE_CURLY);
    close_scope(parser);
    next(parser);
    return block;
}

static struct syntax *parse_try(struct parser *parser)
{
    struct syntax *statement = new_syntax(parser, SYNTAX_TRY);
    next(parser);
    statement->a = parse_block(parser);
    if (skip(parser, TOKEN_CATCH)) {
        statement->scope = open_scope(parser);
        if (skip(parser, TOKEN_OPEN)) {
            struct variable **first = &parser->scope->first;
            statement->b = parse_binding(parser, VARIABLE_LET);
            for (struct variable *variable = *first; variable; variable = variable->next)
                variable->position = position_of(parser, parser->lexer.last_end);
            expect(parser, TOKEN_CLOSE);
        }
        statement->c = parse_block(parser);
        close_scope(parser);
    }
    if (skip(parser, TOKEN_FINALLY))
        statement->d = parse_block(parser);
    if (!statement->c && !statement->d)
        fail(parser);
    return statement;
}

static struct syntax *parse_with(struct parser *parser)
{
    if (parser->function->is_strict)
        lexer_fail(&parser->lexer, "\"with\" is not allowed in strict code");
    struct syntax *statement = new_syntax(parser, SYNTAX_WITH);
    next(parser);
    expect(parser, TOKEN_OPEN);
    statement->a = parse_expression(parser);
    expect(parser, TOKEN_CLOSE);
    statement->scope = open_scope(parser);
    struct js_string *name = js_word_atom(" with"); /* no variable of a script is called so */
    struct variable *object = declare_in(parser, parser->scope, name, VARIABLE_VAR);
    object->is_boxed = true; /* any function inside may need it */
    parser->scope->object = object;
    statement->d = parse_statement(parser);
    close_scope(parser);
    return statement;
}

static struct syntax *parse_switch(struct parser *parser)
{
    struct syntax *statement = new_syntax(parser, SYNTAX_SWITCH), **end = &statement->list;
    next(parser);
    expect(parser, TOKEN_OPEN);
    statement->a = parse_expression(parser);
    expect(parser, TOKEN_CLOSE);
    expect(parser, TOKEN_OPEN_CURLY);
    statement->scope = open_scope(parser);
    parser->scope->is_switch = true;
    while (!is_token(parser, TOKEN_CLOSE_CURLY)) {
        struct syntax *part = new_syntax(parser, SYNTAX_CASE), **last = &part->list;
        if (!skip(parser, TOKEN_DEFAULT)) {
            expect(parser, TOKEN_CASE);
            part->a = parse_expression(parser);
        }
        expect(parser, TOKEN_COLON);
        while (!is_token(parser, TOKEN_CASE) && !is_token(parser, TOKEN_DEFAULT) &&
               !is_token(parser, TOKEN_CLOSE_CURLY)) {
            *last = parse_statement(parser);
            last = &(*last)->next;
        }
        *end = part;
        end = &part->next;
    }
    close_scope(parser);
    next(parser);
    return statement;
}

/* A function that is a statement is there from the start of the block that it is in. In old
 * scripts, it is also there after that block. */
static struct syntax *parse_function_statement(struct parser *parser, const char *start,
                                               bool is_async)
{
    struct syntax *value = parse_function(parser, start, is_async, true);
    struct js_string *name = value->function->name;
    struct scope *scope = parser->scope, *top = parser->function->scope;
    value->flags = FLAG_DECLARED;
    declare_in(parser, scope, name, VARIABLE_VAR);
    value->a = new_name(parser, name);
    if (scope != top && !parser->function->is_strict) {
        const struct scope *other = scope->outer;
        while (other != top && !scope_find(other, name))
            other = other->outer;
        struct variable *variable = scope_find(other, name);
        if (!variable || !is_lexical(variable->kind)) {
            declare_in(parser, top, name, VARIABLE_VAR);
            value->b = new_name(parser, name);
            value->b->scope = top;
        }
    }
    *scope->functions_end = value;
    scope->functions_end = &value->next;
    return new_syntax(parser, SYNTAX_EMPTY);
}

static struct syntax *parse_expression_statement(struct parser *parser)
{
    struct lexer after = parser->lexer;
    struct syntax *statement;
    if (is_token(parser, TOKEN_NAME)) {
        lexer_next(&after);
        if (after.token == TOKEN_COLON) {
            statement = new_syntax(parser, SYNTAX_LABEL);
            statement->string = parser->lexer.string;
            next(parser);
            next(parser);
            statement->a = parse_statement(parser);
            return statement;
        }
        if (is_word(parser, "async") && after.token == TOKEN_FUNCTION && !after.is_after_line) {
            const char *start = parser->lexer.token_start;
            next(parser);
            return parse_function_statement(parser, start, true);
        }
    }
    statement = new_syntax(parser, SYNTAX_EXPRESSION);
    statement->a = parse_expression(parser);
    end_statement(parser);
    return statement;
}

static struct syntax *parse_statement(struct parser *parser)
{
    struct syntax *statement;
    js_check_stack();
    switch (parser->lexer.token) {
    case TOKEN_OPEN_CURLY:
        return parse_block(parser);
    case TOKEN_SEMICOLON:
    case TOKEN_DEBUGGER:
        statement = new_syntax(parser, SYNTAX_EMPTY);
        next(parser);
        return statement;
    case TOKEN_VAR:
    case TOKEN_CONST:
        statement = parse_declaration(parser);
        end_statement(parser);
        return statement;
    case TOKEN_FUNCTION:
        return parse_function_statement(parser, parser->lexer.token_start, false);
    case TOKEN_CLASS: {
        statement = new_syntax(parser, SYNTAX_DECLARE);
        struct syntax *value = new_syntax(parser, SYNTAX_ASSIGN);
        statement->operator = VARIABLE_LET;
        value->operator = TOKEN_ASSIGN;
        value->b = parse_class(parser, true);
        value->a = new_name(parser, value->b->string);
        declare_in(parser, parser->scope, value->b->string, VARIABLE_CLASS)->position =
            value->a->position;
        statement->list = value;
        return statement;
    }
    case TOKEN_IF:
        statement = new_syntax(parser, SYNTAX_IF);
        next(parser);
        expect(parser, TOKEN_OPEN);
        statement->a = parse_expression(parser);
        expect(parser, TOKEN_CLOSE);
        statement->b = parse_statement(parser);
        if (skip(parser, TOKEN_ELSE))
            statement->c = parse_statement(parser);
        return statement;
    case TOKEN_FOR:
        return parse_for(parser);
    case TOKEN_WHILE:
        statement = new_syntax(parser, SYNTAX_WHILE);
        next(parser);
        expect(parser, TOKEN_OPEN);
        statement->a = parse_expression(parser);
        expect(parser, TOKEN_CLOSE);
        statement->d = parse_statement(parser);
        return statement;
    case TOKEN_DO:
        statement = new_syntax(parser, SYNTAX_DO);
        next(parser);
        statement->d = parse_statement(parser);
        expect(parser, TOKEN_WHILE);
        expect(parser, TOKEN_OPEN);
        statement->a = parse_expression(parser);
        expect(parser, TOKEN_CLOSE);
        skip(parser, TOKEN_SEMICOLON);
        return statement;
    case TOKEN_RETURN:
    case TOKEN_THROW: {
        bool is_throw = is_token(parser, TOKEN_THROW);
        statement = new_syntax(parser, is_throw ? SYNTAX_THROW : SYNTAX_RETURN);
        if (!is_throw && parser->function->is_script)
            fail(parser);
        next(parser);
        if (is_throw || (!is_token(parser, TOKEN_SEMICOLON) && !is_token(parser, TOKEN_END) &&
                         !is_token(parser, TOKEN_CLOSE_CURLY) && !parser->lexer.is_after_line))
            statement->a = parse_expression(parser);
        end_statement(parser);
        return statement;
    }
    case TOKEN_BREAK:
    case TOKEN_CONTINUE:
        statement = new_syntax(parser, is_token(parser, TOKEN_BREAK) ? SYNTAX_BREAK
                                                                     : SYNTAX_CONTINUE);
        next(parser);
        if (is_token(parser, TOKEN_NAME) && !parser->lexer.is_after_line)
            statement->string = read_name(parser);
        end_statement(parser);
        return statement;
    case TOKEN_TRY:
        return parse_try(parser);
    case TOKEN_SWITCH:
        return parse_switch(parser);
    case TOKEN_WITH:
        return parse_with(parser);
    case TOKEN_IMPORT: {
        struct lexer after = parser->lexer;
        lexer_next(&after);
        if (after.token == TOKEN_OPEN)
            break;
        lexer_fail(&parser->lexer, "modules are not supported");
    }
    case TOKEN_EXPORT:
        lexer_fail(&parser->lexer, "modules are not supported");
    default:
        break;
    }
    if (is_let(parser)) {
        statement = parse_declaration(parser);
        end_statement(parser);
        return statement;
    }
    return parse_expression_statement(parser);
}

/* --- Everything ------------------------------------------------------------------------------- */

struct function *parse(struct tree *tree, struct js_source *source, int line, bool is_function)
{
    struct parser parser = {
        .lexer = { .start = source->text, .at = source->text, .end = source->text + source->length,
                   .line = line, .last_end = source->text, .token_start = source->text },
        .tree = tree,
        .source = source,
    };
    struct scan scan = { .lexer = parser.lexer, .parser = &parser };
    js_value ignored; /* if it fails somewhere, this also happens below */
    scan.lexer.is_quick = true;
    js_attempt(find_arrows, &scan, &ignored);
    struct function *function = open_function(&parser, NULL);
    function->is_script = true;
    function->has_plain_parameters = true;
    next(&parser);
    if (is_function) { /* the text is just a function, and that is the result */
        function->body = new_syntax(&parser, SYNTAX_RETURN);
        function->body->a = parse_expression(&parser);
        if (!is_token(&parser, TOKEN_END))
            fail(&parser);
    } else {
        read_directives(&parser);
        function->body = parse_statements(&parser, TOKEN_END);
    }
    struct syntax *last = function->body;
    while (last && last->next)
        last = last->next;
    if (last && last->type == SYNTAX_EXPRESSION) /* this is what eval() gives back */
        last->type = SYNTAX_RETURN;
    function->end = (uint32_t)source->length;
    for (struct variable *variable = function->scope->first; variable; variable = variable->next)
        variable->is_global = true;
    resolve_names(tree);
    return function;
}
