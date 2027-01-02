#include <math.h>

#include "rules.h"

/* Reading style sheets. What is not valid or not known is skipped, as it can be from the future. */

#define MAX_NESTING 16

/* --- Tokens ---------------------------------------------------------------- */

static bool is_name_start(char c)
{
    return is_letter(c) || c == '_' || (uint8_t)c >= 0x80;
}

static bool is_name_part(char c)
{
    return is_name_start(c) || is_digit(c) || c == '-';
}

static char peek(const struct scanner *scanner, size_t distance)
{
    return (size_t)(scanner->end - scanner->at) > distance ? scanner->at[distance] : '\0';
}

static bool is_escape(const struct scanner *scanner, size_t distance)
{
    return peek(scanner, distance) == '\\' && peek(scanner, distance + 1) != '\n' &&
           (size_t)(scanner->end - scanner->at) > distance + 1;
}

static bool starts_name(const struct scanner *scanner)
{
    char c = peek(scanner, 0);
    if (c == '-')
        return is_name_start(peek(scanner, 1)) || peek(scanner, 1) == '-' ||
               is_escape(scanner, 1);
    return is_name_start(c) || is_escape(scanner, 0);
}

static bool starts_number(const struct scanner *scanner)
{
    size_t i = peek(scanner, 0) == '+' || peek(scanner, 0) == '-';
    return is_digit(peek(scanner, i)) ||
           (peek(scanner, i) == '.' && is_digit(peek(scanner, i + 1)));
}

/* Replace what follows a backslash: either the number of a character, or that character. */
static struct text unescape(struct arena *arena, struct text text)
{
    size_t plain = 0;
    while (plain < text.length && text.start[plain] != '\\')
        plain++;
    if (plain == text.length || !arena)
        return text;
    char *result = arena_copy(arena, text.start, text.length);
    size_t used = plain;
    for (size_t i = plain; i < text.length;) {
        if (text.start[i] != '\\') {
            result[used++] = text.start[i++];
            continue;
        }
        uint32_t code = 0;
        size_t digits = 0;
        for (i++; i < text.length && digits < 6 && hex_value(text.start[i]) >= 0; digits++)
            code = code << 4 | (uint32_t)hex_value(text.start[i++]);
        if (digits > 0) {
            if (i < text.length && is_blank(text.start[i]))
                i++;
            if (code == 0 || code > 0x10FFFF || (code >= 0xD800 && code < 0xE000))
                code = 0xFFFD;
            char character[4];
            size_t length = utf8_put(character, code);
            if (length > digits + 1) /* there is only room for as much as there was */
                length = 0;
            memcpy(result + used, character, length);
            used += length;
        } else if (i < text.length && text.start[i] == '\n') {
            i++;
        } else if (i < text.length) {
            result[used++] = text.start[i++];
        }
    }
    return (struct text){ result, used };
}

/* After the number of a character, there can be a space that only ends it. */
static void skip_escape(struct scanner *scanner)
{
    size_t digits = 0;
    scanner->at++;
    while (digits < 6 && hex_value(peek(scanner, 0)) >= 0)
        scanner->at++, digits++;
    if (digits == 0 || is_blank(peek(scanner, 0)))
        scanner->at++;
}

static struct text read_name(struct scanner *scanner)
{
    struct text name = { scanner->at, 0 };
    while (scanner->at < scanner->end) {
        if (is_escape(scanner, 0))
            skip_escape(scanner);
        else if (is_name_part(*scanner->at))
            scanner->at++;
        else
            break;
    }
    name.length = (size_t)(scanner->at - name.start);
    return unescape(scanner->arena, name);
}

static struct text read_string(struct scanner *scanner)
{
    char quote = *scanner->at++;
    struct text string = { scanner->at, 0 };
    while (scanner->at < scanner->end && *scanner->at != quote && *scanner->at != '\n')
        scanner->at += *scanner->at == '\\' && scanner->end - scanner->at > 1 ? 2 : 1;
    string.length = (size_t)(scanner->at - string.start);
    if (scanner->at < scanner->end)
        scanner->at++;
    return unescape(scanner->arena, string);
}

/* What is in url(). */
static struct text read_url(struct scanner *scanner)
{
    while (is_blank(peek(scanner, 0)))
        scanner->at++;
    struct text url = { scanner->at, 0 };
    if (peek(scanner, 0) == '"' || peek(scanner, 0) == '\'') {
        url = read_string(scanner);
        while (scanner->at < scanner->end && *scanner->at != ')')
            scanner->at++;
    } else {
        while (scanner->at < scanner->end && *scanner->at != ')')
            scanner->at++;
        url.length = (size_t)(scanner->at - url.start);
        url = unescape(scanner->arena, text_trim(url));
    }
    if (scanner->at < scanner->end)
        scanner->at++;
    return url;
}

