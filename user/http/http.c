#include <http.h>
#include <inflate.h>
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
    http->problem_detail = (size_t)snprintf(http->problem, sizeof(http->problem), "%.300s: ", subject);
    snprintf(http->problem + http->problem_detail, sizeof(http->problem) - http->problem_detail,
             "%s", message);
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
static const char *parse_host(const char *address, char host[256], uint32_t *port)
{
    bool is_encrypted = url_has_scheme(address, "https");
    if (!is_encrypted && !url_has_scheme(address, "http"))
        return NULL;
    const char *start = address + (is_encrypted ? strlen("https:") : strlen("http:"));
    if (start[0] != '/' || start[1] != '/')
        return NULL;
    start += 2;
    size_t length = 0;
    for (char c; (c = to_lower(start[length])) != '\0'; length++) {
        if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '.' && c != '-' && c != '_')
            break;
    }
    const char *rest = start + length;
    *port = is_encrypted ? HTTPS_PORT : HTTP_PORT;
    bool is_valid = length > 0 && length < 256;
    if (*rest == ':') {
        char text[8];
        size_t digits = 0;
        for (rest++; *rest >= '0' && *rest <= '9' && digits + 1 < sizeof(text); rest++)
            text[digits++] = *rest;
        text[digits] = '\0';
        is_valid = is_valid && digits > 0 && parse_number(text, 65535, port) && *port > 0;
    }
    if (!is_valid || *rest != '/')
        return NULL;
    for (size_t i = 0; i < length; i++)
        host[i] = to_lower(start[i]);
    host[length] = '\0';
    return rest;
}

bool http_origin(const char *address, char origin[URL_SIZE], uint32_t *port)
{
    char host[256], suffix[8] = "";
    uint32_t number;
    if (!parse_host(address, host, &number))
        return false;
    bool https = url_has_scheme(address, "https");
    if (number != (https ? HTTPS_PORT : HTTP_PORT))
        snprintf(suffix, sizeof(suffix), ":%u", number);
    snprintf(origin, URL_SIZE, "%s://%s%s", https ? "https" : "http", host, suffix);
    if (port)
        *port = number;
    return true;
}

