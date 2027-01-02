#include "syntax.h"

/* Splitting the text of a script into words, numbers, texts and operators. */

_Noreturn void lexer_fail(const struct lexer *lexer, const char *message)
{
    (void)lexer;
    js_throw(JS_SYNTAX_ERROR, "%s (line %d)", message, lexer->token_line);
}

static char peek(const struct lexer *lexer, size_t distance)
{
    return (size_t)(lexer->end - lexer->at) > distance ? lexer->at[distance] : '\0';
}

static bool starts_with(const struct lexer *lexer, const char *text, size_t length)
{
    return (size_t)(lexer->end - lexer->at) >= length && memcmp(lexer->at, text, length) == 0;
}

static bool ascii_name_start(unsigned char c)
{
    unsigned char lower = c | 0x20;
    return (lower >= 'a' && lower <= 'z') || c == '$' || c == '_';
}

static bool is_digit(char c)
{
    return c >= '0' && c <= '9';
}

static int hex_value(char c)
{
    return is_digit(c) ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
}

/* How long a character is that is no ASCII one. What it is only matters if it is a blank. */
static size_t wide_length(const struct lexer *lexer)
{
    size_t length = 1;
    while (((uint8_t)peek(lexer, length) & 0xC0) == 0x80)
        length++;
    return length;
}

static uint32_t wide_character(const struct lexer *lexer, size_t length)
{
    uint32_t c = (uint8_t)*lexer->at & (length == 2 ? 0x1F : length == 3 ? 0x0F : 0x07);
    for (size_t i = 1; i < length; i++)
        c = c << 6 | ((uint8_t)lexer->at[i] & 0x3F);
    return c;
}

static void skip_line(struct lexer *lexer)
{
    while (lexer->at < lexer->end && *lexer->at != '\n')
        lexer->at++;
}

static void skip_blanks(struct lexer *lexer)
{
    while (lexer->at < lexer->end) {
        char c = *lexer->at;
        if (c == '\n') {
            lexer->line++;
            lexer->is_after_line = true;
            lexer->at++;
        } else if (c == '/' && peek(lexer, 1) == '/') {
            skip_line(lexer);
        } else if (c == '/' && peek(lexer, 1) == '*') {
            lexer->at += 2;
            while (lexer->at < lexer->end && (*lexer->at != '*' || peek(lexer, 1) != '/')) {
                if (*lexer->at == '\n') {
                    lexer->line++;
                    lexer->is_after_line = true;
                }
                lexer->at++;
            }
            if (lexer->at == lexer->end)
                lexer_fail(lexer, "a comment has no end");
            lexer->at += 2;
        } else if ((c == '<' && starts_with(lexer, "<!--", 4)) ||
                   (c == '-' && lexer->is_after_line && starts_with(lexer, "-->", 3))) {
            skip_line(lexer); /* to hide scripts from browsers that do not know them */
        } else if (c == ' ' || (c >= '\t' && c <= '\r')) {
            lexer->at++;
        } else if ((uint8_t)c >= 0x80) {
            size_t length = wide_length(lexer);
            if (length > 1 && !js_is_space(wide_character(lexer, length)))
                return;
            lexer->at += length;
        } else {
            return;
        }
    }
}

/* --- Characters with a code ------------------------------------------------------------- */

/* Read so many hexadecimal digits, or return -1. */
static int64_t read_hex(struct lexer *lexer, int count)
{
    int64_t code = 0;
    for (int i = 0; i < count; i++) {
        int value = hex_value(peek(lexer, 0));
        if (value < 0)
            return -1;
        code = code * 16 + value;
        lexer->at++;
    }
    return code;
}

/* What follows \u, which is 1234 or {12345}. */
static int64_t read_unicode(struct lexer *lexer)
{
    if (peek(lexer, 0) != '{')
        return read_hex(lexer, 4);
    int64_t code = 0;
    lexer->at++;
    while (hex_value(peek(lexer, 0)) >= 0 && code <= 0x10FFFF)
        code = code * 16 + hex_value(*lexer->at++);
    if (peek(lexer, 0) != '}' || code > 0x10FFFF)
        return -1;
    lexer->at++;
    return code;
}

