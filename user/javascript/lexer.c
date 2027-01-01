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

static bool starts_with(const struct lexer *lexer, const char *text)
{
    size_t length = strlen(text);
    return (size_t)(lexer->end - lexer->at) >= length && memcmp(lexer->at, text, length) == 0;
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
            while (lexer->at < lexer->end && !starts_with(lexer, "*/")) {
                if (*lexer->at == '\n') {
                    lexer->line++;
                    lexer->is_after_line = true;
                }
                lexer->at++;
            }
            if (lexer->at == lexer->end)
                lexer_fail(lexer, "a comment has no end");
            lexer->at += 2;
        } else if (starts_with(lexer, "<!--") ||
                   (lexer->is_after_line && starts_with(lexer, "-->"))) {
            skip_line(lexer); /* to hide scripts from browsers that do not know them */
        } else if ((uint8_t)c < 0x80 ? js_is_space((uint8_t)c) : true) {
            size_t length = (uint8_t)c < 0x80 ? 1 : wide_length(lexer);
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
    while (lexer->at < lexer->end && *lexer->at != '`' && !starts_with(lexer, "${")) {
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

static const char *const words[] = {
    "break", "case", "catch", "class", "const", "continue", "debugger", "default", "delete", "do",
    "else", "enum", "export", "extends", "false", "finally", "for", "function", "if", "import",
    "new", "null", "return", "super", "switch", "this", "throw", "true", "try", "typeof", "var",
    "void", "while", "with",
};

static enum token find_word(const char *text, size_t length)
{
    if (length < 2 || length > 10)
        return TOKEN_NAME;
    if (length == 2 && memcmp(text, "in", 2) == 0)
        return TOKEN_IN;
    if (length == 10 && memcmp(text, "instanceof", 10) == 0)
        return TOKEN_INSTANCEOF;
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
        if (words[i][0] == text[0] && strlen(words[i]) == length &&
            memcmp(words[i], text, length) == 0)
            return (enum token)(TOKEN_BREAK + i);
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
        } else if (js_is_name_part((uint8_t)c)) {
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

static void read_operator(struct lexer *lexer)
{
    static const struct {
        char text[5];
        uint8_t token, operator;
    } operators[] = { /* the longer ones first */
        { ">>>=", TOKEN_ASSIGN, TOKEN_SHIFT_UNSIGNED }, { "...", TOKEN_DOTS, 0 },
        { "===", TOKEN_SAME, 0 }, { "!==", TOKEN_NOT_SAME, 0 },
        { "**=", TOKEN_ASSIGN, TOKEN_POWER }, { "<<=", TOKEN_ASSIGN, TOKEN_SHIFT_LEFT },
        { ">>=", TOKEN_ASSIGN, TOKEN_SHIFT_RIGHT }, { ">>>", TOKEN_SHIFT_UNSIGNED, 0 },
        { "&&=", TOKEN_ASSIGN, TOKEN_AND }, { "||=", TOKEN_ASSIGN, TOKEN_OR },
        { "\?\?=", TOKEN_ASSIGN, TOKEN_COALESCE }, { "=>", TOKEN_ARROW, 0 },
        { "==", TOKEN_EQUAL, 0 }, { "!=", TOKEN_UNEQUAL, 0 }, { "<=", TOKEN_LESS_EQUAL, 0 },
        { ">=", TOKEN_GREATER_EQUAL, 0 }, { "&&", TOKEN_AND, 0 }, { "||", TOKEN_OR, 0 },
        { "??", TOKEN_COALESCE, 0 }, { "?.", TOKEN_OPTIONAL, 0 }, { "++", TOKEN_INCREMENT, 0 },
        { "--", TOKEN_DECREMENT, 0 }, { "+=", TOKEN_ASSIGN, TOKEN_PLUS },
        { "-=", TOKEN_ASSIGN, TOKEN_MINUS }, { "*=", TOKEN_ASSIGN, TOKEN_TIMES },
        { "/=", TOKEN_ASSIGN, TOKEN_DIVIDE }, { "%=", TOKEN_ASSIGN, TOKEN_MODULO },
        { "&=", TOKEN_ASSIGN, TOKEN_BIT_AND }, { "|=", TOKEN_ASSIGN, TOKEN_BIT_OR },
        { "^=", TOKEN_ASSIGN, TOKEN_BIT_XOR }, { "<<", TOKEN_SHIFT_LEFT, 0 },
        { ">>", TOKEN_SHIFT_RIGHT, 0 }, { "**", TOKEN_POWER, 0 },
        { "=", TOKEN_ASSIGN, TOKEN_ASSIGN }, { "<", TOKEN_LESS, 0 }, { ">", TOKEN_GREATER, 0 },
        { "+", TOKEN_PLUS, 0 }, { "-", TOKEN_MINUS, 0 }, { "*", TOKEN_TIMES, 0 },
        { "/", TOKEN_DIVIDE, 0 }, { "%", TOKEN_MODULO, 0 }, { "&", TOKEN_BIT_AND, 0 },
        { "|", TOKEN_BIT_OR, 0 }, { "^", TOKEN_BIT_XOR, 0 }, { "!", TOKEN_NOT, 0 },
        { "~", TOKEN_BIT_NOT, 0 }, { "?", TOKEN_QUESTION, 0 }, { ":", TOKEN_COLON, 0 },
        { ";", TOKEN_SEMICOLON, 0 }, { ",", TOKEN_COMMA, 0 }, { ".", TOKEN_DOT, 0 },
        { "(", TOKEN_OPEN, 0 }, { ")", TOKEN_CLOSE, 0 }, { "[", TOKEN_OPEN_SQUARE, 0 },
        { "]", TOKEN_CLOSE_SQUARE, 0 }, { "{", TOKEN_OPEN_CURLY, 0 },
        { "}", TOKEN_CLOSE_CURLY, 0 },
    };
    for (size_t i = 0; i < sizeof(operators) / sizeof(operators[0]); i++) {
        if (operators[i].text[0] != *lexer->at || !starts_with(lexer, operators[i].text))
            continue;
        if (operators[i].token == TOKEN_OPTIONAL && is_digit(peek(lexer, 2)))
            continue; /* a?.5:1 */
        lexer->token = (enum token)operators[i].token;
        lexer->operator = (enum token)operators[i].operator;
        lexer->at += strlen(operators[i].text);
        return;
    }
    lexer_fail(lexer, "a character has no meaning here");
}

void lexer_next(struct lexer *lexer)
{
    lexer->last_end = lexer->at;
    lexer->is_after_line = lexer->at == lexer->start;
    if (lexer->at == lexer->start && starts_with(lexer, "#!"))
        skip_line(lexer); /* which program runs it */
    skip_blanks(lexer);
    lexer->token_start = lexer->at;
    lexer->token_line = lexer->line;
    if (lexer->at == lexer->end) {
        lexer->token = TOKEN_END;
        return;
    }
    char c = *lexer->at;
    if ((uint8_t)c >= 0x80 || js_is_name_start((uint8_t)c) || c == '\\' || c == '#') {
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
