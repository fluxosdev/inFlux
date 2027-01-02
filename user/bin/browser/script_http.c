#include "browser.h"

/* The worker enforces request and response policy before sending anything to page scripts. */
static char response[32769];

static bool fail(struct http *http, const char *problem)
{
    http->stage = "script-request";
    http->problem_detail = 0;
    snprintf(http->problem, sizeof(http->problem), "%s", problem);
    return false;
}

static bool one_of(char c, const char *characters)
{
    for (; *characters; characters++) {
        if (*characters == c)
            return true;
    }
    return false;
}

static bool token_char(char c)
{
    return is_letter(c) || is_digit(c) || one_of(c, "!#$%&'*+-.^_`|~");
}

static bool valid_method(const char *method)
{
    struct text name = { method, strlen(method) };
    if (!name.length || text_is(name, "connect") || text_is(name, "trace") || text_is(name, "track"))
        return false;
    for (; *method; method++) {
        if (!token_char(*method))
            return false;
    }
    return true;
}

static bool prefix(struct text text, const char *prefix)
{
    size_t length = strlen(prefix);
    return length <= text.length && text_is((struct text){ text.start, length }, prefix);
}

static bool in_list(struct text text, const char *const *list, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        if (text_is(text, list[i]))
            return true;
    }
    return false;
}

#define IN_LIST(text, list) in_list(text, list, sizeof(list) / sizeof((list)[0]))

static bool forbidden(struct text name)
{
    static const char *const names[] = {
        "accept-charset", "accept-encoding", "connection", "content-length", "cookie", "cookie2",
        "date", "dnt", "expect", "host", "keep-alive", "origin", "referer", "set-cookie", "te",
        "trailer", "transfer-encoding", "upgrade", "user-agent", "via", "access-control-request-method",
        "access-control-request-headers", "x-http-method", "x-http-method-override", "x-method-override",
    };
    return IN_LIST(name, names) || prefix(name, "proxy-") || prefix(name, "sec-");
}

static bool split_field(struct text line, struct text *name, struct text *value)
{
    *name = text_until(&line, ':');
    if (!name->length || !line.start || line.start == name->start + name->length)
        return false;
    *value = text_trim(line);
    for (size_t i = 0; i < name->length; i++) {
        if (!token_char(name->start[i]))
            return false;
    }
    for (size_t i = 0; i < value->length; i++) {
        unsigned char c = (unsigned char)value->start[i];
        if ((c < ' ' && c != '\t') || c == 127)
            return false;
    }
    return true;
}

static bool safelisted(struct text name, struct text value)
{
    if (value.length > 128)
        return false;
    if (text_is(name, "range")) {
        const char *end = value.start + value.length;
        if (!prefix(value, "bytes="))
            return false;
        const char *at = value.start + 6, *first = at;
        while (at < end && is_digit(*at))
            at++;
        if (at == first || at == end || *at++ != '-')
            return false;
        while (at < end && is_digit(*at))
            at++;
        return at == end;
    }
    if (text_is(name, "accept-language") || text_is(name, "content-language")) {
        for (size_t i = 0; i < value.length; i++) {
            char c = value.start[i];
            if (!is_letter(c) && !is_digit(c) && !one_of(c, " *,-.;="))
                return false;
        }
        return true;
    }
    if (!text_is(name, "accept") && !text_is(name, "content-type"))
        return false;
    for (size_t i = 0; i < value.length; i++) {
        if (one_of(value.start[i], "\"():<>?@[\\]{}"))
            return false;
    }
    if (text_is(name, "accept"))
        return true;
    static const char *const types[] = {
        "application/x-www-form-urlencoded", "multipart/form-data", "text/plain",
    };
    return IN_LIST(text_trim(text_until(&value, ';')), types);
}

