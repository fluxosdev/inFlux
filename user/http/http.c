#include <http.h>
#include <network.h>
#include <tls.h>

#define HTTP_PORT     80
#define HTTPS_PORT    443
#define HEADER_SIZE   32768
#define MAX_REDIRECTS 10
#define UNKNOWN_SIZE  UINT64_MAX

static char header[HEADER_SIZE + 1];

/* Describe a problem. Returns false, so that the caller can do the same. */
static bool fail(struct http *http, const char *subject, const char *message)
{
    snprintf(http->problem, sizeof(http->problem), "%.300s: %s", subject, message);
    return false;
}

static char to_lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 'a' - 'A') : c;
}

/* Whether a text starts with another one, which is in lower case. */
static bool starts_with(const char *text, const char *start)
{
    while (*start && to_lower(*text) == *start) {
        text++;
        start++;
    }
    return !*start;
}

/* --- The connection -------------------------------------------------------- */

/* Read the host and the port. Returns where the path starts, or NULL if there is a problem. */
static const char *parse_host(struct http *http, uint32_t *port)
{
    const char *address = http->address;
    bool is_encrypted = url_has_scheme(address, "https");
    if (!is_encrypted && !url_has_scheme(address, "http")) {
        fail(http, address, "only http:// and https:// are possible");
        return NULL;
    }
    const char *start = address + (is_encrypted ? strlen("https://") : strlen("http://"));
    size_t length = 0;
    for (char c; (c = to_lower(start[length])) != '\0'; length++) {
        if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '.' && c != '-' && c != '_')
            break;
    }
    const char *rest = start + length;
    *port = is_encrypted ? HTTPS_PORT : HTTP_PORT;
    bool is_valid = length > 0 && length < sizeof(http->host);
    if (*rest == ':') {
        char text[8];
        size_t digits = 0;
        for (rest++; *rest >= '0' && *rest <= '9' && digits + 1 < sizeof(text); rest++)
            text[digits++] = *rest;
        text[digits] = '\0';
        if (digits > 0)
            is_valid = is_valid && parse_number(text, 65535, port) && *port > 0;
    }
    if (!is_valid || *rest != '/') {
        fail(http, address, "not a valid address");
        return NULL;
    }
    memcpy(http->host, start, length);
    http->host[length] = '\0';
    return rest;
}

static bool connect_to(struct http *http, uint32_t port)
{
    struct network_address remote = { .port = port };
    int error = find_address(http->host, &remote.address);
    if (error)
        return fail(http, http->host, error_text(error == -ENOENT ? -EHOSTUNREACH : error));
    http->fd = open_socket(SOCKET_TCP);
    if (http->fd < 0)
        return fail(http, "socket", error_text(http->fd));
    error = connect_socket(http->fd, &remote);
    if (error)
        return fail(http, http->host, error_text(error));
    if (!url_has_scheme(http->address, "https"))
        return true;
    http->tls = tls_connect(http->fd, http->host);
    if (!http->tls)
        return fail(http, http->host, error_text(-ENOMEM));
    return !tls_problem(http->tls) || fail(http, http->host, tls_problem(http->tls));
}

static bool send(struct http *http, const char *data, size_t size)
{
    if (http->tls)
        return tls_write(http->tls, data, size) ||
               fail(http, http->host, tls_problem(http->tls));
    int error = write_all(http->fd, data, size);
    return !error || fail(http, http->host, error_text(error));
}

static bool send_request(struct http *http, const char *path, uint32_t port,
                         const struct http_request *request, bool with_form)
{
    static char text[URL_SIZE + 1024];
    char port_text[8] = "", form_text[128] = "";
    if (port != (url_has_scheme(http->address, "https") ? HTTPS_PORT : HTTP_PORT))
        snprintf(port_text, sizeof(port_text), ":%u", port);
    if (with_form)
        snprintf(form_text, sizeof(form_text),
                 "Content-Type: application/x-www-form-urlencoded\r\nContent-Length: %zu\r\n",
                 request->form_length);
    const char *fragment = url_fragment(path); /* that is only for whoever reads the file */
    int path_length = (int)(fragment ? fragment - path - 1 : (long)strlen(path));
    int length = snprintf(text, sizeof(text),
                          "%s %.*s HTTP/1.1\r\nHost: %s%s\r\nUser-Agent: %s\r\nAccept: %s\r\n"
                          "Accept-Encoding: identity\r\n%sConnection: close\r\n\r\n",
                          with_form ? "POST" : "GET", path_length, path, http->host, port_text,
                          request->agent, request->accept, form_text);
    if (length >= (int)sizeof(text))
        return fail(http, http->host, "the request is too long");
    return send(http, text, (size_t)length) &&
           (!with_form || send(http, request->form, request->form_length));
}