static void read_number(struct scanner *scanner, struct token *token)
{
    const int64_t most = 1000000;
    bool is_negative = *scanner->at == '-';
    if (*scanner->at == '-' || *scanner->at == '+')
        scanner->at++;
    int64_t whole = 0, part = 0, divisor = 1;
    token->is_integer = true;
    for (; is_digit(peek(scanner, 0)); scanner->at++)
        whole = whole < most ? whole * 10 + *scanner->at - '0' : most;
    if (peek(scanner, 0) == '.' && is_digit(peek(scanner, 1))) {
        token->is_integer = false;
        for (scanner->at++; is_digit(peek(scanner, 0)); scanner->at++) {
            if (divisor >= 1000000000)
                continue;
            part = part * 10 + *scanner->at - '0';
            divisor *= 10;
        }
    }
    int64_t number = whole * FIXED_ONE + (part * FIXED_ONE + divisor / 2) / divisor;
    double decimal = (double)whole + (double)part / (double)divisor;
    size_t sign = peek(scanner, 1) == '-' || peek(scanner, 1) == '+';
    if (to_lower(peek(scanner, 0)) == 'e' && is_digit(peek(scanner, 1 + sign))) {
        bool is_small = peek(scanner, 1) == '-';
        int exponent = 0;
        for (scanner->at += 1 + sign; is_digit(peek(scanner, 0)); scanner->at++)
            exponent = exponent < 100 ? exponent * 10 + *scanner->at - '0' : exponent;
        if (decimal != 0)
            decimal *= pow(10, is_small ? -exponent : exponent);
        for (; exponent > 0 && number > 0 && number < most * FIXED_ONE; exponent--)
            number = is_small ? number / 10 : number * 10;
    }
    if (number > most * FIXED_ONE)
        number = most * FIXED_ONE;
    token->number = (fixed)(is_negative ? -number : number);
    decimal = fmin(decimal, most);
    token->decimal = is_negative ? -decimal : decimal;
    if (peek(scanner, 0) == '%') {
        scanner->at++;
        token->type = TOKEN_PERCENT;
    } else if (starts_name(scanner)) {
        token->type = TOKEN_DIMENSION;
        token->text = read_name(scanner);
    } else {
        token->type = TOKEN_NUMBER;
    }
}

static bool skip_comment(struct scanner *scanner)
{
    if (peek(scanner, 0) == '/' && peek(scanner, 1) == '*') {
        scanner->at += 2;
        while (scanner->at < scanner->end && !(*scanner->at == '*' && peek(scanner, 1) == '/'))
            scanner->at++;
        scanner->at += scanner->end - scanner->at >= 2 ? 2 : scanner->end - scanner->at;
        return true;
    }
    /* These are from the time when some browsers did not know <style>. */
    if (peek(scanner, 0) == '<' && peek(scanner, 1) == '!' && peek(scanner, 2) == '-' &&
        peek(scanner, 3) == '-') {
        scanner->at += 4;
        return true;
    }
    if (peek(scanner, 0) == '-' && peek(scanner, 1) == '-' && peek(scanner, 2) == '>') {
        scanner->at += 3;
        return true;
    }
    return false;
}

struct token css_next(struct scanner *scanner)
{
    while (skip_comment(scanner))
        ;
    struct token token = { .type = TOKEN_END, .start = scanner->at };
    if (scanner->at >= scanner->end)
        return token;
    char c = *scanner->at;
    if (is_blank(c)) {
        while (is_blank(peek(scanner, 0)))
            scanner->at++;
        token.type = TOKEN_SPACE;
    } else if (c == '"' || c == '\'') {
        token.type = TOKEN_STRING;
        token.text = read_string(scanner);
    } else if (starts_number(scanner)) {
        read_number(scanner, &token);
    } else if (starts_name(scanner)) {
        token.type = TOKEN_NAME;
        token.text = read_name(scanner);
        if (peek(scanner, 0) == '(') {
            scanner->at++;
            token.type = TOKEN_FUNCTION;
            if (text_is(token.text, "url")) {
                token.type = TOKEN_URL;
                token.text = read_url(scanner);
            }
        }
    } else if (c == '#' && (is_name_part(peek(scanner, 1)) || is_escape(scanner, 1))) {
        scanner->at++;
        token.type = TOKEN_HASH;
        token.text = read_name(scanner);
    } else if (c == '@') {
        scanner->at++;
        token.type = TOKEN_AT;
        token.text = read_name(scanner);
    } else {
        scanner->at++;
        token.type = TOKEN_OTHER;
        token.c = c;
    }
    return token;
}

static bool opens_block(const struct token *token)
{
    return token->type == TOKEN_FUNCTION ||
           (token->type == TOKEN_OTHER &&
            (token->c == '(' || token->c == '[' || token->c == '{'));
}

static bool closes_block(const struct token *token)
{
    return token->type == TOKEN_OTHER &&
           (token->c == ')' || token->c == ']' || token->c == '}');
}

struct text css_skip_block(struct scanner *scanner)
{
    struct text inside = { scanner->at, 0 };
    for (int depth = 1;;) {
        struct token token = css_next(scanner);
        if (opens_block(&token))
            depth++;
        else if (closes_block(&token))
            depth--;
        if (token.type == TOKEN_END || depth == 0) {
            inside.length = (size_t)(token.start - inside.start);
            return inside;
        }
    }
}

/* Read up to one of these characters that is not in a block, or the end. That stays there, and is
 * given back in `end`, which is '\0' for the end. */
static struct text read_until(struct scanner *scanner, const char *ends, char *end)
{
    struct text text = { scanner->at, 0 };
    for (;;) {
        struct token token = css_next(scanner);
        *end = '\0';
        for (const char *c = ends; *c && token.type == TOKEN_OTHER; c++) {
            if (token.c == *c)
                *end = *c;
        }
        if (*end || token.type == TOKEN_END) {
            scanner->at = token.start;
            text.length = (size_t)(token.start - text.start);
            return text;
        }
        if (opens_block(&token))
            css_skip_block(scanner);
    }
}

/* --- Selectors -------------------------------------------------------------- */

struct layers {
    struct cascade_layer *roots;
    struct layer_reference **end;
};

struct parser {
    struct page *page;
    struct arena *arena;
    const char *base; /* what addresses are relative to */
    const struct sheet *next_import;
    struct cascade_layer *layer;
    struct layers *layers;
    bool is_default;
    int depth;
};

