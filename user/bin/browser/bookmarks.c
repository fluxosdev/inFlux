#include "browser.h"

/*
 * The bookmarks are an HTML file, which the browser shows like any other page. So the user can also
 * change it with an editor: here, only the links are looked at, and everything else stays as it is.
 */

#define FILE_NAME "bookmarks.html"
#define MOST_DATA 0x400000

static const char empty_page[] =
    "<!DOCTYPE html>\n"
    "<html lang=\"en\">\n"
    "<meta charset=\"utf-8\">\n"
    "<title>Bookmarks</title>\n"
    "<style>\n"
    "    body { font-family: sans-serif; margin: 2em }\n"
    "    h1 { font-size: 1.4em }\n"
    "    li { margin: 0.4em 0 }\n"
    "    a { color: #055 }\n"
    "</style>\n"
    "<h1>Bookmarks</h1>\n"
    "<p>Ctrl-D adds the page that is shown, or removes it. A link is removed in the menu of the right\n"
    "mouse button.</p>\n"
    "<ul>\n"
    "</ul>\n";

static uint64_t last_version;

static const char *file_path(void)
{
    static char path[PATH_MAX];
    const char *home = home_directory();
    snprintf(path, sizeof(path), "%s/" FILE_NAME, strcmp(home, "/") == 0 ? "" : home);
    return path;
}

void bookmarks_address(char address[URL_SIZE])
{
    snprintf(address, URL_SIZE, "file://%s", file_path());
}

void bookmarks_create(void)
{
    struct file_status status;
    if (stat(file_path(), &status) == -ENOENT)
        file_write(file_path(), empty_page, strlen(empty_page));
}

bool bookmarks_changed(void)
{
    struct file_status status;
    uint64_t version = stat(file_path(), &status) == 0 ? status.version : 0;
    bool is_changed = version != last_version;
    last_version = version;
    return is_changed;
}

/* Returns NULL if it is not there. */
static char *find(char *text, const char *wanted)
{
    size_t length = strlen(wanted);
    for (; *text; text++) {
        if (*text == *wanted && strncmp(text, wanted, length) == 0)
            return text;
    }
    return NULL;
}

/* Find the link to an address. Returns NULL if there is none. */
static char *find_link(char *text, const char *address)
{
    struct output link = { 0 };
    put_text(&link, "<a href=\"");
    put_escaped(&link, address, strlen(address));
    put(&link, "\"", 2);
    char *found = text && link.text && !link.is_partial ? find(text, link.text) : NULL;
    free(link.text);
    return found;
}

bool bookmarks_have(const char *address)
{
    size_t length;
    char *text = file_read(file_path(), MOST_DATA, &length);
    bool is_there = find_link(text, address);
    free(text);
    return is_there;
}

/* The start of the last end of a list, or else the end of the text. */
static size_t find_end(const char *text, size_t length)
{
    static const char tag[] = "</ul>";
    for (size_t at = length; at-- > 0;) {
        if (strncmp(text + at, tag, strlen(tag)) == 0)
            return at;
    }
    return length;
}

/* Read the file to change it. Returns 0 or an error. */
static int read_page(char **text, size_t *length)
{
    struct file_status status;
    bookmarks_create();
    int error = stat(file_path(), &status);
    if (error)
        return error;
    if (status.size > MOST_DATA)
        return -EFBIG;
    *text = file_read(file_path(), MOST_DATA, length);
    if (!*text)
        return -ENOMEM;
    if (*length == status.size)
        return 0;
    free(*text); /* the rest would be lost */
    return -EIO;
}

int bookmarks_add(const char *address, const char *title)
{
    char *text;
    size_t length;
    int error = read_page(&text, &length);
    if (error)
        return error;
    struct output output = { 0 };
    size_t end = find_end(text, length);
    put(&output, text, end);
    put_text(&output, "<li><a href=\"");
    put_escaped(&output, address, strlen(address));
    put_text(&output, "\">");
    put_escaped(&output, title, strlen(title));
    put_text(&output, "</a>\n");
    put(&output, text + end, length - end);
    error = output.is_partial ? -ENOMEM : file_write(file_path(), output.text, output.length);
    free(output.text);
    free(text);
    return error;
}

int bookmarks_remove(const char *address)
{
    static const char item[] = "<li>", close[] = "</a>";
    char *text;
    size_t length;
    int error = read_page(&text, &length);
    if (error)
        return error;
    for (char *link; (link = find_link(text, address));) {
        char *end = find(link, close);
        end = end ? end + strlen(close) : text + length;
        if (link - text >= 4 && strncmp(link - 4, item, 4) == 0)
            link -= 4;
        while (*end == ' ' || *end == '\n')
            end++;
        memmove(link, end, (size_t)(text + length - end) + 1);
        length -= (size_t)(end - link);
    }
    error = file_write(file_path(), text, length);
    free(text);
    return error;
}