/* Wait until there is something to read. Returns false at the end of the connection, or if there is
 * a problem. */
static bool fill_input(struct http *http)
{
    if (http->start < http->end)
        return true;
    int64_t count = http->tls ? tls_read(http->tls, http->input, sizeof(http->input))
                              : read(http->fd, http->input, sizeof(http->input));
    http->start = 0;
    http->end = count > 0 ? (size_t)count : 0;
    if (count < 0)
        fail(http, http->host, http->tls ? tls_problem(http->tls) : error_text((int)count));
    return count > 0;
}

/* The connection has ended too early, maybe because of another problem. */
static bool fail_at_end(struct http *http, const char *message)
{
    return http->problem[0] ? false : fail(http, http->host, message);
}

/* --- The answer ------------------------------------------------------------ */

/* The start of the line after the one at `line`, or NULL if that is not complete. */
static char *next_line(char *line)
{
    while (*line && *line != '\n')
        line++;
    return *line ? line + 1 : NULL;
}

/* Whether the last line of the header is empty, which is how it ends. */
static bool is_header_complete(size_t length)
{
    return length == 1 || header[length - 2] == '\n' ||
           (header[length - 2] == '\r' && (length == 2 || header[length - 3] == '\n'));
}

/* If a line of the header has this name, which is in lower case and ends with a colon, get its
 * value without blanks around it. */
static bool get_value(const char *line, const char *name, char *value, size_t size)
{
    if (!starts_with(line, name))
        return false;
    line += strlen(name);
    while (*line == ' ' || *line == '\t')
        line++;
    size_t length = 0;
    while (line[length] && line[length] != '\r' && line[length] != '\n')
        length++;
    while (length > 0 && line[length - 1] == ' ')
        length--;
    snprintf(value, size, "%.*s", (int)length, line);
    return true;
}

static uint64_t parse_size(const char *text)
{
    uint64_t size = 0;
    if (!*text)
        return UNKNOWN_SIZE;
    for (; *text >= '0' && *text <= '9' && size < UNKNOWN_SIZE / 100; text++)
        size = size * 10 + (uint64_t)(*text - '0');
    return *text ? UNKNOWN_SIZE : size;
}

/* Read the header of the answer. What follows it stays in the input. */
static bool read_header(struct http *http)
{
    size_t length = 0;
    header[0] = '\0';
    do {
        if (length == HEADER_SIZE)
            return fail(http, http->host, "the answer is too long");
        if (!fill_input(http))
            return fail_at_end(http, "the server has closed the connection without an answer");
        header[length++] = http->input[http->start++];
        header[length] = '\0';
    } while (header[length - 1] != '\n' || !is_header_complete(length));
    return true;
}

/* `location` is where the file is instead, or an empty string. */
static bool read_answer(struct http *http, char location[URL_SIZE])
{
    do { /* there can be others first, which are not the real answer yet */
        if (!read_header(http))
            return false;
        const char *status = header;
        while (*status && *status != ' ' && *status != '\n')
            status++;
        char code[4];
        snprintf(code, sizeof(code), "%s", *status == ' ' ? status + 1 : "");
        if (!starts_with(header, "http/") || !parse_number(code, 999, &http->status))
            return fail(http, http->host, "this is not a web server");
    } while (http->status / 100 == 1);

    http->left = UNKNOWN_SIZE;
    http->is_chunked = http->is_done = false;
    http->is_first = true;
    http->type[0] = location[0] = '\0';
    for (char *line = next_line(header); line; line = next_line(line)) {
        char text[24];
        if (get_value(line, "content-length:", text, sizeof(text))) {
            http->left = parse_size(text);
        } else if (get_value(line, "transfer-encoding:", text, sizeof(text))) {
            if (!starts_with(text, "chunked") || strlen(text) != strlen("chunked"))
                return fail(http, http->host,
                            "the server sends the file in a way that is not supported");
            http->is_chunked = true;
        } else if (get_value(line, "content-encoding:", text, sizeof(text))) {
            if (text[0] && !starts_with(text, "identity"))
                return fail(http, http->host,
                            "the server has compressed the file, which is not supported");
        } else {
            get_value(line, "content-type:", http->type, sizeof(http->type));
            get_value(line, "location:", location, URL_SIZE);
        }
    }
    if (http->is_chunked)
        http->left = 0;
    else if (http->status == 204 || http->status == 304)
        http->left = 0;
    return true;
}