#define SPECIFICITY_ID    (1 << 20)
#define SPECIFICITY_CLASS (1 << 10)
#define SPECIFICITY_TAG   1

static struct selector *parse_selectors(struct parser *parser, struct text text,
                                        const struct selector *outer, bool is_forgiving);

/* The words for positions, and formulas such as "2n + 1". */
static bool parse_position(struct text text, struct test *test)
{
    char formula[32];
    size_t length = 0;
    text = text_trim(text);
    if (text_is(text, "odd")) {
        test->step = 2, test->offset = 1;
        return true;
    }
    if (text_is(text, "even")) {
        test->step = 2;
        return true;
    }
    for (size_t i = 0; i < text.length; i++) {
        if (is_blank(text.start[i]))
            continue;
        if (length + 1 == sizeof(formula))
            return false;
        formula[length++] = to_lower(text.start[i]);
    }
    formula[length] = '\0';
    char *n = formula;
    while (*n && *n != 'n')
        n++;
    for (const char *c = formula; *c; c++) {
        if (!is_digit(*c) && *c != '+' && *c != '-' && c != n)
            return false;
    }
    if (length == 0)
        return false;
    if (!*n) {
        test->offset = parse_int(formula, 0);
        return true;
    }
    *n = '\0';
    test->step = strcmp(formula, "-") == 0 ? -1
               : !formula[0] || strcmp(formula, "+") == 0 ? 1 : parse_int(formula, 0);
    test->offset = parse_int(n + 1, 0);
    return true;
}

static bool parse_attribute_test(struct parser *parser, struct text text, struct test *test)
{
    struct scanner scanner = { text.start, text.start + text.length, parser->arena };
    struct token token;
    char name[128];
    do {
        token = css_next(&scanner);
    } while (token.type == TOKEN_SPACE);
    if (token.type != TOKEN_NAME || token.text.length >= sizeof(name))
        return false;
    for (size_t i = 0; i < token.text.length; i++)
        name[i] = to_lower(token.text.start[i]);
    test->name = page_atom(parser->page, (struct text){ name, token.text.length });
    test->type = TEST_ATTRIBUTE;
    do {
        token = css_next(&scanner);
    } while (token.type == TOKEN_SPACE);
    if (token.type == TOKEN_END)
        return true;
    if (token.type != TOKEN_OTHER)
        return false;
    switch (token.c) {
    case '=': test->type = TEST_IS; break;
    case '~': test->type = TEST_WORD; break;
    case '|': test->type = TEST_DASH; break;
    case '^': test->type = TEST_START; break;
    case '$': test->type = TEST_END; break;
    case '*': test->type = TEST_CONTAINS; break;
    default: return false;
    }
    if (test->type != TEST_IS) {
        token = css_next(&scanner);
        if (token.type != TOKEN_OTHER || token.c != '=')
            return false;
    }
    do {
        token = css_next(&scanner);
    } while (token.type == TOKEN_SPACE);
    if (token.type != TOKEN_NAME && token.type != TOKEN_STRING)
        return false;
    test->value = token.text;
    do {
        token = css_next(&scanner);
    } while (token.type == TOKEN_SPACE);
    test->ignores_case = (token.type == TOKEN_NAME && text_is(token.text, "i")) ||
                         strcmp(test->name->text, "type") == 0;
    return true;
}

static int highest_specificity(const struct selector *list)
{
    int highest = 0;
    for (; list; list = list->next) {
        if (list->specificity > highest)
            highest = list->specificity;
    }
    return highest;
}

