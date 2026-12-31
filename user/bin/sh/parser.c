#include "sh.h"

struct parser {
    const char *input;
    struct pipeline *pipeline;
    bool expand;             /* whether to replace variables */
    struct command *command; /* the one being parsed */
    bool quoted;             /* whether a part of the last word was */
    size_t text_length, word_count;
    size_t values_length; /* how much of the text comes from variables and "~" */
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

static void add(struct parser *parser, char c, bool unquoted)
{
    parser->pipeline->text[parser->text_length] = c;
    parser->pipeline->unquoted[parser->text_length++] = unquoted;
}

/* Get the value of a variable, which the same command may just be setting. */
static const char *find_value(const struct parser *parser, const char *name, size_t length)
{
    const struct command *command = parser->command;
    for (int i = command->assignment_count - 1; i >= 0; i--) {
        const char *assignment = command->assignments[i];
        if (strncmp(assignment, name, length) == 0 && assignment[length] == '=')
            return assignment + length + 1;
    }
    return get_variable(name, length);
}

/* Add a text in which nothing has a special meaning. Returns false after an error. */
static bool add_value(struct parser *parser, const char *value)
{
    size_t length = strlen(value);
    if (length > MAX_VALUES - parser->values_length) {
        fdprintf(STDERR, "sh: the values of the variables are too long\n");
        return false;
    }
    parser->values_length += length;
    while (*value)
        add(parser, *value++, false);
    return true;
}

/* Add the value of a variable to the word, if there is one here. Returns false after an error. */
static bool parse_variable(struct parser *parser, bool *found)
{
    *found = false;
    if (*parser->input != '$')
        return true;
    const char *name = parser->input + 1;
    bool braces = *name == '{';
    if (braces)
        name++;
    size_t length = *name == '?' ? 1 : name_length(name);
    if (braces && (length == 0 || name[length] != '}')) {
        fdprintf(STDERR, "sh: expected the name of a variable and } after ${\n");
        return false;
    }
    if (length == 0)
        return true; /* it is just a dollar sign */
    *found = true;
    parser->input = name + length + (braces ? 1 : 0);
    if (!parser->expand)
        return true;

    char digits[12];
    const char *value = digits;
    if (*name == '?')
        snprintf(digits, sizeof(digits), "%d", last_status);
    else
        value = find_value(parser, name, length);
    return add_value(parser, value);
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
            bool found;
            if (!parse_variable(parser, &found))
                return false;
            if (found)
                continue;
            char next = parser->input[1];
            if (*parser->input == '\\' && (next == '"' || next == '\\' || next == '$'))
                parser->input++;
        }
        add(parser, *parser->input++, false);
    }
    parser->input++;
    return true;
}

/* Take a word, of which there must be something in the input. Returns NULL after an error. */
static char *parse_word(struct parser *parser)
{
    char *word = parser->pipeline->text + parser->text_length;
    parser->quoted = false;
    if (*parser->input == '~' && (parser->input[1] == '/' || ends_word(parser->input[1]))) {
        parser->input++;
        if (parser->expand && !add_value(parser, HOME))
            return NULL;
    }
    while (!ends_word(*parser->input)) {
        bool found;
        if (!parse_variable(parser, &found))
            return NULL;
        if (found)
            continue;
        char c = *parser->input++;
        if (c == '\'' || c == '"') {
            parser->quoted = true;
            if (!parse_quoted(parser, c))
                return NULL;
        } else if (c == '\\' && *parser->input) {
            add(parser, *parser->input++, false);
        } else {
            add(parser, c, true);
        }
    }
    add(parser, '\0', false);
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
    if (!*word && !parser->quoted)
        return true; /* there were only variables, and all are empty */
    parser->pipeline->words[parser->word_count++] = word;
    parser->command->argc++;
    return true;
}

static bool parse_assignment(struct parser *parser)
{
    /* The value is parsed like a word, and goes right after the name. */
    char *word = parser->pipeline->text + parser->text_length;
    for (size_t length = name_length(parser->input) + 1; length > 0; length--)
        add(parser, *parser->input++, false);
    if (!parse_word(parser))
        return false;
    parser->pipeline->words[parser->word_count++] = word;
    parser->command->assignment_count++;
    parser->command->argv++; /* the arguments come after it */
    return true;
}

