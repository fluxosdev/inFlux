#include <influx.h>

/* grep [-v] text [file...]: print the lines of files, or of the input, that contain a text, or
 * with -v those that do not. The text is taken literally. Exits with 0 if there were any, 1 if
 * not, and 2 after an error. */

#define BUFFER_SIZE (64 * 1024) /* longer lines are treated as several */

static const char *text;
static size_t text_length;
static bool inverted, show_names, found;

static bool contains_text(const char *line, size_t length)
{
    for (; length >= text_length; line++, length--) {
        if (memcmp(line, text, text_length) == 0)
            return true;
    }
    return false;
}

/* The line is followed by a newline, which is not counted in its length. */
static void check_line(const char *line, size_t length, const char *name)
{
    if (contains_text(line, length) == inverted)
        return;
    found = true;
    if (show_names)
        printf("%s:", name);
    int error = write_output(line, length + 1);
    if (error) {
        complain("grep", "output", error);
        exit(2);
    }
}

static bool search(int fd, const char *name)
{
    static char buffer[BUFFER_SIZE + 1]; /* with room for a newline after the last line */
    size_t length = 0;
    int64_t count;
    while ((count = read(fd, buffer + length, sizeof(buffer) - length)) > 0) {
        size_t line = 0, end = length + (size_t)count;
        for (size_t i = length; i < end; i++) {
            if (buffer[i] == '\n') {
                check_line(buffer + line, i - line, name);
                line = i + 1;
            }
        }
        length = end - line;
        memmove(buffer, buffer + line, length);
        /* Look one byte ahead so the newline after an exactly full line
         * is consumed above instead of becoming a second, empty line. */
        if (length > BUFFER_SIZE) {
            char next = buffer[BUFFER_SIZE];
            buffer[BUFFER_SIZE] = '\n';
            check_line(buffer, BUFFER_SIZE, name);
            buffer[0] = next;
            length = 1;
        }
    }
    if (length > 0) {
        buffer[length] = '\n';
        check_line(buffer, length, name);
    }
    if (count < 0)
        complain("grep", name, (int)count);
    return count == 0;
}

int main(int argc, char **argv)
{
    int first = 1;
    if (argc > 1 && strcmp(argv[1], "-v") == 0) {
        inverted = true;
        first = 2;
    }
    if (argc <= first) {
        fdprintf(STDERR, "usage: grep [-v] text [file...]\n");
        return 2;
    }
    text = argv[first];
    text_length = strlen(text);
    show_names = argc > first + 2;
    if (!process_files("grep", argv + first + 1, search))
        return 2;
    return found ? 0 : 1;
}