/* What follows a colon. `inside` is what is in its brackets, if it has them. */
static bool parse_pseudo_class(struct parser *parser, struct text name, bool has_brackets,
                               struct text inside, const struct selector *outer,
                               struct test *test, int *specificity)
{
    static const struct {
        const char *name;
        enum test_type type;
        int step, offset;
    } simple[] = {
        { "first-child", TEST_NTH, 0, 1 }, { "last-child", TEST_NTH_LAST, 0, 1 },
        { "first-of-type", TEST_NTH_TYPE, 0, 1 }, { "last-of-type", TEST_NTH_LAST_TYPE, 0, 1 },
        { "root", TEST_ROOT, 0, 0 }, { "scope", TEST_SCOPE, 0, 0 }, { "empty", TEST_EMPTY, 0, 0 },
        { "link", TEST_LINK, 0, 0 }, { "any-link", TEST_LINK, 0, 0 },
        { "-text-only", TEST_TEXT_ONLY, 0, 0 }, /* only for the sheet in defaults.c */
        { "checked", TEST_CHECKED, 0, 0 }, { "disabled", TEST_DISABLED, 0, 0 },
        { "enabled", TEST_ENABLED, 0, 0 }, { "defined", TEST_ALWAYS, 0, 0 },
        { "hover", TEST_NEVER, 0, 0 }, { "focus", TEST_NEVER, 0, 0 },
        { "active", TEST_NEVER, 0, 0 }, { "visited", TEST_NEVER, 0, 0 },
        { "focus-within", TEST_NEVER, 0, 0 }, { "focus-visible", TEST_NEVER, 0, 0 },
        { "target", TEST_NEVER, 0, 0 }, { "target-within", TEST_NEVER, 0, 0 },
        { "indeterminate", TEST_NEVER, 0, 0 }, { "default", TEST_NEVER, 0, 0 },
        { "required", TEST_NEVER, 0, 0 }, { "optional", TEST_NEVER, 0, 0 },
        { "valid", TEST_NEVER, 0, 0 }, { "invalid", TEST_NEVER, 0, 0 },
        { "read-only", TEST_NEVER, 0, 0 }, { "read-write", TEST_NEVER, 0, 0 },
        { "placeholder-shown", TEST_NEVER, 0, 0 }, { "autofill", TEST_NEVER, 0, 0 },
        { "fullscreen", TEST_NEVER, 0, 0 }, { "modal", TEST_NEVER, 0, 0 },
        { "popover-open", TEST_NEVER, 0, 0 }, { "open", TEST_NEVER, 0, 0 },
        { "in-range", TEST_NEVER, 0, 0 }, { "out-of-range", TEST_NEVER, 0, 0 },
    };
    static const struct {
        const char *name;
        enum test_type type;
    } positions[] = {
        { "nth-child", TEST_NTH }, { "nth-last-child", TEST_NTH_LAST },
        { "nth-of-type", TEST_NTH_TYPE }, { "nth-last-of-type", TEST_NTH_LAST_TYPE },
    };
    *specificity = SPECIFICITY_CLASS;
    for (size_t i = 0; i < sizeof(simple) / sizeof(simple[0]) && !has_brackets; i++) {
        if (!text_is(name, simple[i].name))
            continue;
        test->type = simple[i].type;
        test->step = simple[i].step;
        test->offset = simple[i].offset;
        return true;
    }
    for (size_t i = 0; i < sizeof(positions) / sizeof(positions[0]) && has_brackets; i++) {
        if (!text_is(name, positions[i].name))
            continue;
        test->type = positions[i].type;
        return parse_position(inside, test);
    }
    if (!has_brackets || parser->depth >= MAX_NESTING)
        return false;
    bool is_not = text_is(name, "not"), is_where = text_is(name, "where");
    if (is_not || is_where || text_is(name, "is") || text_is(name, "matches") ||
        text_is(name, "-webkit-any") || text_is(name, "-moz-any")) {
        parser->depth++;
        test->type = is_not ? TEST_NOT : TEST_ANY;
        test->list = parse_selectors(parser, inside, outer, !is_not);
        parser->depth--;
        *specificity = is_where ? 0 : highest_specificity(test->list);
        return test->list || !is_not;
    }
    if (text_is(name, "lang") || text_is(name, "dir")) {
        test->type = text_is(text_trim(inside), "ltr") ? TEST_ALWAYS : TEST_NEVER;
        return true;
    }
    return false;
}

/* Read one selector without commas. Returns NULL if it is not valid. `outer` is for "&". */
static struct selector *parse_selector(struct parser *parser, struct text text,
                                       const struct selector *outer)
{
    struct selector *selector = arena_get(parser->arena, sizeof(*selector));
    struct compound *compound = arena_get(parser->arena, sizeof(*compound));
    struct scanner scanner = { text.start, text.start + text.length, parser->arena };
    enum relation relation = RELATION_NONE; /* after the last compound */
    enum relation leading = RELATION_IN;    /* at the start, as in "> b" within another rule */
    bool has_tests = false, has_outer = false;
    struct compound *first = compound;
    for (;;) {
        struct token token = css_next(&scanner);
        if (token.type == TOKEN_END)
            break;
        if (token.type == TOKEN_SPACE) {
            if (has_tests && relation == RELATION_NONE)
                relation = RELATION_IN;
            continue;
        }
        if (token.type == TOKEN_OTHER && (token.c == '>' || token.c == '+' || token.c == '~')) {
            if (relation > RELATION_IN)
                return NULL;
            relation = token.c == '>' ? RELATION_CHILD
                     : token.c == '+' ? RELATION_NEXT : RELATION_AFTER;
            if (!has_tests) {
                if (!outer)
                    return NULL;
                leading = relation;
                relation = RELATION_NONE;
            }
            continue;
        }
        if (selector->pseudo != PSEUDO_NONE && token.type != TOKEN_OTHER)
            return NULL; /* nothing can follow that */
        if (relation != RELATION_NONE) { /* here starts a new compound */
            struct compound *next = arena_get(parser->arena, sizeof(*next));
            next->relation = relation;
            next->left = compound;
            compound = next;
            relation = RELATION_NONE;
        }
        has_tests = true;

        struct test *test = arena_get(parser->arena, sizeof(*test));
        int specificity = SPECIFICITY_CLASS;
        if (token.type == TOKEN_NAME) {
            char name[128];
            size_t length = token.text.length < sizeof(name) ? token.text.length : sizeof(name);
            for (size_t i = 0; i < length; i++)
                name[i] = to_lower(token.text.start[i]);
            test->type = TEST_TAG;
            test->name = page_atom(parser->page, (struct text){ name, length });
            specificity = SPECIFICITY_TAG;
        } else if (token.type == TOKEN_HASH) {
            test->type = TEST_ID;
            test->name = page_atom(parser->page, token.text);
            specificity = SPECIFICITY_ID;
        } else if (token.type != TOKEN_OTHER) {
            return NULL;
        } else if (token.c == '*') {
            test->type = TEST_ALWAYS;
            specificity = 0;
        } else if (token.c == '&' && outer) {
            test->type = TEST_ANY;
            test->list = outer;
            has_outer = true;
            specificity = highest_specificity(outer);
        } else if (token.c == '.') {
            token = css_next(&scanner);
            if (token.type != TOKEN_NAME)
                return NULL;
            test->type = TEST_CLASS;
            test->name = page_atom(parser->page, token.text);
        } else if (token.c == '[') {
            if (!parse_attribute_test(parser, css_skip_block(&scanner), test))
                return NULL;
        } else if (token.c == ':') {
            token = css_next(&scanner);
            bool is_element = token.type == TOKEN_OTHER && token.c == ':';
            if (is_element)
                token = css_next(&scanner);
            bool has_brackets = token.type == TOKEN_FUNCTION;
            if (token.type != TOKEN_NAME && !has_brackets)
                return NULL;
            struct text name = token.text;
            struct text inside = has_brackets ? css_skip_block(&scanner) : (struct text){ 0 };
            if (is_element || text_is(name, "before") || text_is(name, "after") ||
                text_is(name, "first-line") || text_is(name, "first-letter")) {
                selector->pseudo = text_is(name, "before") ? PSEUDO_BEFORE
                                 : text_is(name, "after") ? PSEUDO_AFTER : PSEUDO_OTHER;
                test->type = TEST_ALWAYS;
                specificity = SPECIFICITY_TAG;
            } else if (text_is(name, "only-child") || text_is(name, "only-of-type")) {
                /* This is the first one, and also the last one. */
                bool is_child = text_is(name, "only-child");
                test->type = is_child ? TEST_NTH : TEST_NTH_TYPE;
                test->offset = 1;
                test->next = (struct test *)compound->tests;
                compound->tests = test;
                test = arena_get(parser->arena, sizeof(*test));
                test->type = is_child ? TEST_NTH_LAST : TEST_NTH_LAST_TYPE;
                test->offset = 1;
            } else if (!parse_pseudo_class(parser, name, has_brackets, inside, outer, test,
                                           &specificity)) {
                return NULL;
            }
        } else {
            return NULL;
        }
        test->next = (struct test *)compound->tests;
        compound->tests = test;
        selector->specificity += specificity;
    }
    if (!has_tests || relation > RELATION_IN)
        return NULL;
    if (outer && !has_outer) { /* it is within the outer one */
        struct compound *around = arena_get(parser->arena, sizeof(*around));
        struct test *test = arena_get(parser->arena, sizeof(*test));
        test->type = TEST_ANY;
        test->list = outer;
        around->tests = test;
        first->relation = leading;
        first->left = around;
        selector->specificity += highest_specificity(outer);
    }
    selector->last = compound;
    return selector;
}

