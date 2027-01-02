#include "browser.h"

/* The process that gets one file for the browser. What to get is its input, and the file goes to
 * the output in parts. */

#define MAX_FORM    0x100000
#define MAX_PICTURE (16u << 20) /* the file, before it is decoded */

static char buffer[0x3000]; /* parts of this size fit into a pipe */

/* For a picture, the file is kept until all of it is there. */
static struct order order;
static struct {
    uint8_t *data;
    size_t length, room;
} file;

#define MAX_COOKIE_TEXT (8u << 20)

/* If the browser does not want the file any more, this process has nothing left to do. */
static void send(enum part_type type, const void *data, size_t length)
{
    struct part part = { type, (uint32_t)length };
    if (write_all(STDOUT, &part, sizeof(part)) != 0 || write_all(STDOUT, data, length) != 0)
        exit(1);
}

static void send_text(enum part_type type, const char *text)
{
    send(type, text, strlen(text));
}

static void send_http_failure(const struct http *http)
{
    if (order.trace) {
        char detail[256];
        snprintf(detail, sizeof(detail), "%s: %s", http->stage, http->problem + http->problem_detail);
        send_text(PART_HTTP_FAILURE, detail);
    }
}

static void send_all(const void *data, size_t size)
{
    for (size_t sent = 0; sent < size; sent += sizeof(buffer))
        send(PART_DATA, (const char *)data + sent, size - sent < sizeof(buffer) ? size - sent
                                                                                 : sizeof(buffer));
}

static void send_picture(void)
{
    struct sink sink;
    const char *problem = picture_decode(file.data, file.length, order.width, order.height, true,
                                         &sink);
    if (problem) {
        send_text(sink.lacks_memory ? PART_NO_MEMORY : PART_PROBLEM, problem);
        return;
    }
    send(PART_PICTURE, &sink.picture, sizeof(sink.picture));
    send_all(sink.pixels, (size_t)sink.picture.stored_width * (size_t)sink.picture.stored_height *
                              sizeof(uint32_t));
    send_all(sink.changes, sink.picture.changes_size);
    send(PART_END, "", 0);
}

static void send_problem(const char *text)
{
    if (order.is_picture && file.length > 0)
        send_picture(); /* a part of it can be better than nothing */
    else
        send_text(PART_PROBLEM, text);
}

/* Use a part of the file. */
static void send_data(const void *data, size_t length)
{
    if (!order.is_picture) {
        send(PART_DATA, data, length);
        return;
    }
    if (file.length + length > file.room) {
        size_t room = file.room ? 2 * file.room : 0x20000;
        while (room < file.length + length) /* one that is in the address comes all at once */
            room *= 2;
        uint8_t *larger = room <= MAX_PICTURE ? memory_get(room, true) : NULL;
        if (!larger) {
            send_text(room <= MAX_PICTURE ? PART_NO_MEMORY : PART_PROBLEM,
                      "The file is too large.");
            exit(1);
        }
        if (file.data)
            memcpy(larger, file.data, file.length);
        free(file.data);
        file.data = larger;
        file.room = room;
    }
    memcpy(file.data + file.length, data, length);
    file.length += length;
}

static void send_end(void)
{
    if (order.is_picture)
        send_picture();
    else
        send(PART_END, "", 0);
}

static bool read_input(void *data, size_t size)
{
    size_t length = 0;
    int64_t count = 1;
    while (length < size && count > 0) {
        count = read(STDIN, (char *)data + length, size - length);
        length += count > 0 ? (size_t)count : 0;
    }
    return length == size;
}

/* --- Files of this computer ------------------------------------------------- */

static bool ends_with(const char *name, const char *end)
{
    size_t length = strlen(name), end_length = strlen(end);
    return length >= end_length &&
           text_is((struct text){ name + length - end_length, end_length }, end);
}

static const char *type_of(const char *path, const char *start, size_t length)
{
    if (ends_with(path, ".html") || ends_with(path, ".htm") || ends_with(path, ".xhtml"))
        return "text/html";
    if (ends_with(path, ".css"))
        return "text/css";
    if (ends_with(path, ".png"))
        return "image/png";
    if (ends_with(path, ".jpg") || ends_with(path, ".jpeg"))
        return "image/jpeg";
    if (ends_with(path, ".gif"))
        return "image/gif";
    if (ends_with(path, ".webp"))
        return "image/webp";
    if (ends_with(path, ".svg"))
        return "image/svg+xml";
    for (size_t i = 0; i < length; i++) {
        if (!start[i])
            return "application/octet-stream";
    }
    return "text/plain";
}

static void fetch_file(char *address)
{
    char message[PATH_MAX + 128];
    for (char *c = address; *c; c++) {
        if (*c == '?' || *c == '#')
            *c = '\0';
    }
    char *path = address + strlen("file://");
    url_decode(path);
    while (*path && *path != '/') /* the name of this computer */
        path++;
    struct file_status status;
    int error = stat(path, &status);
    int fd = error ? error : open(path, O_RDONLY);
    if (!error && status.type == INODE_DIRECTORY)
        error = -EISDIR;
    else if (fd < 0)
        error = fd;
    int64_t count = error ? 0 : read(fd, buffer, sizeof(buffer));
    if (error || count < 0) {
        snprintf(message, sizeof(message), "%s cannot be opened: %s.", path[0] ? path : "/",
                 error_text(error ? error : (int)count));
        send_text(PART_PROBLEM, message);
        return;
    }
    send_text(PART_TYPE, type_of(path, buffer, (size_t)count));
    send_text(PART_STATUS, "200");
    for (; count > 0; count = read(fd, buffer, sizeof(buffer)))
        send_data(buffer, (size_t)count);
    if (count < 0)
        send_problem(error_text((int)count));
    else
        send_end();
}