/* Each line is validated here even when it came from the browser's JavaScript library. */
static bool request_fields(const char *headers, char *wire, char *unsafe, bool drop_body)
{
    struct text rest = { headers, strlen(headers) };
    size_t used = 0, names = 0, safe_bytes = 0;
    if (rest.length > SCRIPT_HEADERS_MAX)
        return false;
    for (struct text copy = rest; copy.length;) {
        struct text name, value;
        if (!split_field(text_until(&copy, '\n'), &name, &value) || forbidden(name))
            return false;
        if (safelisted(name, value))
            safe_bytes += value.length;
    }
    static const char *const body_fields[] = {
        "content-type", "content-encoding", "content-language", "content-location",
    };
    while (rest.length) {
        struct text name, value;
        if (!split_field(text_until(&rest, '\n'), &name, &value))
            return false;
        if (drop_body && IN_LIST(name, body_fields))
            continue;
        if (used + name.length + value.length + 4 >= 2 * SCRIPT_HEADERS_MAX)
            return false;
        used += (size_t)snprintf(wire + used, 2 * SCRIPT_HEADERS_MAX - used, "%.*s: %.*s\r\n",
                                 (int)name.length, name.start, (int)value.length, value.start);
        if (!safelisted(name, value) || safe_bytes > 1024) {
            if (names + name.length + 1 >= SCRIPT_HEADERS_MAX)
                return false;
            if (names)
                unsafe[names++] = ',';
            for (size_t i = 0; i < name.length; i++)
                unsafe[names++] = to_lower(name.start[i]);
        }
    }
    wire[used] = unsafe[names] = '\0';
    return true;
}

static struct text field_value(const char *wanted)
{
    const char *fields = http_response_fields();
    struct text rest = { fields, strlen(fields) }, found = { "", 0 };
    bool seen = false;
    while (rest.length) {
        struct text name, value;
        if (!split_field(text_until(&rest, '\n'), &name, &value) || !text_is(name, wanted))
            continue;
        if (seen)
            return (struct text){ "", 0 }; /* ambiguous policy fields are rejected */
        seen = true;
        found = value;
    }
    return found;
}

static bool list_allows(struct text list, struct text name, bool case_sensitive, bool wildcard)
{
    while (list.length) {
        struct text item = text_trim(text_until(&list, ','));
        if (wildcard && text_is(item, "*"))
            return true;
        if (item.length != name.length)
            continue;
        size_t i = 0;
        while (i < item.length && (case_sensitive ? item.start[i] == name.start[i]
            : to_lower(item.start[i]) == to_lower(name.start[i])))
            i++;
        if (i == item.length)
            return true;
    }
    return false;
}

static bool allow_origin(const char *origin)
{
    struct text value = field_value("access-control-allow-origin");
    return text_is(value, "*") || (strlen(origin) == value.length &&
                                    memcmp(origin, value.start, value.length) == 0);
}

static bool preflight(struct http *http, const char *address, const char *origin,
                      const char *method, const char *unsafe)
{
    static char fields[SCRIPT_HEADERS_MAX + URL_SIZE + 128];
    snprintf(fields, sizeof(fields), "Origin: %s\r\nAccess-Control-Request-Method: %s\r\n%s%s%s",
             origin, method, *unsafe ? "Access-Control-Request-Headers: " : "", unsafe,
             *unsafe ? "\r\n" : "");
    struct http_request request = { .agent = "browser/1.0", .accept = "*/*", .method = "OPTIONS",
                                    .headers = fields, .no_redirects = true, .may_compress = true };
    if (!http_open(http, address, &request))
        return false;
    if (http->status / 100 != 2 || !allow_origin(origin))
        return fail(http, "CORS preflight origin denied");
    if (strcmp(method, "GET") != 0 && strcmp(method, "HEAD") != 0 && strcmp(method, "POST") != 0 &&
        !list_allows(field_value("access-control-allow-methods"),
                     (struct text){ method, strlen(method) }, true, true))
        return fail(http, "CORS preflight method denied");
    struct text rest = { unsafe, strlen(unsafe) }, allowed = field_value("access-control-allow-headers");
    while (rest.length) {
        struct text name = text_until(&rest, ',');
        if (!list_allows(allowed, name, false, !text_is(name, "authorization")))
            return fail(http, "CORS preflight header denied");
    }
    http_close(http);
    return true;
}

static void filter_response(bool cross_origin)
{
    static const char *const simple[] = {
        "cache-control", "content-language", "content-length", "content-type", "expires",
        "last-modified", "pragma",
    };
    struct text exposed = field_value("access-control-expose-headers");
    const char *fields = http_response_fields();
    struct text rest = { fields, strlen(fields) };
    size_t used = 0;
    while (rest.length) {
        struct text name, value;
        if (!split_field(text_until(&rest, '\n'), &name, &value) ||
            text_is(name, "set-cookie") || text_is(name, "set-cookie2"))
            continue;
        if (cross_origin && !IN_LIST(name, simple) && !list_allows(exposed, name, false, true))
            continue;
        if (used + name.length + value.length + 3 >= sizeof(response))
            break;
        for (size_t i = 0; i < name.length; i++)
            response[used++] = to_lower(name.start[i]);
        used += (size_t)snprintf(response + used, sizeof(response) - used, ": %.*s\n",
                                 (int)value.length, value.start);
    }
    response[used] = '\0';
}

