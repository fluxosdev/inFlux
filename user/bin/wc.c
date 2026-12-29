#include <influx.h>

/* wc [file...]: count the lines, words and bytes of files, or of the input. */

struct counts {
    uint64_t lines, words, bytes;
};

static struct counts total;
static bool show_names;

static void print(const struct counts *counts, const char *name)
{
    printf("%7lu %7lu %7lu%s%s\n", counts->lines, counts->words, counts->bytes,
           show_names ? " " : "", show_names ? name : "");
}

static bool count_file(int fd, const char *name)
{
    static char buffer[16 * 1024];
    struct counts counts = { 0 };
    bool in_word = false;
    int64_t size;
    while ((size = read(fd, buffer, sizeof(buffer))) > 0) {
        for (int64_t i = 0; i < size; i++) {
            char c = buffer[i];
            bool blank = c == ' ' || (c >= '\t' && c <= '\r');
            counts.words += !blank && !in_word;
            in_word = !blank;
            counts.lines += c == '\n';
        }
        counts.bytes += (uint64_t)size;
    }
    if (size < 0) {
        complain("wc", name, (int)size);
        return false;
    }
    print(&counts, name);
    total.lines += counts.lines;
    total.words += counts.words;
    total.bytes += counts.bytes;
    return true;
}

int main(int argc, char **argv)
{
    show_names = argc > 1;
    bool ok = process_files("wc", argv + 1, count_file);
    if (argc > 2)
        print(&total, "total");
    return ok ? 0 : 1;
}