static bool at_assignment(const struct parser *parser)
{
    size_t length = name_length(parser->input);
    return length > 0 && parser->input[length] == '=';
}

/* Whether the input is at something that cannot belong to a command any more. */
static bool at_end_of_command(const struct parser *parser)
{
    char c = *parser->input;
    return !c || c == '#' || c == ';' || c == '|' || c == '&';
}

/* What is between this command and the next, or "" if there cannot be one. */
static const char *find_separator(const struct parser *parser)
{
    static const char *const separators[] = { "&&", "||", "&", "|", ";" }; /* longer ones first */
    for (size_t i = 0; i < sizeof(separators) / sizeof(separators[0]); i++) {
        if (strncmp(parser->input, separators[i], strlen(separators[i])) == 0)
            return separators[i];
    }
    return "";
}

/* Take the words and redirections of one command, of which there may be none. Returns false
 * after an error. */
static bool parse_command(struct parser *parser)
{
    struct command *command = parser->command;
    command->argc = 0;
    command->argv = &parser->pipeline->words[parser->word_count];
    command->assignment_count = 0;
    command->assignments = command->argv;
    command->redirection_count = 0;
    bool has_arguments = false; /* even if all turn out to be empty */
    for (skip_blanks(parser); !at_end_of_command(parser); skip_blanks(parser)) {
        bool found;
        if (!parse_redirection(parser, &found))
            return false;
        if (found)
            continue;
        if (!has_arguments && at_assignment(parser)) {
            if (!parse_assignment(parser))
                return false;
            continue;
        }
        has_arguments = true;
        if (!parse_argument(parser))
            return false;
    }
    parser->pipeline->words[parser->word_count++] = NULL;

    const char *separator = find_separator(parser);
    bool alone = !has_arguments && parser->pipeline->count == 0 &&
                 strcmp(separator, "|") != 0 && strcmp(separator, "&") != 0;
    if (command->assignment_count > 0 && !alone) {
        fdprintf(STDERR, "sh: setting a variable has to be a command of its own\n");
        return false;
    }
    return true;
}

/* Take commands up to one that is not followed by "|". Returns what is there instead, or NULL
 * after an error. */
static const char *parse_commands(struct parser *parser)
{
    struct pipeline *pipeline = parser->pipeline;
    for (;;) {
        if (pipeline->count == MAX_COMMANDS) {
            fdprintf(STDERR, "sh: too many commands in a pipeline\n");
            return NULL;
        }
        skip_blanks(parser);
        bool empty = at_end_of_command(parser);
        parser->command = &pipeline->commands[pipeline->count];
        if (!parse_command(parser))
            return NULL;

        const char *separator = find_separator(parser);
        if (!empty) {
            pipeline->count++;
        } else if (pipeline->count > 0) {
            fdprintf(STDERR, "sh: expected a command after |\n");
            return NULL;
        } else if (*separator && *separator != ';') {
            fdprintf(STDERR, "sh: expected a command before %s\n", separator);
            return NULL;
        }
        if (strcmp(separator, "|") != 0)
            return separator;
        parser->input++;
    }
}

enum parse_result parse_pipeline(const char **line, struct pipeline *pipeline, bool expand)
{
    struct parser parser = { .input = *line, .pipeline = pipeline, .expand = expand };
    pipeline->count = 0;

    skip_blanks(&parser);
    const char *start = parser.input;
    if (!*start || *start == '#')
        return PARSED_ALL;
    const char *separator = parse_commands(&parser);
    if (!separator)
        return PARSE_ERROR;

    size_t length = (size_t)(parser.input - start);
    while (length > 0 && is_blank(start[length - 1]))
        length--;
    memcpy(pipeline->source, start, length);
    pipeline->source[length] = '\0';

    pipeline->background = strcmp(separator, "&") == 0;
    pipeline->next = strcmp(separator, "&&") == 0 ? IF_SUCCEEDED
                   : strcmp(separator, "||") == 0 ? IF_FAILED : ALWAYS;
    parser.input += strlen(separator);
    skip_blanks(&parser);
    if (pipeline->next != ALWAYS && at_end_of_command(&parser)) {
        fdprintf(STDERR, "sh: expected a command after %s\n", separator);
        return PARSE_ERROR;
    }
    *line = parser.input;
    return PARSED_PIPELINE;
}