static bool blocked_port(uint32_t port)
{
    static const uint16_t ports[] = {
        1, 7, 9, 11, 13, 15, 17, 19, 20, 21, 22, 23, 25, 37, 42, 43, 53, 69, 77, 79,
        87, 95, 101, 102, 103, 104, 109, 110, 111, 113, 115, 117, 119, 123, 135, 137, 139,
        143, 161, 179, 389, 427, 465, 512, 513, 514, 515, 526, 530, 531, 532, 540, 548,
        554, 556, 563, 587, 601, 636, 989, 990, 993, 995, 1719, 1720, 1723, 2049, 3659,
        4045, 4190, 5060, 5061, 6000, 6566, 6665, 6666, 6667, 6668, 6669, 6697, 10080,
    };
    for (size_t i = 0; i < sizeof(ports) / sizeof(ports[0]); i++) {
        if (port == ports[i])
            return true;
    }
    return false;
}

bool script_http_open(struct http *http, const char *address, const char *page,
                      const struct script_request *script)
{
    static char wire[2 * SCRIPT_HEADERS_MAX + URL_SIZE + 32], unsafe[SCRIPT_HEADERS_MAX];
    char origin[URL_SIZE], target[URL_SIZE], current[URL_SIZE], next[URL_SIZE];
    uint32_t port;
    if (!http_origin(page, origin, NULL) || !url_resolve(NULL, address, current) ||
        !http_origin(current, target, &port) || blocked_port(port))
        return fail(http, "unsupported HTTP origin or port");
    if (url_has_scheme(page, "https") && url_has_scheme(current, "http"))
        return fail(http, "mixed content is blocked");
    bool cross = strcmp(origin, target) != 0;
    if (cross && (script->flags & (REQUEST_SAME_ORIGIN | REQUEST_INCLUDE_COOKIES)))
        return fail(http, "this mode requires a same-origin request");
    const char *method = script->method;
    if (!valid_method(method) || (script->body &&
        (strcmp(method, "GET") == 0 || strcmp(method, "HEAD") == 0)))
        return fail(http, "invalid request method or body");
    bool drop_body = false, cookies = !cross && !(script->flags & REQUEST_OMIT_COOKIES);
    for (int redirects = 0; redirects <= 10; redirects++) {
        if (!request_fields(script->headers, wire, unsafe, drop_body))
            return fail(http, "invalid request headers");
        size_t used = strlen(wire);
        if (cross || (strcmp(method, "GET") != 0 && strcmp(method, "HEAD") != 0))
            snprintf(wire + used, sizeof(wire) - used, "Origin: %s\r\n", origin);
        if (cross && (*unsafe || (strcmp(method, "GET") != 0 && strcmp(method, "HEAD") != 0 &&
                                  strcmp(method, "POST") != 0)) &&
            !preflight(http, current, origin, method, unsafe))
            return false;
        struct http_request request = {
            .agent = "browser/1.0", .method = method, .headers = wire, .may_compress = true,
            .no_redirects = true, .body = drop_body ? NULL : script->body,
            .body_length = drop_body ? 0 : script->length,
            .get_cookies = cookies ? cookies_get : NULL, .set_cookie = cookies ? cookies_set : NULL,
        };
        if (!http_open(http, current, &request))
            return false;
        if (cross && !allow_origin(origin))
            return fail(http, "CORS response origin denied");
        unsigned status = http->status;
        if (!http->location[0] || (status != 301 && status != 302 && status != 303 &&
                                  status != 307 && status != 308)) {
            filter_response(cross);
            return true;
        }
        char redirected_origin[URL_SIZE];
        if (script->flags & REQUEST_REFUSE_REDIRECT ||
            !url_resolve(current, http->location, next) || !http_origin(next, redirected_origin, NULL) ||
            strcmp(redirected_origin, target) != 0)
            return fail(http, "redirect changes origin or is disabled");
        if (((status == 301 || status == 302) && strcmp(method, "POST") == 0) ||
            (status == 303 && strcmp(method, "GET") != 0 && strcmp(method, "HEAD") != 0)) {
            method = "GET";
            drop_body = true;
        }
        http_close(http);
        strcpy(current, next);
    }
    return fail(http, "redirected too often");
}

const char *script_http_headers(void)
{
    return response;
}
