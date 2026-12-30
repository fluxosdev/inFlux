#include "sh.h"

#include "lib/unicode.h"

/* --- The words ------------------------------------------------------------- */

/* The words of all commands, after wildcards have been replaced. There is room for as many files as
 * a program can get, and for all else that was typed. Whether it is too much for one program is
 * left to the kernel. */
#define MAX_WORDS (MAX_ARGUMENTS + LINE_SIZE)
static char *words[MAX_WORDS + MAX_COMMANDS]; /* each command also ends with NULL */
static size_t word_count;
static char text[MAX_ARGUMENT_BYTES + TEXT_SIZE];
static size_t text_length;

/* Returns 0 or -E2BIG. */
static int add_word(const char *word)
{
    size_t size = strlen(word) + 1;
    if (word_count >= MAX_WORDS || size > sizeof(text) - text_length)
        return -E2BIG;
    words[word_count++] = memcpy(text + text_length, word, size);
    text_length += size;
    return 0;
}

/* Sort in several passes, first over long distances, so that it does not take long even for
 * thousands of words. */
static void sort_words(char **first, size_t count)
{
    size_t distance = 1;
    while (distance < count / 3)
        distance = 3 * distance + 1;
    for (; distance > 0; distance /= 3) {
        for (size_t i = distance; i < count; i++) {
            char *word = first[i];
            size_t at = i;
            for (; at >= distance && strcmp(first[at - distance], word) > 0; at -= distance)
                first[at] = first[at - distance];
            first[at] = word;
        }
    }
}

/* --- Patterns -------------------------------------------------------------- */

/* A word, or a part of it. */
struct pattern {
    const char *text;
    const bool *unquoted;
    size_t length;
};

static struct pattern part_of(const struct pattern *pattern, size_t start, size_t end)
{
    return (struct pattern){ pattern->text + start, pattern->unquoted + start, end - start };
}

/* Whether there is a certain character that has not been quoted. */
static bool has_special(const struct pattern *pattern, size_t position, char c)
{
    return position < pattern->length && pattern->text[position] == c &&
           pattern->unquoted[position];
}

/* The first character of a set, after "[", "[!" or "[^". */
static size_t start_of_set(const struct pattern *pattern, size_t position)
{
    bool negated = has_special(pattern, position + 1, '!') ||
                   has_special(pattern, position + 1, '^');
    return position + (negated ? 2 : 1);
}

/* If there is a set such as "[a-z]", return the position of its last bracket, and otherwise 0. A
 * bracket that comes first in the set is part of it. */
static size_t end_of_set(const struct pattern *pattern, size_t position)
{
    if (!has_special(pattern, position, '['))
        return 0;
    size_t start = start_of_set(pattern, position);
    for (size_t i = start; i < pattern->length && pattern->text[i] != '/'; i++) {
        if (i > start && has_special(pattern, i, ']'))
            return i;
    }
    return 0;
}

/* Whether the set between two brackets matches a character. */
static bool set_matches(const struct pattern *pattern, size_t position, size_t end,
                        uint32_t character)
{
    size_t start = start_of_set(pattern, position);
    bool negated = start > position + 1, found = false;
    const char *next = pattern->text + start, *last = pattern->text + end;
    while (next < last) {
        uint32_t from = utf8_next(&next), to = from;
        if (has_special(pattern, (size_t)(next - pattern->text), '-') && next + 1 < last) {
            next++;
            to = utf8_next(&next);
        }
        found |= from <= character && character <= to;
    }
    return found != negated;
}

static bool has_wildcards(const struct pattern *pattern)
{
    for (size_t i = 0; i < pattern->length; i++) {
        if (has_special(pattern, i, '*') || has_special(pattern, i, '?') ||
            end_of_set(pattern, i))
            return true;
    }
    return false;
}

/* Match the start of a name with whatever is at a position, except "*", and move both on. */
static bool match_one(const struct pattern *pattern, size_t *position, const char **name)
{
    size_t end = end_of_set(pattern, *position);
    if (end || has_special(pattern, *position, '?')) {
        uint32_t character = utf8_next(name);
        bool matches = !end || set_matches(pattern, *position, end, character);
        *position = (end ? end : *position) + 1;
        return matches;
    }
    return *position < pattern->length && pattern->text[(*position)++] == *(*name)++;
}