/* --- Files of web servers --------------------------------------------------- */

static void send_cookie(const char *line)
{
    send_text(PART_COOKIE, line);
}

static void fetch_web(const char *address, const char *page, const char *form, size_t form_length,
                      const struct script_request *script)
{
    static struct http http = { .fd = -1 };
    const struct http_request request = {
        .agent = "browser/1.0",
        .accept = order.is_picture
                      ? "image/webp,image/svg+xml,image/png,image/gif,image/jpeg,*/*;q=0.1"
                      : "text/html,application/xhtml+xml,text/css,text/plain;q=0.9,*/*;q=0.5",
        .form = form,
        .form_length = form_length,
        .form_page = page,
        .may_compress = true,
        .get_cookies = cookies_get,
        .set_cookie = cookies_set,
    };
    cookies_start(page, order.is_part, send_cookie);
    char status[16];
    bool opened = script ? script_http_open(&http, address, page, script)
                         : http_open(&http, address, &request);
    if (!opened) {
        send_http_failure(&http);
        send_text(PART_PROBLEM, http.problem);
        http_close(&http);
        return;
    }
    send_text(PART_ADDRESS, http.address);
    send_text(PART_TYPE, http.type);
    snprintf(status, sizeof(status), "%u", http.status);
    send_text(PART_STATUS, status);
    if (script) {
        send_text(PART_STATUS_TEXT, http.status_text);
        send_text(PART_HEADERS, script_http_headers());
    }
    int64_t count;
    while ((count = http_read(&http, buffer, sizeof(buffer))) > 0)
        send_data(buffer, (size_t)count);
    if (count < 0) {
        send_http_failure(&http);
        send_problem(http.problem);
    } else
        send_end();
    http_close(&http);
}

/* --- Files that are in the address itself ------------------------------------ */

static int base64_value(char c)
{
    if (is_letter(c))
        return c >= 'a' ? c - 'a' + 26 : c - 'A';
    return is_digit(c) ? c - '0' + 52 : c == '+' || c == '-' ? 62 : c == '/' || c == '_' ? 63 : -1;
}

/* Such as data:image/png;base64,iVBOR... */
static void fetch_data(char *address)
{
    char *data = address;
    while (*data && *data != ',')
        data++;
    if (!*data) {
        send_text(PART_PROBLEM, "The address is not valid.");
        return;
    }
    bool is_base64 = text_contains((struct text){ address, (size_t)(data - address) }, ";base64");
    data++;
    url_decode(data);
    send_text(PART_STATUS, "200");
    if (!is_base64) { /* it is the file itself */
        send_data(data, strlen(data));
        send_end();
        return;
    }
    uint8_t *target = (uint8_t *)data;
    uint32_t bits = 0;
    int count = 0;
    for (const char *c = data; *c; c++) {
        int value = base64_value(*c);
        if (value < 0)
            continue;
        bits = bits << 6 | (uint32_t)value;
        count += 6;
        if (count >= 8) {
            count -= 8;
            *target++ = (uint8_t)(bits >> count);
        }
    }
    send_data(data, (size_t)(target - (uint8_t *)data));
    send_end();
}

/* Read a text of this length that follows. Returns NULL if that is not possible. */
static char *read_text(size_t length)
{
    char *text = malloc(length + 1);
    if (!text || !read_input(text, length))
        return NULL;
    text[length] = '\0';
    return text;
}

int fetch(void)
{
    if (!read_input(&order, sizeof(order)) || order.form_length > MAX_FORM ||
        order.method_length > SCRIPT_METHOD_MAX || order.headers_length > SCRIPT_HEADERS_MAX ||
        order.page_length >= URL_SIZE || order.cookies_length > MAX_COOKIE_TEXT ||
        order.address_length > (order.is_picture ? MAX_PICTURE : URL_SIZE - 1))
        return 1;
    char *address = read_text(order.address_length), *page = NULL, *cookies = NULL;
    if (address)
        page = read_text(order.page_length);
    if (page)
        cookies = read_text(order.cookies_length);
    if (!cookies)
        return 1;
    cookies_read(cookies);
    free(cookies);
    char *form = NULL;
    if (order.has_form) {
        form = read_text(order.form_length);
        if (!form) {
            send_text(PART_PROBLEM, "There is not enough memory to send the form.");
            return 1;
        }
    }
    if (order.method_length) {
        char *method = read_text(order.method_length), *headers = read_text(order.headers_length);
        if (!method || !headers || strlen(method) != order.method_length ||
            strlen(headers) != order.headers_length) {
            send_text(PART_PROBLEM, "Invalid script request fields.");
            return 1;
        }
        const struct script_request request = { method, headers, form, order.form_length,
                                                order.request_flags };
        fetch_web(address, page, NULL, 0, &request);
    } else if (order.is_picture && strncmp(address, "data:", 5) == 0)
        fetch_data(address);
    else if (url_has_scheme(address, "file"))
        fetch_file(address);
    else
        fetch_web(address, page, form, order.form_length, NULL);
    return 0;
}
