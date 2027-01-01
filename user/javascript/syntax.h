#pragma once

#include "engine.h"

/* What lexer.c, parser.c and compiler.c have in common: the parts of a script as a tree. */

enum token {
    TOKEN_END,
    TOKEN_NAME,   /* also a word such as `let` that is only special in some places */
    TOKEN_HIDDEN, /* #name, for members that only the class can use */
    TOKEN_NUMBER,
    TOKEN_STRING,
    TOKEN_TEMPLATE, /* a part of one, up to ${ or the end */
    TOKEN_REGEXP,

    /* Operators. Those that take two values are in the order of the table in parser.c. */
    TOKEN_COALESCE, TOKEN_OR, TOKEN_AND, TOKEN_BIT_OR, TOKEN_BIT_XOR, TOKEN_BIT_AND,
    TOKEN_EQUAL, TOKEN_UNEQUAL, TOKEN_SAME, TOKEN_NOT_SAME,
    TOKEN_LESS, TOKEN_GREATER, TOKEN_LESS_EQUAL, TOKEN_GREATER_EQUAL, TOKEN_INSTANCEOF, TOKEN_IN,
    TOKEN_SHIFT_LEFT, TOKEN_SHIFT_RIGHT, TOKEN_SHIFT_UNSIGNED,
    TOKEN_PLUS, TOKEN_MINUS, TOKEN_TIMES, TOKEN_DIVIDE, TOKEN_MODULO, TOKEN_POWER,

    TOKEN_ASSIGN, /* also with an operator, which is in `operator` then */
    TOKEN_NOT, TOKEN_BIT_NOT, TOKEN_INCREMENT, TOKEN_DECREMENT, TOKEN_QUESTION, TOKEN_OPTIONAL,
    TOKEN_COLON, TOKEN_SEMICOLON, TOKEN_COMMA, TOKEN_DOT, TOKEN_DOTS, TOKEN_ARROW,
    TOKEN_OPEN, TOKEN_CLOSE, TOKEN_OPEN_SQUARE, TOKEN_CLOSE_SQUARE, TOKEN_OPEN_CURLY,
    TOKEN_CLOSE_CURLY,

    /* Words that are always special, in the order of the list in lexer.c. */
    TOKEN_BREAK, TOKEN_CASE, TOKEN_CATCH, TOKEN_CLASS, TOKEN_CONST, TOKEN_CONTINUE, TOKEN_DEBUGGER,
    TOKEN_DEFAULT, TOKEN_DELETE, TOKEN_DO, TOKEN_ELSE, TOKEN_ENUM, TOKEN_EXPORT, TOKEN_EXTENDS,
    TOKEN_FALSE, TOKEN_FINALLY, TOKEN_FOR, TOKEN_FUNCTION, TOKEN_IF, TOKEN_IMPORT, TOKEN_NEW,
    TOKEN_NULL, TOKEN_RETURN, TOKEN_SUPER, TOKEN_SWITCH, TOKEN_THIS, TOKEN_THROW, TOKEN_TRUE,
    TOKEN_TRY, TOKEN_TYPEOF, TOKEN_VAR, TOKEN_VOID, TOKEN_WHILE, TOKEN_WITH,
};

struct lexer {
    const char *start, *at, *end;
    int line;
    bool is_quick; /* only the types of the tokens matter, so no strings are made */

    /* The current token. */
    enum token token;
    enum token operator;
    const char *token_start;
    const char *last_end; /* of the token before */
    int token_line;
    bool is_after_line; /* it is the first one on its line */
    bool is_escaped;    /* a word with \u in it, which is not special then */
    bool is_last;       /* a part of a template after which nothing follows */
    bool is_octal;      /* a number such as 010 */
    double number;
    struct js_string *string; /* also a name. NULL for a part of a template that is not valid. */
    struct js_string *raw;    /* a part of a template as it is written, or the flags of a regexp */
};