static bool matches_name(const struct pattern *pattern, const char *name)
{
    if (name[0] == '.' && (pattern->length == 0 || pattern->text[0] != '.'))
        return false; /* hidden files have to be asked for */

    size_t position = 0;
    size_t after_star = 0;     /* 0 if there was none yet */
    const char *resume = name; /* the first character that the last "*" does not cover */
    while (*name) {
        if (has_special(pattern, position, '*')) {
            after_star = ++position;
            resume = name;
        } else if (!match_one(pattern, &position, &name)) {
            if (!after_star)
                return false;
            utf8_next(&resume); /* let it cover one more */
            name = resume;
            position = after_star;
        }
    }
    while (has_special(pattern, position, '*'))
        position++;
    return position == pattern->length;
}

/* --- Files ----------------------------------------------------------------- */

static char path[PATH_MAX]; /* of the file that is being looked at */

static int append_to_path(size_t *length, const char *name, size_t name_length)
{
    if (name_length >= sizeof(path) - *length)
        return -ENAMETOOLONG;
    memcpy(path + *length, name, name_length);
    *length += name_length;
    path[*length] = '\0';
    return 0;
}

/* Errors that just mean that nothing matches. */
static bool is_missing(int error)
{
    return error == -ENOENT || error == -ENOTDIR;
}

static int find_files(const struct pattern *rest, size_t length);

/* Go through the directory at the path, or the current one if that is empty. For each name that
 * matches, continue with `rest`, which starts with a slash unless it is empty. */
static int search_directory(const struct pattern *name, const struct pattern *rest, size_t length)
{
    int fd = open(length > 0 ? path : ".", O_RDONLY);
    if (fd < 0)
        return is_missing(fd) ? 0 : fd;
    struct directory_entry entry;
    int result;
    while ((result = read_directory(fd, &entry)) == 1) {
        if ((rest->length > 0 && entry.type != INODE_DIRECTORY) ||
            !matches_name(name, entry.name))
            continue;
        size_t new_length = length;
        result = append_to_path(&new_length, entry.name, strlen(entry.name));
        if (!result)
            result = find_files(rest, new_length);
        if (result)
            break;
    }
    close(fd);
    return result;
}

/* Add all files whose path is the first `length` characters of the current one, followed by
 * something that matches `rest`. Returns 0, even if there are none, or an error. */
static int find_files(const struct pattern *rest, size_t length)
{
    /* Look for the next name with wildcards. Everything before it is taken as it is. */
    size_t start = 0, end;
    struct pattern name;
    for (;; start = end) {
        while (start < rest->length && rest->text[start] == '/')
            start++;
        end = start;
        while (end < rest->length && rest->text[end] != '/')
            end++;
        name = part_of(rest, start, end);
        if (start == end || has_wildcards(&name))
            break;
    }
    int error = append_to_path(&length, rest->text, start);
    if (error)
        return error;
    if (start < end) {
        struct pattern after = part_of(rest, end, rest->length);
        return search_directory(&name, &after, length);
    }

    struct file_status status;
    if (start > 0) /* otherwise it has just been found in its directory */
        error = stat(path, &status);
    if (error)
        return is_missing(error) ? 0 : error;
    return add_word(path);
}

/* --- Commands -------------------------------------------------------------- */

/* Add a word, or all files that it matches if there are wildcards in it. */
static bool expand_word(const struct pipeline *pipeline, const char *word)
{
    struct pattern pattern = { word, pipeline->unquoted + (word - pipeline->text), strlen(word) };
    size_t first = word_count;
    int error;
    if (has_wildcards(&pattern)) {
        error = find_files(&pattern, 0);
        if (!error && word_count == first) {
            fdprintf(STDERR, "sh: no matches found: %s\n", word);
            return false;
        }
        sort_words(words + first, word_count - first);
    } else {
        error = add_word(word);
    }
    if (error)
        complain("sh", word, error);
    return !error;
}

static bool expand_command(const struct pipeline *pipeline, struct command *command)
{
    size_t first = word_count;
    for (int i = 0; i < command->argc; i++) {
        if (!expand_word(pipeline, command->argv[i]))
            return false;
    }
    command->argc = (int)(word_count - first);
    command->argv = words + first;
    words[word_count++] = NULL;

    for (int i = 0; i < command->redirection_count; i++) {
        struct redirection *redirection = &command->redirections[i];
        first = word_count;
        if (!expand_word(pipeline, redirection->path))
            return false;
        if (word_count - first > 1) {
            fdprintf(STDERR, "sh: %s: more than one file matches\n", redirection->path);
            return false;
        }
        redirection->path = words[first];
        word_count = first; /* only the text is still needed */
    }
    return true;
}

bool expand_wildcards(struct pipeline *pipeline)
{
    word_count = 0;
    text_length = 0;
    for (int i = 0; i < pipeline->count; i++) {
        if (!expand_command(pipeline, &pipeline->commands[i]))
            return false;
    }
    return true;
}
