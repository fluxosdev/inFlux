#include <influx.h>

/* sleep seconds: wait, also for parts of a second, such as 0.25. */

/* Convert to milliseconds. Returns false if the text is not a number. */
static bool parse_time(const char *text, uint64_t *milliseconds)
{
    const uint64_t limit = 1ul << 40;
    uint64_t value = 0;
    bool any = false;
    for (; *text >= '0' && *text <= '9'; text++) {
        any = true;
        value = value * 10 + (uint64_t)(*text - '0');
        if (value > limit)
            value = limit;
    }
    value *= 1000;
    if (*text == '.') {
        text++;
        for (uint64_t unit = 100; *text >= '0' && *text <= '9'; text++, unit /= 10) {
            any = true;
            value += unit * (uint64_t)(*text - '0');
        }
    }
    *milliseconds = value;
    return any && !*text;
}

int main(int argc, char **argv)
{
    uint64_t milliseconds;
    if (argc != 2 || !parse_time(argv[1], &milliseconds)) {
        fdprintf(STDERR, "usage: sleep seconds\n");
        return 2;
    }
    sleep(milliseconds);
    return 0;
}