static bool connect_to(struct http *http, uint32_t port)
{
    struct network_address remote = { .port = port };
    http->stage = "dns";
    int error = find_address(http->host, &remote.address);
    if (error)
        return fail(http, http->host, error_text(error == -ENOENT ? -EHOSTUNREACH : error));
    http->stage = "tcp";
    http->fd = open_socket(SOCKET_TCP);
    if (http->fd < 0)
        return fail(http, "socket", error_text(http->fd));
    error = connect_socket(http->fd, &remote);
    if (error)
        return fail(http, http->host, error_text(error));
    if (!url_has_scheme(http->address, "https"))
        return true;
    http->stage = "tls";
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

/* Say which page a form is from. Many servers only take one from a page of their own, and this is how
 * they know. Others are only told the server of that page, and nothing if the page was encrypted
 * and the request is not. */
static void describe_form(const struct http *http, const struct http_request *request, char *text,
                          size_t size)
{
    size_t used = (size_t)snprintf(text, size, "Content-Type: application/x-www-form-urlencoded\r\n"
                                   "Content-Length: %zu\r\n", request->form_length);
    const char *page = request->form_page;
    bool is_encrypted = page && url_has_scheme(page, "https");
    if (!page || (!is_encrypted && !url_has_scheme(page, "http")) ||
        (is_encrypted && !url_has_scheme(http->address, "https")))
        return;
    size_t origin = strlen(is_encrypted ? "https://" : "http://"), length = 0;
    while (page[origin] && page[origin] != '/')
        origin++;
    while (page[length] && page[length] != '#')
        length++;
    bool is_same = strncmp(page, http->address, origin) == 0 && http->address[origin] == '/';
    snprintf(text + used, size - used, "Origin: %.*s\r\nReferer: %.*s%s\r\n", (int)origin, page,
             (int)(is_same ? length : origin), page, is_same ? "" : "/");
}

static bool send_request(struct http *http, const char *path, uint32_t port,
                         const struct http_request *request, bool with_form)
{
    static char text[3 * URL_SIZE + MAX_COOKIES_SENT + 1024], form_text[2 * URL_SIZE + 256];
    static char cookies[MAX_COOKIES_SENT];
    char port_text[8] = "";
    form_text[0] = cookies[0] = '\0';
    if (port != (url_has_scheme(http->address, "https") ? HTTPS_PORT : HTTP_PORT))
        snprintf(port_text, sizeof(port_text), ":%u", port);
    if (with_form)
        describe_form(http, request, form_text, sizeof(form_text));
    else if (request->body || (request->method && strcmp(request->method, "POST") == 0))
        snprintf(form_text, sizeof(form_text), "Content-Length: %zu\r\n", request->body_length);
    if (request->get_cookies)
        request->get_cookies(http->address, with_form, cookies);
    const char *fragment = url_fragment(path); /* that is only for whoever reads the file */
    int path_length = (int)(fragment ? fragment - path - 1 : (long)strlen(path));
    int length = snprintf(text, sizeof(text),
                          "%s %.*s HTTP/1.1\r\nHost: %s%s\r\nUser-Agent: %s\r\n%s%s%s"
                          "Accept-Encoding: %s\r\n%s%s%s%s",
                          request->method ? request->method : with_form ? "POST" : "GET",
                          path_length, path, http->host, port_text, request->agent,
                          request->accept ? "Accept: " : "", request->accept ? request->accept : "",
                          request->accept ? "\r\n" : "",
                          request->may_compress ? "gzip" : "identity", form_text,
                          cookies[0] ? "Cookie: " : "", cookies, cookies[0] ? "\r\n" : "");
    if (length >= (int)sizeof(text))
        return fail(http, http->host, "the request is too long");
    static const char end[] = "Connection: close\r\n\r\n";
    return send(http, text, (size_t)length) &&
           (!request->headers || send(http, request->headers, strlen(request->headers))) &&
           send(http, end, sizeof(end) - 1) &&
           (!with_form || send(http, request->form, request->form_length)) &&
           (!request->body_length || send(http, request->body, request->body_length));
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

const char *http_response_fields(void)
{
    const char *fields = next_line(header);
    return fields ? fields : "";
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

/* The seconds since the start of 1970, as if there always had been the same calendar. */
static int64_t time_in_seconds(const struct date_time *time)
{
    /* Years start in March here, so that the day that is not always there is the last one. */
    int64_t year = time->month > 2 ? time->year : time->year - 1;
    int64_t month = time->month > 2 ? time->month - 3 : time->month + 9;
    int64_t days = 365 * year + year / 4 - year / 100 + year / 400 + (153 * month + 2) / 5 +
                   time->day - 1 - 719468;
    return ((days * 24 + time->hour) * 60 + time->minute) * 60 + time->second;
}

int64_t http_now(void)
{
    struct date_time now;
    return current_time(&now) == 0 ? time_in_seconds(&now) : 0;
}

int64_t http_time(const char *text)
{
    static const char months[] = "janfebmaraprmayjunjulaugsepoctnovdec";
    unsigned numbers[6] = { 0 }; /* hour, minute, second, day, year, month */
    enum { HOUR, MINUTE, SECOND, DAY, YEAR, MONTH };
    bool has_time = false, has_day = false, has_year = false;
    while (*text) { /* there are several ways to write it, but the parts can be told apart */
        unsigned number = 0, digits = 0;
        for (; *text >= '0' && *text <= '9'; text++, digits++)
            number = digits < 4 ? number * 10 + (unsigned)(*text - '0') : number;
        if (digits > 0 && *text == ':' && !has_time) {
            numbers[HOUR] = number;
            for (int i = MINUTE; i <= SECOND && *text == ':'; i++) {
                text++;
                for (number = digits = 0; *text >= '0' && *text <= '9'; text++, digits++)
                    number = digits < 2 ? number * 10 + (unsigned)(*text - '0') : 100;
                numbers[i] = number;
            }
            has_time = true;
        } else if (digits > 0 && digits <= 2 && !has_day) {
            numbers[DAY] = number;
            has_day = true;
        } else if (digits > 0 && !has_year) {
            numbers[YEAR] = digits > 2 ? number : number + (number < 70 ? 2000 : 1900);
            has_year = true;
        } else if (digits == 0) {
            for (unsigned month = 0; month < 12 && !numbers[MONTH]; month++) {
                const char *name = months + 3 * month;
                if (to_lower(text[0]) == name[0] && to_lower(text[1]) == name[1] &&
                    to_lower(text[2]) == name[2])
                    numbers[MONTH] = month + 1;
            }
            bool is_word = false;
            for (char c; (c = to_lower(*text)) >= 'a' && c <= 'z'; text++)
                is_word = true;
            text += !is_word;
        }
    }
    if (!has_time || !has_day || !has_year || !numbers[MONTH] || numbers[DAY] < 1 ||
        numbers[DAY] > 31 || numbers[HOUR] > 23 || numbers[MINUTE] > 59 || numbers[SECOND] > 60 ||
        numbers[YEAR] < 1970 || numbers[YEAR] > 9999)
        return 0;
    return time_in_seconds(&(struct date_time){ numbers[YEAR], numbers[MONTH], numbers[DAY],
                                                numbers[HOUR], numbers[MINUTE], numbers[SECOND] });
}

static void take_cookies(const struct http *http, const struct http_request *request)
{
    static char text[MAX_COOKIE + 1]; /* one that is too long does not fit, which shows */
    int64_t time = 0;
    for (char *line = next_line(header); line; line = next_line(line)) {
        if (get_value(line, "date:", text, sizeof(text)))
            time = http_time(text);
    }
    for (char *line = next_line(header); line; line = next_line(line)) {
        if (get_value(line, "set-cookie:", text, sizeof(text)) && strlen(text) < MAX_COOKIE)
            request->set_cookie(http->address, text, time);
    }
}

/* Get more of a compressed file, for the library that undoes that. */
static bool more_input(void *context, const uint8_t **data, size_t *size);

static bool start_inflating(struct http *http)
{
    http->inflate = malloc(sizeof(*http->inflate));
    if (!http->inflate)
        return fail(http, http->host, error_text(-ENOMEM));
    http->is_inflating = false;
    inflate_start(http->inflate, more_input, http);
    return true;
}

/* `location` is where the file is instead, or an empty string. */
static bool read_answer(struct http *http, const struct http_request *request)
{
    bool is_compressed = false;
    do { /* there can be others first, which are not the real answer yet */
        if (!read_header(http))
            return false;
        const char *status = header;
        while (*status && *status != ' ' && *status != '\n')
            status++;
        char code[4];
        snprintf(code, sizeof(code), "%s", *status == ' ' ? status + 1 : "");
        if (!starts_with(header, "http/") || !parse_number(code, 599, &http->status) || http->status < 100)
            return fail(http, http->host, "this is not a web server");
        http->status_text[0] = '\0';
        if (strlen(status) > 4 && status[4] == ' ')
            get_value(status + 4, "", http->status_text, sizeof(http->status_text));
    } while (http->status / 100 == 1);

    http->left = UNKNOWN_SIZE;
    http->is_chunked = http->is_done = false;
    http->is_first = true;
    http->type[0] = http->location[0] = '\0';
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
            if (request->may_compress && (starts_with(text, "gzip") || starts_with(text, "x-gzip")))
                is_compressed = true;
            else if (text[0] && !starts_with(text, "identity"))
                return fail(http, http->host,
                            "the server has compressed the file in a way that is not supported");
        } else {
            get_value(line, "content-type:", http->type, sizeof(http->type));
            get_value(line, "location:", http->location, sizeof(http->location));
        }
    }
    if ((request->method && strcmp(request->method, "HEAD") == 0) ||
        http->status == 204 || http->status == 205 || http->status == 304) {
        http->is_chunked = false;
        http->left = 0;
    } else if (http->is_chunked)
        http->left = 0;
    if (request->set_cookie)
        take_cookies(http, request);
    /* If there is no file at all, it is not a compressed one either. */
    return !is_compressed || (http->left == 0 && !http->is_chunked) || start_inflating(http);
}

static void disconnect(struct http *http)
{
    tls_close(http->tls);
    http->tls = NULL;
    if (http->fd >= 0)
        close(http->fd);
    http->fd = -1;
    http->start = http->end = 0;
    free(http->inflate);
    http->inflate = NULL;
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
    http->fd = -1;
    http->tls = NULL;
    http->inflate = NULL;
    http->start = http->end = 0;
    http->problem[0] = http->host[0] = http->address[0] = '\0';
    http->is_done = true;
    http->stage = "address";
    if (!url_resolve(NULL, address, http->address))
        return fail(http, address, "not a valid address");
    bool with_form = request->form;
    for (int redirects = 0;; redirects++) {
        uint32_t port;
        http->stage = "address";
        const char *path = parse_host(http->address, http->host, &port);
        if (!path)
            return fail(http, http->address, "not a valid HTTP address");
        if (!connect_to(http, port))
            return false;
        http->stage = "request";
        if (!send_request(http, path, port, request, with_form))
            return false;
        http->stage = "response-headers";
        if (!read_answer(http, request))
            return false;
        http->stage = "response-body";
        if (request->no_redirects || http->status / 100 != 3 || !http->location[0])
            return true;
        http->stage = "redirect";
        if (redirects == MAX_REDIRECTS)
            return fail(http, address, "redirected too often");
        disconnect(http);
        if (http->status != 307 && http->status != 308)
            with_form = false; /* it has been sent, and the answer is somewhere else */
        if (!follow(http, http->location))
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

/* Go on in the file as the server sends it, until there is something in the input. Returns how much of
 * that belongs to the file, 0 at its end, or -1 if there is a problem. */
static int64_t find_input(struct http *http)
{
    static const char message[] = "the connection ended before the file was complete";
    if (http->left == 0 && !http->is_chunked)
        http->is_done = true;
    if (!http->is_done && http->left == 0 && !start_part(http)) {
        fail_at_end(http, message);
        return -1;
    }
    if (http->is_done)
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
    return (int64_t)(count > http->left ? http->left : count);
}

static void skip_input(struct http *http, size_t count)
{
    http->start += count;
    if (http->left != UNKNOWN_SIZE)
        http->left -= count;
}

static bool more_input(void *context, const uint8_t **data, size_t *size)
{
    struct http *http = context;
    int64_t count = find_input(http);
    if (count <= 0)
        return false;
    *data = (const uint8_t *)http->input + http->start; /* it stays there until the next call */
    *size = (size_t)count;
    skip_input(http, *size);
    return true;
}

static int64_t read_compressed(struct http *http, void *buffer, size_t size)
{
    struct inflate *inflate = http->inflate;
    if (!http->is_inflating && !inflate_skip_gzip_header(inflate)) {
        if (http->is_done && !inflate->at)
            return 0; /* there is nothing at all */
        fail_at_end(http, "the server has sent a compressed file that is broken");
        return -1;
    }
    http->is_inflating = true;
    size_t count = inflate_read(inflate, buffer, size);
    if (count > 0 || inflate_is_done(inflate))
        return (int64_t)count;
    fail_at_end(http, http->is_done ? "the compressed file is not complete"
                                    : "the server has sent a compressed file that is broken");
    return -1;
}

int64_t http_read(struct http *http, void *buffer, size_t size)
{
    if (size == 0)
        return 0;
    if (http->inflate)
        return read_compressed(http, buffer, size);
    int64_t count = find_input(http);
    if (count <= 0)
        return count;
    if ((size_t)count > size)
        count = (int64_t)size;
    memcpy(buffer, http->input + http->start, (size_t)count);
    skip_input(http, (size_t)count);
    return count;
}

void http_close(struct http *http)
{
    disconnect(http);
}