/* Read what follows a backslash. Returns false if it is not valid. */
static bool read_escape(struct lexer *lexer, struct js_builder *text, bool is_template)
{
    char c = peek(lexer, 0);
    int64_t code = 0;
    if ((uint8_t)c >= 0x80) {
        size_t length = wide_length(lexer);
        uint32_t character = wide_character(lexer, length);
        lexer->at += length;
        if (character != 0x2028 && character != 0x2029)
            js_put_character(text, character);
        return true;
    }
    lexer->at++;
    switch (c) {
    case 'n': code = '\n'; break;
    case 't': code = '\t'; break;
    case 'r': code = '\r'; break;
    case 'b': code = '\b'; break;
    case 'f': code = '\f'; break;
    case 'v': code = '\v'; break;
    case '\r':
        if (peek(lexer, 0) == '\n') {
            lexer->at++;
            lexer->line++;
        }
        return true;
    case '\n':
        lexer->line++;
        return true;
    case 'x':
        code = read_hex(lexer, 2);
        break;
    case 'u':
        code = read_unicode(lexer);
        break;
    default:
        code = (uint8_t)c;
        if (!is_digit(c) || c >= '8')
            break;
        code -= '0';
        if (is_template) {
            code = code == 0 && !is_digit(peek(lexer, 0)) ? 0 : -1;
            break;
        }
        for (int i = 0; i < 2 && peek(lexer, 0) >= '0' && peek(lexer, 0) <= '7' && code < 32; i++)
            code = code * 8 + (*lexer->at++ - '0');
    }
    if (code < 0)
        return false;
    js_put_character(text, (uint32_t)code);
    return true;
}

/* Add everything up to the position to a text. */
static void put_source(struct js_builder *text, const char *start, const char *end)
{
    if (end > start)
        js_put_string(text, js_string_from(start, (size_t)(end - start)));
}

static struct js_string *finish_string(struct lexer *lexer, struct js_builder *text,
                                       const char *start)
{
    size_t length = (size_t)(lexer->at - start);
    if (lexer->is_quick) {
        js_builder_free(text);
        return js.names.empty;
    }
    if (text->length > 0) {
        put_source(text, start, lexer->at);
        return js_builder_finish(text);
    }
    return length < 64 ? js_atom(start, length) : js_string_from(start, length);
}

static void read_string(struct lexer *lexer)
{
    char quote = *lexer->at++;
    struct js_builder text = { 0 };
    const char *start = lexer->at;
    while (lexer->at < lexer->end && *lexer->at != quote) {
        if (*lexer->at == '\n')
            break;
        if (*lexer->at != '\\') {
            lexer->at++;
            continue;
        }
        put_source(&text, start, lexer->at);
        lexer->at++;
        if (!read_escape(lexer, &text, false))
            lexer_fail(lexer, "a code in a text is not valid");
        start = lexer->at;
    }
    if (lexer->at == lexer->end || *lexer->at != quote)
        lexer_fail(lexer, "a text has no end");
    lexer->token = TOKEN_STRING;
    lexer->string = finish_string(lexer, &text, start);
    lexer->at++;
}

void lexer_read_template(struct lexer *lexer)
{
    struct js_builder text = { 0 }, raw = { 0 };
    const char *start = lexer->at, *raw_start = start;
    bool is_valid = true;
    lexer->token = TOKEN_TEMPLATE;
    lexer->token_start = lexer->at;
    while (lexer->at < lexer->end && *lexer->at != '`' && (*lexer->at != '$' || peek(lexer, 1) != '{')) {
        char c = *lexer->at;
        if (c == '\n')
            lexer->line++;
        if (c == '\r') { /* the end of a line always is the same character here */
            put_source(&text, start, lexer->at);
            put_source(&raw, raw_start, lexer->at);
            lexer->at++;
            if (peek(lexer, 0) != '\n') {
                js_put_unit(&text, '\n');
                js_put_unit(&raw, '\n');
            }
            start = raw_start = lexer->at;
        } else if (c == '\\') {
            put_source(&text, start, lexer->at);
            lexer->at++;
            is_valid &= read_escape(lexer, &text, true);
            start = lexer->at;
        } else {
            lexer->at++;
        }
    }
    if (lexer->at == lexer->end)
        lexer_fail(lexer, "a template has no end");
    lexer->raw = finish_string(lexer, &raw, raw_start);
    struct js_string *string = finish_string(lexer, &text, start);
    lexer->string = is_valid ? string : NULL;
    lexer->is_last = *lexer->at == '`';
    lexer->at += lexer->is_last ? 1 : 2;
}

