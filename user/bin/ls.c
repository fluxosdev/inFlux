#include <influx.h>

/* ls [-a] [-l] [path...]: list directories, sorted by name. -a includes names that start with
 * a dot, and -l gives one line per entry with its type and size. */

struct entry {
    const char *name;
    enum inode_type type;
    uint64_t size;
};

/* Should a directory have more than this, it is listed in several sorted parts. */
#define MAX_ENTRIES 1024
static struct entry entries[MAX_ENTRIES];
static size_t entry_count;
static char names[64 * 1024];
static size_t names_length;

static bool all, long_format;
static int screen_width; /* 0 if the output is not the screen */
static int status;

static void sort_entries(void)
{
    for (size_t i = 1; i < entry_count; i++) {
        struct entry entry = entries[i];
        size_t at = i;
        for (; at > 0 && strcmp(entries[at - 1].name, entry.name) > 0; at--)
            entries[at] = entries[at - 1];
        entries[at] = entry;
    }
}

/* Print a name, and then blanks up to the given width. */
static void print_name(const struct entry *entry, int width)
{
    if (screen_width && entry->type == INODE_DIRECTORY)
        printf("\e[1;34m%s\e[0m", entry->name);
    else
        printf("%s", entry->name);
    int gap = width - (int)strlen(entry->name);
    if (gap > 0)
        printf("%*s", gap, "");
}

static void print_columns(void)
{
    size_t width = 0;
    for (size_t i = 0; i < entry_count; i++) {
        if (strlen(entries[i].name) > width)
            width = strlen(entries[i].name);
    }
    width += 2; /* the gap */
    size_t columns = ((size_t)screen_width + 1) / width; /* the last one needs no gap */
    if (columns == 0)
        columns = 1;
    size_t rows = (entry_count + columns - 1) / columns;
    for (size_t row = 0; row < rows; row++) {
        for (size_t i = row; i < entry_count; i += rows)
            print_name(&entries[i], i + rows < entry_count ? (int)width : 0);
        printf("\n");
    }
}

static void print_entries(void)
{
    sort_entries();
    if (screen_width && !long_format) {
        print_columns();
    } else {
        for (size_t i = 0; i < entry_count; i++) {
            if (long_format)
                printf("%c %10lu ", entries[i].type == INODE_DIRECTORY ? 'd' : '-',
                       entries[i].size);
            print_name(&entries[i], 0);
            printf("\n");
        }
    }
    entry_count = 0;
    names_length = 0;
}

static void add_entry(const char *name, enum inode_type type, uint64_t size)
{
    size_t name_size = strlen(name) + 1;
    if (entry_count == MAX_ENTRIES || name_size > sizeof(names) - names_length)
        print_entries();
    memcpy(names + names_length, name, name_size);
    entries[entry_count++] = (struct entry){ names + names_length, type, size };
    names_length += name_size;
}

static void list_directory(const char *path)
{
    int fd = open(path, O_RDONLY);
    int result = fd;
    if (fd >= 0) {
        struct directory_entry entry;
        while ((result = read_directory(fd, &entry)) == 1) {
            if (all || entry.name[0] != '.')
                add_entry(entry.name, entry.type, entry.size);
        }
        close(fd);
    }
    print_entries();
    if (result < 0) {
        complain("ls", path, result);
        status = 1;
    }
}

/* What is not a directory comes first, all in one list. */
static void list_files(int count, char **paths)
{
    for (int i = 0; i < count; i++) {
        struct file_status file;
        int error = stat(paths[i], &file);
        if (error) {
            complain("ls", paths[i], error);
            status = 1;
            paths[i] = NULL;
        } else if (file.type != INODE_DIRECTORY) {
            add_entry(paths[i], file.type, file.size);
            paths[i] = NULL;
        }
    }
}

int main(int argc, char **argv)
{
    int first = 1;
    for (; first < argc && argv[first][0] == '-' && argv[first][1]; first++) {
        for (const char *option = argv[first] + 1; *option; option++) {
            if (*option == 'a') {
                all = true;
            } else if (*option == 'l') {
                long_format = true;
            } else {
                fdprintf(STDERR, "usage: ls [-a] [-l] [path...]\n");
                return 2;
            }
        }
    }

    struct console_info console;
    if (console_info(STDOUT, &console) == 0)
        screen_width = console.columns;

    if (first == argc) {
        list_directory(".");
        return status;
    }
    list_files(argc - first, argv + first);
    bool separate = entry_count > 0;
    print_entries();
    for (int i = first; i < argc; i++) {
        if (!argv[i])
            continue;
        if (separate)
            printf("\n");
        if (argc - first > 1)
            printf("%s:\n", argv[i]);
        list_directory(argv[i]);
        separate = true;
    }
    return status;
}
