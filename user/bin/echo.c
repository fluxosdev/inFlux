#include <influx.h>

/* echo [-n] [text...]: print the arguments, and a newline unless told not to. */

int main(int argc, char **argv)
{
    int first = 1;
    bool newline = true;
    if (argc > 1 && strcmp(argv[1], "-n") == 0) {
        newline = false;
        first = 2;
    }

    static char text[MAX_ARGUMENT_BYTES + 1];
    size_t length = 0;
    for (int i = first; i < argc; i++) {
        if (i > first)
            text[length++] = ' ';
        size_t size = strlen(argv[i]);
        memcpy(text + length, argv[i], size);
        length += size;
    }
    if (newline)
        text[length++] = '\n';

    int error = write_output(text, length);
    if (error)
        complain("echo", "output", error);
    return error ? 1 : 0;
}