/* Read a list of selectors. If one is not valid, none is, unless `is_forgiving`. */
static struct selector *parse_selectors(struct parser *parser, struct text text,
                                        const struct selector *outer, bool is_forgiving)
{
    struct selector *first = NULL, **last = &first;
    struct scanner scanner = { text.start, text.start + text.length, parser->arena };
    char end;
    do {
        struct text part = text_trim(read_until(&scanner, ",", &end));
        scanner.at += end == ',';
        *last = parse_selector(parser, part, outer);
        if (*last)
            last = &(*last)->next;
        else if (!is_forgiving)
            return NULL;
    } while (end);
    return first;
}

/* --- Declarations ----------------------------------------------------------- */

/* Read "name: value", maybe with "!important" at the end. */
static void parse_declaration(struct page *page, struct declarations *list, struct text text)
{
    struct scanner scanner = { text.start, text.start + text.length, list->arena };
    struct token name;
    do {
        name = css_next(&scanner);
    } while (name.type == TOKEN_SPACE);
    if (name.type != TOKEN_NAME)
        return;
    char end;
    if (text_trim(read_until(&scanner, ":", &end)).length > 0 || !end)
        return;
    scanner.at++;
    struct text value = { scanner.at, (size_t)(scanner.end - scanner.at) };
    value = text_trim(value);
    list->is_important = false;
    static const char word[] = "important";
    if (value.length > strlen(word)) {
        size_t rest = value.length - strlen(word);
        while (rest > 0 && is_blank(value.start[rest - 1]))
            rest--;
        if (rest > 0 && value.start[rest - 1] == '!' &&
            text_is((struct text){ value.start + value.length - strlen(word), strlen(word) },
                    word)) {
            list->is_important = true;
            value.length = rest - 1;
            value = text_trim(value);
        }
    }
    if (name.text.length > 2 && name.text.start[0] == '-' && name.text.start[1] == '-') {
        struct declaration *declaration = arena_get(list->arena, sizeof(*declaration));
        declaration->property = -1;
        declaration->custom = page_atom(page, name.text);
        declaration->is_important = list->is_important;
        declaration->value = (struct value){ .kind = VALUE_TEXT, .text = value };
        *list->end = declaration;
        list->end = &declaration->next;
        return;
    }
    int property = property_find(name.text);
    if (property < 0 || value.length == 0)
        return;
    struct declaration **before = list->end;
    if (!value_parse(list, property, value)) {
        *before = NULL; /* also what has been read of it until something was wrong */
        list->end = before;
    }
}

struct declaration *css_declarations(struct page *page, struct arena *arena, struct text text,
                                     const char *base)
{
    struct declarations list = { .arena = arena, .base = base, .end = &list.first };
    struct scanner scanner = { text.start, text.start + text.length, arena };
    char end;
    do {
        parse_declaration(page, &list, read_until(&scanner, ";", &end));
        scanner.at += end == ';';
    } while (end);
    return list.first;
}

/* --- Rules ------------------------------------------------------------------ */