void lexer_read_regexp(struct lexer *lexer)
{
    const char *start = lexer->token_start + 1;
    bool is_in_set = false;
    lexer->at = start;
    for (; lexer->at < lexer->end && (*lexer->at != '/' || is_in_set); lexer->at++) {
        if (*lexer->at == '\n')
            break;
        if (*lexer->at == '\\')
            lexer->at++;
        else if (*lexer->at == '[')
            is_in_set = true;
        else if (*lexer->at == ']')
            is_in_set = false;
    }
    if (lexer->at >= lexer->end || *lexer->at != '/')
        lexer_fail(lexer, "a regular expression has no end");
    lexer->token = TOKEN_REGEXP;
    lexer->string = js_string_from(start, (size_t)(lexer->at - start));
    start = ++lexer->at;
    while (js_is_name_part((uint8_t)peek(lexer, 0)))
        lexer->at++;
    lexer->raw = js_atom(start, (size_t)(lexer->at - start));
}

/* --- Numbers and words --------------------------------------------------------------------- */

static void read_number(struct lexer *lexer)
{
    char digits[256];
    size_t length = 0;
    char kind = (char)(peek(lexer, 1) | 32);
    int base = *lexer->at != '0' ? 10 : kind == 'x' ? 16 : kind == 'o' ? 8 : kind == 'b' ? 2 : 10;
    bool is_old = *lexer->at == '0' && is_digit(peek(lexer, 1));
    const char *start = lexer->at;
    if (base != 10)
        lexer->at += 2;
    for (; lexer->at < lexer->end; lexer->at++) {
        char c = *lexer->at, before = length > 0 ? digits[length - 1] : '\0';
        if (c == '_')
            continue;
        if (!(base == 16 ? hex_value(c) >= 0 : is_digit(c)) &&
            !(base == 10 && (c == '.' || (c | 32) == 'e' ||
                             ((c == '+' || c == '-') && (before | 32) == 'e'))))
            break;
        if (length == sizeof(digits)) /* this can only be a mistake, or data that we cannot use */
            lexer_fail(lexer, "a number is too long");
        digits[length++] = c;
    }
    lexer->token = TOKEN_NUMBER;
    lexer->is_octal = is_old;
    for (size_t i = 0; i < length; i++)
        is_old &= digits[i] >= '0' && digits[i] <= '7';
    if (base != 10 || is_old) {
        lexer->number = js_read_digits(digits, length, is_old ? 8 : base);
        length = lexer->number == lexer->number ? length : 0;
    } else {
        size_t used = js_read_number(digits, length, &lexer->number);
        lexer->at -= length - used; /* such as in 1.toString, or 1..toString() */
        length = used;
    }
    if (length == 0)
        lexer_fail(lexer, "a number is not valid");
    if (*start && lexer->at < lexer->end && *lexer->at == 'n')
        lexer_fail(lexer, "numbers of any size (BigInt) are not supported");
}

static const char words[][9] = {
    "break", "case", "catch", "class", "const", "continue", "debugger", "default", "delete", "do",
    "else", "enum", "export", "extends", "false", "finally", "for", "function", "if", "import",
    "new", "null", "return", "super", "switch", "this", "throw", "true", "try", "typeof", "var",
    "void", "while", "with",
};

static enum token find_word(const char *text, size_t length)
{
    if (length < 2 || length > 10)
        return TOKEN_NAME;
    if (length == 2 && text[0] == 'i' && text[1] == 'n')
        return TOKEN_IN;
    if (length >= sizeof(words[0]))
        return length == 10 && text[0] == 'i' && memcmp(text, "instanceof", 10) == 0
                   ? TOKEN_INSTANCEOF : TOKEN_NAME;
    static const struct { uint8_t start, end; } ranges[26] = {
        ['b' - 'a'] = { TOKEN_BREAK, TOKEN_CASE }, ['c' - 'a'] = { TOKEN_CASE, TOKEN_DEBUGGER },
        ['d' - 'a'] = { TOKEN_DEBUGGER, TOKEN_ELSE }, ['e' - 'a'] = { TOKEN_ELSE, TOKEN_FALSE },
        ['f' - 'a'] = { TOKEN_FALSE, TOKEN_IF }, ['i' - 'a'] = { TOKEN_IF, TOKEN_NEW },
        ['n' - 'a'] = { TOKEN_NEW, TOKEN_RETURN }, ['r' - 'a'] = { TOKEN_RETURN, TOKEN_SUPER },
        ['s' - 'a'] = { TOKEN_SUPER, TOKEN_THIS }, ['t' - 'a'] = { TOKEN_THIS, TOKEN_VAR },
        ['v' - 'a'] = { TOKEN_VAR, TOKEN_WHILE }, ['w' - 'a'] = { TOKEN_WHILE, TOKEN_WITH + 1 },
    };
    unsigned first = (unsigned)(text[0] - 'a');
    if (first >= sizeof(ranges) / sizeof(ranges[0]))
        return TOKEN_NAME;
    for (unsigned token = ranges[first].start; token < ranges[first].end; token++) {
        const char *word = words[token - TOKEN_BREAK];
        if (!word[length] && memcmp(word + 1, text + 1, length - 1) == 0)
            return (enum token)token;
    }
    return TOKEN_NAME;
}

