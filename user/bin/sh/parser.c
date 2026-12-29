#include "sh.h"

struct parser {
    const char *input;
    struct pipeline *pipeline;
    struct command *command; /* the one being parsed */
    size_t text_length;
};

static bool is_blank(char c)
{
    return c == ' ' || c == '\t';
}

static bool ends_word(char c)
{
    return !c || is_blank(c) || c == ';' || c == '<' || c == '>' || c == '|' || c == '&';
}

static void skip_blanks(struct parser *parser)
{
    while (is_blank(*parser->input))
        parser->input++;
}

static void add(struct parser *parser, char c)
{
    parser->pipeline->text[parser->text_length++] = c;
}

/* If the input continues with "$?", replace it. */
static bool expand_status(struct parser *parser)
{
    if (parser->input[0] != '$' || parser->input[1] != '?')
        return false;
    char digits[12];
    snprintf(digits, sizeof(digits), "%d", last_status);
    for (const char *digit = digits; *digit; digit++)
        add(parser, *digit);
    parser->input += 2;
    return true;
}

/* Take the rest of a quoted part, after the opening quote. */
static bool parse_quoted(struct parser *parser, char quote)
{
    while (*parser->input != quote) {
        if (!*parser->input) {
            fdprintf(STDERR, "sh: unmatched %c\n", quote);
            return false;
        }
        if (quote == '"') {
            if (expand_status(parser))
                continue;
            char next = parser->input[1];
            if (*parser->input == '\\' && (next == '"' || next == '\\' || next == '$'))
                parser->input++;
        }
        add(parser, *parser->input++);
    }
    parser->input++;
    return true;
}

/* Take a word, which must not be empty unless it is quoted. Returns NULL after an error. */
static char *parse_word(struct parser *parser)
{
    char *word = parser->pipeline->text + parser->text_length;
    while (!ends_word(*parser->input)) {
        if (expand_status(parser))
            continue;
        char c = *parser->input++;
        if (c == '\'' || c == '"') {
            if (!parse_quoted(parser, c))
                return NULL;
        } else if (c == '\\' && *parser->input) {
            add(parser, *parser->input++);
        } else {
            add(parser, c);
        }
    }
    add(parser, '\0');
    return word;
}

/* Take a redirection, if there is one here. Returns false after an error. */
static bool parse_redirection(struct parser *parser, bool *found)
{
    struct redirection redirection;
    const char *input = parser->input;
    *found = false;
    if (*input == '<') {
        redirection.fd = STDIN;
        redirection.flags = O_RDONLY;
    } else {
        redirection.fd = STDOUT;
        if ((*input == '1' || *input == '2') && input[1] == '>')
            redirection.fd = *input++ - '0';
        if (*input != '>')
            return true;
        redirection.flags = O_WRONLY | O_CREAT | O_TRUNC;
        if (input[1] == '>') {
            redirection.flags = O_WRONLY | O_CREAT | O_APPEND;
            input++;
        }
    }
    parser->input = input + 1;
    *found = true;

    skip_blanks(parser);
    if (ends_word(*parser->input)) {
        fdprintf(STDERR, "sh: expected a file name after the redirection\n");
        return false;
    }
    redirection.path = parse_word(parser);
    if (!redirection.path)
        return false;
    if (parser->command->redirection_count == MAX_REDIRECTIONS) {
        fdprintf(STDERR, "sh: too many redirections\n");
        return false;
    }
    parser->command->redirections[parser->command->redirection_count++] = redirection;
    return true;
}

static bool parse_argument(struct parser *parser)
{
    char *word = parse_word(parser);
    if (!word)
        return false;
    if (parser->command->argc == MAX_ARGUMENTS) {
        fdprintf(STDERR, "sh: too many arguments\n");
        return false;
    }
    parser->command->argv[parser->command->argc++] = word;
    return true;
}

/* Whether the input is at something that cannot belong to a command any more. */
static bool at_end_of_command(const struct parser *parser)
{
    char c = *parser->input;
    return !c || c == '#' || c == ';' || c == '|' || c == '&';
}

/* Take the words and redirections of one command, of which there may be none. Returns false
 * after an error. */
static bool parse_command(struct parser *parser)
{
    struct command *command = parser->command;
    command->argc = 0;
    command->redirection_count = 0;
    for (skip_blanks(parser); !at_end_of_command(parser); skip_blanks(parser)) {
        bool found;
        if (!parse_redirection(parser, &found) || (!found && !parse_argument(parser)))
            return false;
    }
    command->argv[command->argc] = NULL;
    return true;
}

/* Take commands up to one that is not followed by "|". Returns false after an error. */
static bool parse_commands(struct parser *parser)
{
    struct pipeline *pipeline = parser->pipeline;
    for (;;) {
        if (pipeline->count == MAX_COMMANDS) {
            fdprintf(STDERR, "sh: too many commands in a pipeline\n");
            return false;
        }
        parser->command = &pipeline->commands[pipeline->count];
        if (!parse_command(parser))
            return false;

        char next = *parser->input;
        bool separator = next == '|' || next == '&';
        if (separator && parser->input[1] == next) {
            fdprintf(STDERR, "sh: %c%c is not supported\n", next, next);
            return false;
        }
        if (parser->command->argc > 0 || parser->command->redirection_count > 0) {
            pipeline->count++;
        } else if (pipeline->count > 0) {
            fdprintf(STDERR, "sh: expected a command after |\n");
            return false;
        } else if (separator) {
            fdprintf(STDERR, "sh: expected a command before %c\n", next);
            return false;
        }
        if (next != '|')
            return true;
        parser->input++;
    }
}

enum parse_result parse_pipeline(const char **line, struct pipeline *pipeline)
{
    struct parser parser = { .input = *line, .pipeline = pipeline };
    pipeline->count = 0;

    skip_blanks(&parser);
    const char *start = parser.input;
    if (!*start || *start == '#')
        return PARSED_ALL;
    if (!parse_commands(&parser))
        return PARSE_ERROR;

    size_t length = (size_t)(parser.input - start);
    while (length > 0 && is_blank(start[length - 1]))
        length--;
    memcpy(pipeline->source, start, length);
    pipeline->source[length] = '\0';

    pipeline->background = *parser.input == '&';
    if (*parser.input == '&' || *parser.input == ';')
        parser.input++;
    *line = parser.input;
    return PARSED_PIPELINE;
}