static void disconnect(struct http *http)
{
    tls_close(http->tls);
    http->tls = NULL;
    if (http->fd >= 0)
        close(http->fd);
    http->fd = -1;
    http->start = http->end = 0;
}

/* Go to where a server has sent us. */
static bool follow(struct http *http, const char *location)
{
    bool was_encrypted = url_has_scheme(http->address, "https");
    if (!url_resolve(http->address, location, http->address))
        return fail(http, location, "the server sends us there, but that is no valid address");
    /* Whoever asked for encryption should not lose it without knowing. */
    if (was_encrypted && url_has_scheme(http->address, "http"))
        return fail(http, http->address, "the server sends us there, but that is not encrypted");
    return true;
}

bool http_open(struct http *http, const char *address, const struct http_request *request)
{
    static char location[URL_SIZE];
    http->fd = -1;
    http->tls = NULL;
    http->start = http->end = 0;
    http->problem[0] = http->host[0] = http->address[0] = '\0';
    http->is_done = true;
    if (!url_resolve(NULL, address, http->address))
        return fail(http, address, "not a valid address");
    bool with_form = request->form;
    for (int redirects = 0;; redirects++) {
        uint32_t port;
        const char *path = parse_host(http, &port);
        if (!path || !connect_to(http, port) ||
            !send_request(http, path, port, request, with_form) || !read_answer(http, location))
            return false;
        if (http->status / 100 != 3 || !location[0])
            return true;
        if (redirects == MAX_REDIRECTS)
            return fail(http, address, "redirected too often");
        disconnect(http);
        if (http->status != 307 && http->status != 308)
            with_form = false; /* it has been sent, and the answer is somewhere else */
        if (!follow(http, location))
            return false;
    }
}

/* --- The file --------------------------------------------------------------- */

/* Read a line, without its end. Returns false if there is none, or it is too long. */
static bool take_line(struct http *http, char *line, size_t size)
{
    for (size_t length = 0; length < size && fill_input(http);) {
        char c = http->input[http->start++];
        if (c == '\n') {
            line[length > 0 && line[length - 1] == '\r' ? length - 1 : length] = '\0';
            return true;
        }
        line[length++] = c;
    }
    return false;
}

/* Read the size of a part, a hexadecimal number, after which there can be something else. */
static bool parse_part_size(const char *line, uint64_t *size)
{
    int digits = 0;
    *size = 0;
    for (;; line++, digits++) {
        char c = to_lower(*line);
        if (c >= '0' && c <= '9')
            *size = *size << 4 | (uint64_t)(c - '0');
        else if (c >= 'a' && c <= 'f')
            *size = *size << 4 | (uint64_t)(c - 'a' + 10);
        else
            return digits > 0 && digits < 16 && (!c || c == ';' || c == ' ');
    }
}

/* Go to the next part of the file. After the last one there is one without anything. */
static bool start_part(struct http *http)
{
    char line[256];
    if (!http->is_first && (!take_line(http, line, sizeof(line)) || line[0]))
        return false;
    http->is_first = false;
    if (!take_line(http, line, sizeof(line)) || !parse_part_size(line, &http->left))
        return false;
    http->is_done = http->left == 0;
    return true;
}

int64_t http_read(struct http *http, void *buffer, size_t size)
{
    static const char message[] = "the connection ended before the file was complete";
    if (http->left == 0 && !http->is_chunked)
        http->is_done = true;
    if (!http->is_done && http->left == 0 && !start_part(http)) {
        fail_at_end(http, message);
        return -1;
    }
    if (http->is_done || size == 0)
        return 0;
    if (!fill_input(http)) {
        if (!http->problem[0] && http->left == UNKNOWN_SIZE) { /* this is how it ends then */
            http->is_done = true;
            return 0;
        }
        fail_at_end(http, message);
        return -1;
    }
    size_t count = http->end - http->start;
    if (count > size)
        count = size;
    if (count > http->left)
        count = (size_t)http->left;
    memcpy(buffer, http->input + http->start, count);
    http->start += count;
    if (http->left != UNKNOWN_SIZE)
        http->left -= count;
    return (int64_t)count;
}

void http_close(struct http *http)
{
    disconnect(http);
}