void lexer_next(struct lexer *lexer);
/* The current token is / or /=, and that starts a regular expression here. */
void lexer_read_regexp(struct lexer *lexer);
/* The current token is } at the end of a value in a template. Read the next part of its text. */
void lexer_read_template(struct lexer *lexer);
_Noreturn void lexer_fail(const struct lexer *lexer, const char *message);

/* --- The tree -------------------------------------------------------------------------- */

enum syntax_type {
    /* Values. What a, b, c, d and `list` are is said here. */
    SYNTAX_NUMBER,
    SYNTAX_STRING,
    SYNTAX_TEMPLATE,    /* list: strings and values in turn. a: the function before it, or NULL */
    SYNTAX_REGEXP,      /* string, and raw for the flags */
    SYNTAX_NAME,        /* a: the next one in the list of the tree */
    SYNTAX_THIS,
    SYNTAX_SUPER,       /* only in members and calls. a: `this`, b: `new.target` for a call */
    SYNTAX_NEW_TARGET,
    SYNTAX_CONSTANT,    /* `operator` is TOKEN_NULL, TOKEN_TRUE or TOKEN_FALSE */
    SYNTAX_ARRAY,       /* list */
    SYNTAX_HOLE,        /* in an array: nothing */
    SYNTAX_SPREAD,      /* ...a */
    SYNTAX_OBJECT,      /* list of SYNTAX_PROPERTY and SYNTAX_SPREAD */
    SYNTAX_PROPERTY,    /* a: the name, b: the value */
    SYNTAX_FUNCTION,    /* `function` */
    SYNTAX_CLASS,       /* a: the parent or NULL, b: the constructor, c: its name or NULL, list of
                         * SYNTAX_PROPERTY */
    SYNTAX_UNARY,       /* operator a */
    SYNTAX_UPDATE,      /* ++a, or a++ with FLAG_AFTER */
    SYNTAX_BINARY,      /* a operator b */
    SYNTAX_LOGICAL,     /* the same for && || ?? */
    SYNTAX_ASSIGN,      /* a = b, or a operator= b if that is not TOKEN_ASSIGN */
    SYNTAX_DEFAULT,     /* in a pattern: a, or b if that is undefined */
    SYNTAX_CONDITION,   /* a ? b : c */
    SYNTAX_CALL,        /* a(list) */
    SYNTAX_NEW,         /* new a(list) */
    SYNTAX_MEMBER,      /* a.string, or a[b] if there is a b */
    SYNTAX_CHAIN,       /* a, in which there is ?. */
    SYNTAX_SEQUENCE,    /* a, b */
    SYNTAX_YIELD,       /* a or NULL, or yield* with FLAG_ALL */
    SYNTAX_AWAIT,       /* a */

    /* Statements. */
    SYNTAX_EMPTY,
    SYNTAX_EXPRESSION,  /* a */
    SYNTAX_DECLARE,     /* list of SYNTAX_ASSIGN or just targets. `operator` says var or let etc. */
    SYNTAX_BLOCK,       /* list */
    SYNTAX_IF,          /* a: condition, b, c or NULL */
    SYNTAX_FOR,         /* a; b; c, all can be NULL. d: the body */
    SYNTAX_FOR_IN,      /* a: target or declaration, b: the object, d: the body */
    SYNTAX_FOR_OF,      /* the same, with FLAG_ALL for `for await` */
    SYNTAX_WHILE,       /* a, d */
    SYNTAX_DO,          /* a, d */
    SYNTAX_RETURN,      /* a or NULL */
    SYNTAX_BREAK,       /* string or NULL */
    SYNTAX_CONTINUE,
    SYNTAX_THROW,       /* a */
    SYNTAX_TRY,         /* a: block, b: parameter or NULL, c: what follows `catch` or NULL, d: what
                         * follows `finally` or NULL */
    SYNTAX_SWITCH,      /* a, list of SYNTAX_CASE */
    SYNTAX_CASE,        /* a or NULL for default, list */
    SYNTAX_LABEL,       /* string: a */
    SYNTAX_WITH,        /* a, d, scope */
};