/* Put a rule into the lists where it is found by the last part of each selector. */
static void add_rule(struct parser *parser, const struct selector *selectors,
                     const struct declaration *declarations, const struct media *media)
{
    if (!declarations)
        return;
    struct page *page = parser->page;
    struct rule *rule = arena_get(parser->arena, sizeof(*rule));
    *rule = (struct rule){ .declarations = declarations, .media = media, .layer = parser->layer,
                           .is_default = parser->is_default };
    for (const struct declaration *d = declarations; d; d = d->next)
        rule->has_important |= d->is_important;
    page->rule_count++;
    for (const struct selector *selector = selectors; selector; selector = selector->next) {
        if (selector->pseudo == PSEUDO_OTHER)
            continue;
        const struct test *best = NULL;
        for (const struct test *test = selector->last->tests; test; test = test->next) {
            if (test->type <= TEST_ID && (!best || test->type > best->type))
                best = test;
        }
        struct atom *name = best ? (struct atom *)best->name : NULL;
        struct entry **list = !best ? &page->other_rules
                            : best->type == TEST_ID ? &name->id_rules
                            : best->type == TEST_CLASS ? &name->class_rules : &name->tag_rules;
        struct entry *entry = arena_get(parser->arena, sizeof(*entry));
        *entry = (struct entry){ *list, selector, rule, page->rule_count };
        *list = entry;
    }
}

static const struct media *add_media(struct parser *parser, const struct media *outer,
                                     struct text condition)
{
    condition = text_trim(condition);
    if (condition.length == 0)
        return outer;
    struct media *media = arena_get(parser->arena, sizeof(*media));
    *media = (struct media){ .outer = outer, .condition = condition };
    struct media **end = &parser->page->media;
    while (*end)
        end = &(*end)->next;
    *end = media;
    return media;
}

/* Whether we know a declaration, or what else is in the brackets of @supports. */
static bool is_supported(struct parser *parser, struct text text, int depth)
{
    struct scanner scanner = { text.start, text.start + text.length, parser->arena };
    bool result = true, is_negated = false, is_first = true, is_or = false;
    if (depth >= MAX_NESTING)
        return false;
    for (;;) {
        struct token token = css_next(&scanner);
        if (token.type == TOKEN_END)
            return !is_first && result;
        if (token.type == TOKEN_SPACE)
            continue;
        if (token.type == TOKEN_NAME && text_is(token.text, "not")) {
            is_negated = true;
        } else if (token.type == TOKEN_NAME && text_is(token.text, "or")) {
            is_or = true;
        } else if (token.type == TOKEN_NAME && text_is(token.text, "and")) {
            is_or = false;
        } else if (opens_block(&token)) {
            bool is_function = token.type == TOKEN_FUNCTION;
            struct text inside = text_trim(css_skip_block(&scanner));
            bool next = false;
            if (!is_function && inside.length > 0 &&
                (inside.start[0] == '(' || text_is((struct text){ inside.start, inside.length < 4
                                                                  ? inside.length : 4 }, "not ")))
                next = is_supported(parser, inside, depth + 1);
            else if (!is_function)
                next = css_declarations(parser->page, parser->arena, inside, NULL);
            next = next != is_negated;
            result = is_first ? next : is_or ? result || next : result && next;
            is_first = is_negated = false;
        } else {
            return false;
        }
    }
}

static struct token next_non_space(struct scanner *scanner)
{
    struct token token;
    do {
        token = css_next(scanner);
    } while (token.type == TOKEN_SPACE);
    return token;
}

/* A dot names a sublayer. Keep token boundaries so escaped dots stay part of the name. */
static int layer_names(struct scanner *scanner, struct text names[MAX_NESTING], bool *has_more)
{
    int count = 0;
    struct token token = next_non_space(scanner);
    while (token.type == TOKEN_NAME && count < MAX_NESTING) {
        if (text_is(token.text, "initial") || text_is(token.text, "inherit") ||
            text_is(token.text, "unset") || text_is(token.text, "revert") ||
            text_is(token.text, "revert-layer"))
            return 0;
        names[count++] = token.text;
        token = css_next(scanner);
        if (token.type == TOKEN_OTHER && token.c == '.') {
            token = css_next(scanner);
            continue;
        }
        if (token.type == TOKEN_SPACE)
            token = next_non_space(scanner);
        *has_more = token.type == TOKEN_OTHER && token.c == ',';
        return *has_more || token.type == TOKEN_END ? count : 0;
    }
    return 0;
}

static struct cascade_layer *add_layer(struct parser *parser, struct cascade_layer *parent,
                                       const struct atom *name, const struct media *media)
{
    struct cascade_layer **list = parent ? &parent->children : &parser->layers->roots;
    while (*list && (!name || (*list)->name != name))
        list = &(*list)->next;
    if (!*list) {
        *list = arena_get(parser->arena, sizeof(**list));
        (*list)->name = name;
        (*list)->parent = parent;
    }
    struct layer_reference *reference = arena_get(parser->arena, sizeof(*reference));
    *reference = (struct layer_reference){ .layer = *list, .media = media };
    *parser->layers->end = reference;
    parser->layers->end = &reference->next;
    return *list;
}

static struct cascade_layer *layer_path(struct parser *parser, const struct text names[], int count,
                                        const struct media *media)
{
    struct cascade_layer *layer = parser->layer;
    for (int i = 0; i < count; i++)
        layer = add_layer(parser, layer, page_atom(parser->page, names[i]), media);
    return layer;
}

static void layer_statement(struct parser *parser, struct text text, const struct media *media)
{
    struct scanner start = { text.start, text.start + text.length, parser->arena }, scanner = start;
    struct text names[MAX_NESTING];
    bool has_more;
    /* Validate the whole statement before registering any of its layers. */
    do {
        if (!layer_names(&scanner, names, &has_more))
            return;
    } while (has_more);
    scanner = start;
    do {
        int count = layer_names(&scanner, names, &has_more);
        layer_path(parser, names, count, media);
    } while (has_more);
}

