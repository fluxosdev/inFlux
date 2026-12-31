#include <http.h>

/*
 * wget [-O file] url
 *
 * Get a file from a web server. It gets the name that it has there, or the one after -O, which can
 * be - for the output. With https:// the connection is encrypted, and the server has to prove who
 * it is.
 */

_Noreturn static void fail(const char *message)
{
    fdprintf(STDERR, "wget: %s\n", message);
    exit(1);
}

_Noreturn static void fail_with(const char *subject, int error)
{
    complain("wget", subject, error);
    exit(1);
}

/* The name for the file, which is the last part of the path. */
static void choose_name(const char *address, char *name, size_t size)
{
    const char *start = address;
    while (*start && *start != ':')
        start++;
    start += *start ? strlen("://") : 0;
    while (*start && *start != '/')
        start++;
    size_t length = 0;
    for (const char *c = start; *c && *c != '?' && *c != '#'; c++) {
        length++;
        if (*c == '/') {
            start = c + 1;
            length = 0;
        }
    }
    snprintf(name, size, "%.*s", (int)length, start);
    if (!name[0] || strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
        strcpy(name, "index.html");
}

/* Copy the file to the output. Returns how many bytes it has. */
static uint64_t copy_contents(struct http *http, int output, const char *name)
{
    static char buffer[MAX_TRANSFER];
    uint64_t total = 0;
    int64_t count;
    while ((count = http_read(http, buffer, sizeof(buffer))) > 0) {
        int error = output == STDOUT ? write_output(buffer, (size_t)count)
                                     : write_all(output, buffer, (size_t)count);
        if (error)
            fail_with(name, error);
        total += (uint64_t)count;
    }
    if (count < 0)
        fail(http->problem);
    return total;
}

int main(int argc, char **argv)
{
    const char *output_name = NULL, *argument = NULL;
    if (argc == 2 && argv[1][0] != '-') {
        argument = argv[1];
    } else if (argc == 4 && strcmp(argv[1], "-O") == 0) {
        output_name = argv[2];
        argument = argv[3];
    } else {
        fdprintf(STDERR, "usage: wget [-O file] url\n");
        return 2;
    }

    static char address[URL_SIZE];
    bool has_scheme = false;
    for (const char *c = argument; *c && *c != '/' && *c != '?'; c++)
        has_scheme |= c[0] == ':' && c[1] == '/' && c[2] == '/';
    if (snprintf(address, sizeof(address), "%s%s", has_scheme ? "" : "http://", argument) >=
        (int)sizeof(address))
        fail("the address is too long");
    char name[NAME_MAX + 1];
    choose_name(address, name, sizeof(name));
    if (!output_name)
        output_name = name;

    static struct http http;
    if (!http_open(&http, address, &(struct http_request){ .agent = "wget", .accept = "*/*" }))
        fail(http.problem);
    if (http.status != 200) {
        fdprintf(STDERR, "wget: %s: the server answers with error %u\n", argument, http.status);
        return 1;
    }

    bool to_output = strcmp(output_name, "-") == 0;
    int output = to_output ? STDOUT : open(output_name, O_WRONLY | O_CREAT | O_TRUNC);
    if (output < 0)
        fail_with(output_name, output);
    uint64_t began = uptime(), size = copy_contents(&http, output, output_name);
    uint64_t time = uptime() - began;
    http_close(&http);
    if (!to_output) {
        char text[24], speed[24];
        format_size(text, sizeof(text), size);
        format_size(speed, sizeof(speed), size * 1000 / (time > 0 ? time : 1));
        printf("%s: %s, %s/s\n", output_name, text, speed);
    }
    return 0;
}
