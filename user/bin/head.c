#include <influx.h>

/* head [-n lines] [file...]: print the first lines, 10 unless told otherwise, of each file or of
 * the input. */

static uint64_t line_limit = 10;

static bool print_start(int fd, const char *name)
{
    static char buffer[4096];
    uint64_t lines = 0;
    int64_t count = 0;
    while (lines < line_limit && (count = read(fd, buffer, sizeof(buffer))) > 0) {
        size_t length = 0;
        while (length < (size_t)count && lines < line_limit)
            lines += buffer[length++] == '\n';
        int error = write_output(buffer, length);
        if (error) {
            complain("head", "output", error);
            exit(1);
        }
    }
    if (count < 0)
        complain("head", name, (int)count);
    return count >= 0;
}

/* Returns false if the text is not a number. */
static bool parse_number(const char *text, uint64_t *number)
{
    *number = 0;
    const char *c = text;
    for (; *c >= '0' && *c <= '9' && c < text + 18; c++)
        *number = *number * 10 + (uint64_t)(*c - '0');
    return c > text && !*c;
}

int main(int argc, char **argv)
{
    char **files = argv + 1;
    if (argc > 1 && strcmp(argv[1], "-n") == 0) {
        if (argc < 3 || !parse_number(argv[2], &line_limit)) {
            fdprintf(STDERR, "usage: head [-n lines] [file...]\n");
            return 2;
        }
        files = argv + 3;
    }
    return process_files("head", files, print_start) ? 0 : 1;
}