static void parse_sheet(struct parser *parser, const struct sheet *sheet, const struct media *media);
static void parse_rules(struct parser *parser, struct text text, const struct selector *outer,
                        const struct media *media);

struct import_rule {
    struct text names[MAX_NESTING];
    struct text address, media;
    int count;
    bool is_layered;
};

static bool read_import(struct parser *parser, struct text text, struct import_rule *rule)
{
    struct scanner scanner = { text.start, text.start + text.length, parser->arena };
    struct token token = next_non_space(&scanner);
    if (token.type != TOKEN_URL && token.type != TOKEN_STRING)
        return false;
    rule->address = token.text;
    const char *start = scanner.at;
    token = next_non_space(&scanner);
    rule->is_layered = (token.type == TOKEN_NAME || token.type == TOKEN_FUNCTION) &&
                       text_is(token.text, "layer");
    if (rule->is_layered) {
        if (token.type == TOKEN_FUNCTION) {
            struct text name = css_skip_block(&scanner);
            struct scanner inside = { name.start, name.start + name.length, parser->arena };
            bool has_more;
            rule->count = layer_names(&inside, rule->names, &has_more);
            if (rule->count == 0 || has_more)
                return false;
        }
        start = scanner.at;
        token = next_non_space(&scanner);
    }
    if (token.type == TOKEN_FUNCTION && text_is(token.text, "supports")) {
        struct text condition = css_skip_block(&scanner);
        if (!is_supported(parser, condition, 0) &&
            !css_declarations(parser->page, parser->arena, condition, parser->base))
            return false;
        start = scanner.at;
    }
    rule->media = text_trim((struct text){ start, (size_t)(scanner.end - start) });
    return true;
}

/* A rule that starts with an @. The scanner is after its name. */
static void parse_at_rule(struct parser *parser, struct scanner *scanner, struct token at,
                          const struct selector *outer, const struct media *media)
{
    char end;
    struct text condition = read_until(scanner, "{;", &end);
    scanner->at += end != '\0';
    if (end != '{') {
        if (text_is(at.text, "layer"))
            layer_statement(parser, condition, media);
        else if (parser->depth == 1 && text_is(at.text, "import")) {
            const struct sheet *sheet = parser->next_import;
            if (sheet && sheet->import_at == at.start) {
                parser->next_import = sheet->next_import;
                parse_sheet(parser, sheet, media);
            }
        }
        return;
    }
    struct text inside = css_skip_block(scanner);
    struct parser nested = *parser;
    if (text_is(at.text, "layer")) {
        struct scanner name = { condition.start, condition.start + condition.length, parser->arena };
        struct text names[MAX_NESTING];
        bool has_more;
        struct scanner first = name;
        if (next_non_space(&first).type == TOKEN_END) {
            nested.layer = add_layer(parser, parser->layer, NULL, media);
        } else {
            int count = layer_names(&name, names, &has_more);
            if (count == 0 || has_more)
                return;
            nested.layer = layer_path(parser, names, count, media);
        }
    } else if (text_is(at.text, "media"))
        media = add_media(parser, media, condition);
    else if (text_is(at.text, "supports") && !is_supported(parser, condition, 0))
        return;
    else if (!text_is(at.text, "supports"))
        return; /* such as @font-face and @keyframes */
    parse_rules(&nested, inside, outer, media);
}

static void finish_declarations(struct parser *parser, const struct selector *outer,
                                struct declarations *list, const struct media *media)
{
    add_rule(parser, outer, list->first, media);
    list->first = NULL;
    list->end = &list->first;
}

/* Read rules. In another one, whose selectors are `outer`, there are also declarations. */
static void parse_rules(struct parser *parser, struct text text, const struct selector *outer,
                        const struct media *media)
{
    if (parser->depth >= MAX_NESTING)
        return;
    parser->depth++;
    struct scanner scanner = { text.start, text.start + text.length, parser->arena };
    struct declarations list = { .arena = parser->arena, .base = parser->base,
                                 .end = &list.first };
    while (scanner.at < scanner.end) {
        struct token token = css_next(&scanner);
        if (token.type == TOKEN_SPACE || token.type == TOKEN_END ||
            (token.type == TOKEN_OTHER && (token.c == ';' || token.c == '}')))
            continue;
        if (token.type == TOKEN_AT) {
            finish_declarations(parser, outer, &list, media);
            parse_at_rule(parser, &scanner, token, outer, media);
            continue;
        }
        scanner.at = token.start;
        char end;
        bool is_custom = token.type == TOKEN_NAME && token.text.length > 2 &&
                         token.text.start[0] == '-' && token.text.start[1] == '-';
        struct text start = read_until(&scanner, outer && is_custom ? ";" : outer ? "{;" : "{",
                                       &end);
        scanner.at += end != '\0';
        if (end != '{') {
            if (outer)
                parse_declaration(parser->page, &list, start);
            continue;
        }
        struct text inside = css_skip_block(&scanner);
        finish_declarations(parser, outer, &list, media);
        const struct selector *selectors = parse_selectors(parser, start, outer, false);
        if (selectors)
            parse_rules(parser, inside, selectors, media);
    }
    finish_declarations(parser, outer, &list, media);
    parser->depth--;
}

struct sheet *page_add_sheet(struct page *page, struct sheet *before)
{
    struct sheet *sheet = arena_get(&page->arena, sizeof(*sheet));
    struct sheet **link = &page->sheets;
    while (*link && *link != before)
        link = &(*link)->next;
    sheet->next = *link;
    *link = sheet;
    page->sheet_count++;
    return sheet;
}