static void read_word(struct lexer *lexer)
{
    const char *start = lexer->at;
    struct js_builder text = { 0 };
    bool is_hidden = *lexer->at == '#';
    lexer->is_escaped = false;
    lexer->at += is_hidden;
    while (lexer->at < lexer->end) {
        char c = *lexer->at;
        if ((uint8_t)c >= 0x80) {
            size_t length = wide_length(lexer);
            if (js_is_space(wide_character(lexer, length)))
                break;
            lexer->at += length;
        } else if (c == '\\' && peek(lexer, 1) == 'u') {
            put_source(&text, start, lexer->at);
            lexer->at += 2;
            int64_t code = read_unicode(lexer);
            if (code < 0 || !js_is_name_part((uint32_t)code))
                lexer_fail(lexer, "a name is not valid");
            js_put_character(&text, (uint32_t)code);
            lexer->is_escaped = true;
            start = lexer->at;
        } else if (ascii_name_start((uint8_t)c) || is_digit(c)) {
            lexer->at++;
        } else {
            break;
        }
    }
    size_t length = (size_t)(lexer->at - start);
    if (length == (size_t)is_hidden && !lexer->is_escaped)
        lexer_fail(lexer, "this character is not expected here");
    lexer->token = is_hidden ? TOKEN_HIDDEN
                 : lexer->is_escaped ? TOKEN_NAME : find_word(start, length);
    lexer->string = js_atom_from(finish_string(lexer, &text, start));
    if (is_hidden && !lexer->is_quick)
        lexer->string = js_private_atom(lexer->string);
}

/* --- Operators ------------------------------------------------------------------------------- */

/* Dispatch on the first byte; only ambiguous prefixes need a suffix check. */
#define SUFFIX(text, token, operation) { text, sizeof(text) - 1, TOKEN_##token, TOKEN_##operation }

