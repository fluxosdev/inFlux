#include <http.h>

/* Addresses of files, as described in RFC 3986. */

struct piece {
    const char *text; /* or NULL if there is no such part */
    size_t length;
};

/* scheme://host/path?query#fragment */
struct parts {
    struct piece scheme, host, path, query, fragment;
};

static bool is_letter(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static bool is_digit(char c)
{
    return c >= '0' && c <= '9';
}

static char to_lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 'a' - 'A') : c;
}

/* The length of the scheme, or 0 if the address has none. */
static size_t scheme_length(const char *address)
{
    if (!is_letter(address[0]))
        return 0;
    size_t length = 1;
    while (is_letter(address[length]) || is_digit(address[length]) || address[length] == '+' ||
           address[length] == '-' || address[length] == '.')
        length++;
    return address[length] == ':' ? length : 0;
}

bool url_has_scheme(const char *address, const char *scheme)
{
    size_t length = scheme_length(address);
    if (length == 0 || strlen(scheme) != length)
        return false;
    for (size_t i = 0; i < length; i++) {
        if (to_lower(address[i]) != scheme[i])
            return false;
    }
    return true;
}

/* Take everything up to one of these characters. */
static struct piece take_until(const char **text, const char *ends)
{
    struct piece piece = { *text, 0 };
    for (; **text; (*text)++, piece.length++) {
        for (const char *end = ends; *end; end++) {
            if (**text == *end)
                return piece;
        }
    }
    return piece;
}

static struct parts split(const char *address)
{
    struct parts parts = { 0 };
    size_t length = scheme_length(address);
    if (length > 0) {
        parts.scheme = (struct piece){ address, length };
        address += length + 1;
    }
    if (address[0] == '/' && address[1] == '/') {
        address += 2;
        parts.host = take_until(&address, "/?#");
    }
    parts.path = take_until(&address, "?#");
    if (*address == '?') {
        address++;
        parts.query = take_until(&address, "#");
    }
    if (*address == '#') {
        address++;
        parts.fragment = take_until(&address, "");
    }
    return parts;
}

/* An address that is being put together. */
struct output {
    char text[URL_SIZE];
    size_t length;
    bool is_too_long;
};

static void put(struct output *output, char c)
{
    if (output->length + 1 < sizeof(output->text))
        output->text[output->length++] = c;
    else
        output->is_too_long = true;
}

/* Add a part, with what is not allowed there as codes. */
static void put_piece(struct output *output, struct piece piece)
{
    static const char digits[] = "0123456789ABCDEF";
    for (size_t i = 0; i < piece.length; i++) {
        uint8_t c = (uint8_t)piece.text[i];
        if (c == '\t' || c == '\n' || c == '\r')
            continue; /* from an address that has been written on several lines */
        if (c <= ' ' || c >= 0x7F || c == '"' || c == '<' || c == '>' || c == '`') {
            put(output, '%');
            put(output, digits[c >> 4]);
            put(output, digits[c & 15]);
        } else {
            put(output, (char)c);
        }
    }
}

static void put_lower(struct output *output, struct piece piece)
{
    for (size_t i = 0; i < piece.length; i++)
        put(output, to_lower(piece.text[i]));
}

/* Remove the last component of the path that starts at `start`, but not the slash before it. */
static void go_up(struct output *output, size_t start)
{
    if (output->length > start + 1)
        output->length--; /* the slash after it */
    while (output->length > start + 1 && output->text[output->length - 1] != '/')
        output->length--;
}

/* Add a path to what is there already, which ends with a slash, without "." and "..". */
static void put_path(struct output *output, size_t start, struct piece path)
{
    for (size_t i = 0; i < path.length;) {
        struct piece component = { path.text + i, 0 };
        while (i < path.length && path.text[i] != '/')
            i++, component.length++;
        bool has_slash = i < path.length;
        i += has_slash;
        if (component.length == 1 && component.text[0] == '.')
            continue;
        if (component.length == 2 && component.text[0] == '.' && component.text[1] == '.') {
            go_up(output, start);
            continue;
        }
        put_piece(output, component);
        if (has_slash)
            put(output, '/');
    }
}

bool url_resolve(const char *base, const char *reference, char *result)
{
    static struct output output;
    output.length = 0;
    output.is_too_long = false;
    while (*reference == ' ' || (*reference >= '\t' && *reference <= '\r'))
        reference++;
    struct parts to = split(reference), from = split(base ? base : "");
    struct piece *last = to.fragment.text ? &to.fragment : to.query.text ? &to.query : &to.path;
    while (last->length > 0 && (uint8_t)last->text[last->length - 1] <= ' ')
        last->length--;

    if (!to.host.text && url_has_scheme(reference, "file"))
        to.host = (struct piece){ "", 0 }; /* file:/a is the same as file:///a */
    if (!to.host.text && (url_has_scheme(reference, "http") || url_has_scheme(reference, "https")))
        return false; /* it does not say which server */

    struct piece scheme = to.scheme.text ? to.scheme : from.scheme;
    if (!scheme.text)
        return false;
    put_lower(&output, scheme);
    put(&output, ':');
    if (to.scheme.text && !to.host.text) {
        /* Something else, such as mailto:somebody@example.com, which is left as it is. */
        put_piece(&output, to.path);
        if (to.query.text) {
            put(&output, '?');
            put_piece(&output, to.query);
        }
        output.text[output.length] = '\0';
        memcpy(result, output.text, output.length + 1);
        return !output.is_too_long;
    }

    bool same_host = !to.host.text;
    put(&output, '/');
    put(&output, '/');
    put_lower(&output, same_host ? from.host : to.host);
    size_t start = output.length;
    put(&output, '/');
    struct piece query = to.query;
    if (same_host && to.path.length == 0) {
        put_path(&output, start, from.path.length > 0 && from.path.text[0] == '/'
                 ? (struct piece){ from.path.text + 1, from.path.length - 1 } : from.path);
        if (!query.text)
            query = from.query;
    } else if (to.path.length > 0 && to.path.text[0] == '/') {
        put_path(&output, start, (struct piece){ to.path.text + 1, to.path.length - 1 });
    } else {
        if (same_host && from.path.length > 0) { /* everything up to the last slash stays */
            size_t kept = from.path.length;
            while (kept > 0 && from.path.text[kept - 1] != '/')
                kept--;
            if (kept > 1)
                put_path(&output, start, (struct piece){ from.path.text + 1, kept - 1 });
        }
        put_path(&output, start, to.path);
    }
    if (query.text) {
        put(&output, '?');
        put_piece(&output, query);
    }
    if (to.fragment.text) {
        put(&output, '#');
        put_piece(&output, to.fragment);
    }
    output.text[output.length] = '\0';
    memcpy(result, output.text, output.length + 1);
    return !output.is_too_long;
}

static int digit_value(char c)
{
    c = to_lower(c);
    return is_digit(c) ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

void url_decode(char *text)
{
    char *target = text;
    while (*text) {
        if (text[0] == '%' && digit_value(text[1]) >= 0 && digit_value(text[2]) >= 0 &&
            (text[1] != '0' || text[2] != '0')) {
            *target++ = (char)(digit_value(text[1]) << 4 | digit_value(text[2]));
            text += 3;
        } else {
            *target++ = *text++;
        }
    }
    *target = '\0';
}

const char *url_fragment(const char *address)
{
    while (*address && *address != '#')
        address++;
    return *address ? address + 1 : NULL;
}