void css_find_imports(struct page *page, struct sheet *sheet)
{
    struct scanner scanner = { sheet->text, sheet->text + sheet->length, &page->arena };
    struct parser parser = { .page = page, .arena = &page->arena, .base = sheet->base };
    struct sheet **imports = &sheet->imports;
    if (sheet->length >= 3 && memcmp(sheet->text, "\xEF\xBB\xBF", 3) == 0)
        scanner.at += 3;
    for (;;) {
        struct token token = css_next(&scanner);
        if (token.type == TOKEN_SPACE)
            continue;
        if (token.type != TOKEN_AT)
            return;
        char end;
        struct text rest = read_until(&scanner, "{;", &end);
        scanner.at += end != '\0';
        if (end == '{')
            return;
        if (!text_is(token.text, "import") || sheet->depth >= 4 ||
            page->sheet_file_count >= MAX_SHEET_FILES)
            continue;
        const char *import_at = token.start;
        struct import_rule rule = { 0 };
        if (!read_import(&parser, rest, &rule))
            continue;
        char address[URL_SIZE];
        const char *reference = arena_copy(&page->arena, rule.address.start, rule.address.length);
        if (!url_resolve(sheet->base, reference, address))
            continue;
        struct sheet *other = page_add_sheet(page, sheet);
        other->node = sheet->node;
        other->import_at = import_at;
        *imports = other;
        imports = &other->next_import;
        page->sheet_file_count++;
        other->address = other->base = arena_copy(&page->arena, address, strlen(address));
        other->depth = sheet->depth + 1;
        if (rule.media.length)
            other->media = arena_copy(&page->arena, rule.media.start, rule.media.length);
        other->is_layered_import = rule.is_layered;
        other->import_layer_count = rule.count;
        if (rule.count) {
            size_t size = sizeof(*rule.names) * (size_t)rule.count;
            struct text *names = arena_get(&page->arena, size);
            memcpy(names, rule.names, size);
            other->import_layer = names;
        }
    }
}

static void forget_rules(struct page *page)
{
    for (int i = 0; i < ATOM_LISTS; i++) {
        for (struct atom *atom = page->atoms[i]; atom; atom = atom->next)
            atom->tag_rules = atom->class_rules = atom->id_rules = NULL;
    }
    page->other_rules = NULL;
    page->media = NULL;
    page->layer_references = NULL;
    page->rule_count = 0;
    arena_clear(&page->rules);
}

static void parse_default(struct parser *parser, const char *sheet)
{
    parse_rules(parser, (struct text){ sheet, strlen(sheet) }, NULL, NULL);
}

static void parse_sheet(struct parser *parser, const struct sheet *sheet, const struct media *media)
{
    struct parser current = *parser;
    current.base = sheet->base;
    current.depth = 0;
    current.next_import = sheet->imports;
    if (sheet->media)
        media = add_media(&current, media, (struct text){ sheet->media, strlen(sheet->media) });
    if (sheet->is_layered_import)
        current.layer = sheet->import_layer_count
                            ? layer_path(parser, sheet->import_layer, sheet->import_layer_count, media)
                            : add_layer(parser, parser->layer, NULL, media);
    if (!sheet->text)
        return;
    struct text text = { sheet->text, sheet->length };
    if (text.length >= 3 && memcmp(text.start, "\xEF\xBB\xBF", 3) == 0) {
        text.start += 3;
        text.length -= 3;
    }
    parse_rules(&current, text, NULL, media);
}

void css_parse_sheets(struct page *page)
{
    forget_rules(page);
    struct layers layers = { .end = &page->layer_references };
    struct parser parser = { .page = page, .arena = &page->rules, .is_default = true,
                             .layers = &layers };
    parse_default(&parser, default_sheet);
    if (page->is_old)
        parse_default(&parser, old_sheet);
    if (page->runs_scripts)
        parse_default(&parser, script_sheet);
    parser.is_default = false;
    layers.roots = NULL; /* the author owns a separate set of layers */
    for (const struct sheet *sheet = page->sheets; sheet; sheet = sheet->next)
        if (!sheet->import_at)
            parse_sheet(&parser, sheet, NULL);
}

/* --- Selectors of scripts ------------------------------------------------------- */

/* Most scripts use the same ones again and again. */
#define KNOWN_SELECTORS 64
#define MOST_SELECTORS  500 /* that are read before the memory is used again */

static struct {
    const struct page *page;
    struct arena arena;
    int count;
    struct {
        struct text text;
        const struct selector *list;
    } known[KNOWN_SELECTORS];
} queries;

void css_forget_selectors(void)
{
    arena_clear(&queries.arena);
    memset(queries.known, 0, sizeof(queries.known));
    queries.page = NULL;
    queries.count = 0;
}

const struct selector *css_read_selectors(struct page *page, struct text text)
{
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < text.length; i++)
        hash = (hash ^ (uint8_t)text.start[i]) * 16777619u;
    size_t index = hash % KNOWN_SELECTORS;
    if (queries.page != page || queries.count == MOST_SELECTORS)
        css_forget_selectors();
    queries.page = page;
    struct text known = queries.known[index].text;
    if (known.start && known.length == text.length &&
        memcmp(known.start, text.start, text.length) == 0)
        return queries.known[index].list;
    queries.count++;
    text.start = arena_copy(&queries.arena, text.start, text.length);
    struct parser parser = { .page = page, .arena = &queries.arena };
    const struct selector *list = parse_selectors(&parser, text, NULL, false);
    queries.known[index].text = text;
    queries.known[index].list = list;
    return list;
}