static void read_operator(struct lexer *lexer)
{
    static const struct {
        uint8_t single;
        struct {
            char text[4];
            uint8_t length, token, operation;
        } suffixes[5]; /* longest first; a zero length ends the list */
    } prefixes[128] = {
        ['='] = { TOKEN_ASSIGN, {
            SUFFIX("==", SAME, END), SUFFIX("=", EQUAL, END), SUFFIX(">", ARROW, END),
        } },
        ['!'] = { TOKEN_NOT, { SUFFIX("==", NOT_SAME, END), SUFFIX("=", UNEQUAL, END) } },
        ['<'] = { TOKEN_LESS, {
            SUFFIX("<=", ASSIGN, SHIFT_LEFT), SUFFIX("<", SHIFT_LEFT, END),
            SUFFIX("=", LESS_EQUAL, END),
        } },
        ['>'] = { TOKEN_GREATER, {
            SUFFIX(">>=", ASSIGN, SHIFT_UNSIGNED), SUFFIX(">>", SHIFT_UNSIGNED, END),
            SUFFIX(">=", ASSIGN, SHIFT_RIGHT), SUFFIX(">", SHIFT_RIGHT, END),
            SUFFIX("=", GREATER_EQUAL, END),
        } },
        ['+'] = { TOKEN_PLUS, { SUFFIX("+", INCREMENT, END), SUFFIX("=", ASSIGN, PLUS) } },
        ['-'] = { TOKEN_MINUS, { SUFFIX("-", DECREMENT, END), SUFFIX("=", ASSIGN, MINUS) } },
        ['*'] = { TOKEN_TIMES, {
            SUFFIX("*=", ASSIGN, POWER), SUFFIX("*", POWER, END), SUFFIX("=", ASSIGN, TIMES),
        } },
        ['/'] = { TOKEN_DIVIDE, { SUFFIX("=", ASSIGN, DIVIDE) } },
        ['%'] = { TOKEN_MODULO, { SUFFIX("=", ASSIGN, MODULO) } },
        ['&'] = { TOKEN_BIT_AND, {
            SUFFIX("&=", ASSIGN, AND), SUFFIX("&", AND, END), SUFFIX("=", ASSIGN, BIT_AND),
        } },
        ['|'] = { TOKEN_BIT_OR, {
            SUFFIX("|=", ASSIGN, OR), SUFFIX("|", OR, END), SUFFIX("=", ASSIGN, BIT_OR),
        } },
        ['^'] = { TOKEN_BIT_XOR, { SUFFIX("=", ASSIGN, BIT_XOR) } },
        ['?'] = { TOKEN_QUESTION, {
            SUFFIX("?=", ASSIGN, COALESCE), SUFFIX("?", COALESCE, END), SUFFIX(".", OPTIONAL, END),
        } },
        ['.'] = { TOKEN_DOT, { SUFFIX("..", DOTS, END) } },
        ['~'] = { .single = TOKEN_BIT_NOT }, [':'] = { .single = TOKEN_COLON },
        [';'] = { .single = TOKEN_SEMICOLON }, [','] = { .single = TOKEN_COMMA },
        ['('] = { .single = TOKEN_OPEN }, [')'] = { .single = TOKEN_CLOSE },
        ['['] = { .single = TOKEN_OPEN_SQUARE }, [']'] = { .single = TOKEN_CLOSE_SQUARE },
        ['{'] = { .single = TOKEN_OPEN_CURLY }, ['}'] = { .single = TOKEN_CLOSE_CURLY },
    };
    unsigned char first = (unsigned char)*lexer->at;
    if (first >= sizeof(prefixes) / sizeof(prefixes[0]) || !prefixes[first].single)
        lexer_fail(lexer, "a character has no meaning here");
    lexer->at++;
    lexer->token = (enum token)prefixes[first].single;
    lexer->operator = first == '=' ? TOKEN_ASSIGN : TOKEN_END;

    size_t left = (size_t)(lexer->end - lexer->at);
    for (size_t i = 0; i < sizeof(prefixes[first].suffixes) / sizeof(prefixes[first].suffixes[0]); i++) {
        size_t length = prefixes[first].suffixes[i].length;
        if (!length)
            break;
        const char *tail = prefixes[first].suffixes[i].text;
        if (left < length || lexer->at[0] != tail[0] ||
            (length >= 2 && lexer->at[1] != tail[1]) || (length == 3 && lexer->at[2] != tail[2]))
            continue;
        enum token token = (enum token)prefixes[first].suffixes[i].token;
        if (token == TOKEN_OPTIONAL && left > 1 && is_digit(lexer->at[1]))
            continue; /* a?.5:1 */
        lexer->token = token;
        lexer->operator = (enum token)prefixes[first].suffixes[i].operation;
        lexer->at += length;
        break;
    }
}

#undef SUFFIX

void lexer_next(struct lexer *lexer)
{
    lexer->last_end = lexer->at;
    lexer->is_after_line = lexer->at == lexer->start;
    if (lexer->at == lexer->start && starts_with(lexer, "#!", 2))
        skip_line(lexer); /* which program runs it */
    skip_blanks(lexer);
    lexer->token_start = lexer->at;
    lexer->token_line = lexer->line;
    if (lexer->at == lexer->end) {
        lexer->token = TOKEN_END;
        return;
    }
    char c = *lexer->at;
    if ((uint8_t)c >= 0x80 || ascii_name_start((uint8_t)c) || c == '\\' || c == '#') {
        read_word(lexer);
    } else if (is_digit(c) || (c == '.' && is_digit(peek(lexer, 1)))) {
        read_number(lexer);
    } else if (c == '"' || c == '\'') {
        read_string(lexer);
    } else if (c == '`') {
        lexer->at++;
        lexer_read_template(lexer);
        lexer->token_start--;
    } else {
        read_operator(lexer);
    }
}