#define FLAG_OPTIONAL   0x001 /* a member or call with ?. before it */
#define FLAG_AFTER      0x002
#define FLAG_ALL        0x004
#define FLAG_COMPUTED   0x008 /* a property whose name is calculated */
#define FLAG_GETTER     0x010
#define FLAG_SETTER     0x020
#define FLAG_STATIC     0x040
#define FLAG_FIELD      0x080 /* a property of each object of a class */
#define FLAG_METHOD     0x100
#define FLAG_BRACKETS   0x200 /* it was in brackets, so it is no pattern */
#define FLAG_SHORT      0x400 /* {name} */
#define FLAG_BLOCK      0x800 /* static { ... } */
#define FLAG_DECLARED   0x1000 /* a function or class that is a statement */
#define FLAG_CHECKED    0x2000 /* a name of which it is not clear whether it has a value already */

struct syntax {
    uint8_t type, operator;
    uint16_t flags;
    int line;
    struct syntax *next; /* in the list that it belongs to */
    struct syntax *a, *b, *c, *d;
    struct syntax *list;
    union {
        struct js_string *string; /* an atom if it is a name */
        double number;
        struct function *function;
    };
    union {
        struct js_string *raw;
        struct scope *scope; /* where a name is used, or that of a block */
    };
    uint32_t position; /* of a name */
};

enum variable_kind {
    VARIABLE_VAR,
    VARIABLE_PARAMETER,
    VARIABLE_FUNCTION, /* its own name, for a function that is a value */
    VARIABLE_LET,
    VARIABLE_CONST,
    VARIABLE_CLASS,
};

struct variable {
    struct variable *next;
    struct js_string *name;
    enum variable_kind kind;
    bool is_boxed;      /* other functions use it */
    bool is_checked;    /* it is not clear whether it has a value already where it is used */
    bool is_global;     /* it is at the top of a script */
    int slot;
    uint32_t position;  /* where its declaration ends. It has no value before that. */
    struct scope *scope;
};

/* A part of a script with variables of its own. */
struct scope {
    struct scope *outer;
    struct function *function;
    struct variable *first, **end;
    struct variable **table; /* to find them, if there are many */
    int count, table_size;
    bool is_switch; /* a declaration can be left out here */
    struct variable *object; /* for the body of `with`: what has the object. Otherwise NULL */
    struct syntax *functions; /* that are declared here, with `next` */
    struct syntax **functions_end;
};

struct function {
    struct function *outer;
    struct js_string *name;
    bool is_arrow, is_async, is_generator, is_strict, is_method, is_class, is_derived;
    bool is_script;     /* not a function at all */
    bool is_expression; /* an arrow function whose body is just a value */
    bool has_plain_parameters;
    bool uses_arguments;
    struct syntax *parameters; /* patterns, maybe as SYNTAX_DEFAULT or SYNTAX_SPREAD */
    struct syntax *body;       /* a list, or a value */
    struct scope *scope;       /* of the parameters, and what is declared with var */
    struct variable *self;     /* or NULL */
    uint32_t start, end;
    int line;
    int slot_count;

    /* For compiler.c: the variables of other functions that it uses. */
    struct used_variable {
        struct variable *variable;
        struct js_capture capture;
    } *used;
    int used_count, used_room;
};

/* The memory for the tree, which is freed as a whole. */
struct tree {
    struct tree_chunk *chunks;
    size_t left;
    struct syntax *names;   /* all names that are used as a variable */
};

void *tree_get(struct tree *tree, size_t size);
void tree_free(struct tree *tree);

struct function *parse(struct tree *tree, struct js_source *source, int line, bool is_function);

struct variable *scope_find(const struct scope *scope, const struct js_string *name);
