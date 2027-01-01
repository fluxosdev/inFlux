#include "browser.h"

/*
 * Cookies: what servers want to be told again with each request, such as who is logged in. See
 * https://httpwg.org/http-extensions/draft-ietf-httpbis-rfc6265bis.html.
 *
 * The process with the window has all of them, and shares them with other windows through files. It
 * gives them to the processes that get files, and these tell it about new ones. All of that is done
 * as text, where each line is a cookie: the domain, its flags, the path, when it expires, the name
 * and the value, with tabs between them.
 */

#define KEPT_FILE    "/.cookies.browser" /* in the home directory */
#define SESSION_FILE "/tmp/browser-cookies" /* this is gone when the computer is switched off */

#define MAX_COOKIES  400
#define MAX_PER_SITE 80
#define MAX_LIFETIME (400ll * 24 * 60 * 60) /* in seconds */
#define MAX_FILE     (MAX_COOKIES * (size_t)MAX_COOKIE * 2)

enum flags {
    ONLY_HOST = 1,    /* not for the hosts below the domain */
    ONLY_SECURE = 2,  /* only with encryption */
    IS_STRICT = 4,    /* not if another site has sent us there */
    IS_FOR_ALL = 8,   /* even for a form on another site */
    FOR_SCRIPTS = 16, /* scripts can see it too. Those from older versions do not have this. */
};

static struct cookie {
    char *domain, *path, *name, *value; /* the memory belongs to the first one */
    int flags;
    int64_t expires; /* or 0 if that is when the computer is switched off */
} cookies[MAX_COOKIES]; /* from the oldest to the newest */
static int cookie_count;

static uint64_t kept_version, session_version; /* of the files as we know them, or 0 */
static bool is_changed; /* since they have been written */

/* --- Sites -------------------------------------------------------------------- */

/* Get the host of an address, in lower case. It is empty if there is none. */
static void host_of(const char *address, char host[256])
{
    size_t length = 0;
    const char *start = url_has_scheme(address, "https") ? address + strlen("https://")
                      : url_has_scheme(address, "http") ? address + strlen("http://") : "";
    for (; *start && *start != '/' && *start != ':' && *start != '?' && *start != '#' &&
           length < 255; start++)
        host[length++] = to_lower(*start);
    host[length] = '\0';
}

static bool is_number(const char *host)
{
    size_t length = strlen(host);
    return length > 0 && is_digit(host[length - 1]);
}

/* Whether anybody can get a domain below this one, so it cannot be that of a cookie. There is a long
 * list of those, but this is what most of them look like: "com", and "co.uk". */
static bool is_public(const char *domain)
{
    static const char *const words[] = { "ac", "co", "com", "edu", "go", "gob", "gov", "gv", "mil",
                                         "ne", "net", "nom", "or", "org", "sch" };
    const char *dot = domain;
    while (*dot && *dot != '.')
        dot++;
    if (!*dot)
        return true;
    size_t length = (size_t)(dot - domain);
    if (strlen(dot) != 3)
        return false;
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
        if (strlen(words[i]) == length && memcmp(words[i], domain, length) == 0)
            return true;
    }
    return false;
}

/* The part of a host that belongs to one owner, such as "example.com" of "www.example.com". */
static const char *site_of(const char *host)
{
    const char *site = host;
    if (is_number(host))
        return host;
    for (const char *c = host; *c; c++) {
        if (*c == '.' && !is_public(c + 1))
            site = c + 1;
    }
    return site;
}

static bool is_same_site(const char *address, const char *other)
{
    char a[256], b[256];
    host_of(address, a);
    host_of(other, b);
    return a[0] && strcmp(site_of(a), site_of(b)) == 0;
}

static bool is_below(const char *host, const char *domain)
{
    size_t length = strlen(host), end = strlen(domain);
    return strcmp(host, domain) == 0 ||
           (length > end && !is_number(host) && host[length - end - 1] == '.' &&
            strcmp(host + length - end, domain) == 0);
}

/* The path of an address, which ends before a ? or #. */
static struct text path_of(const char *address)
{
    const char *start = address;
    for (int slashes = 0; *start && slashes < 3; start++)
        slashes += *start == '/';
    start -= start > address && start[-1] == '/';
    struct text path = { start, 0 };
    while (start[path.length] && start[path.length] != '?' && start[path.length] != '#')
        path.length++;
    return path;
}

static bool is_path_below(struct text path, const char *other)
{
    size_t length = strlen(other);
    return path.length >= length && memcmp(path.start, other, length) == 0 &&
           (path.length == length || other[length - 1] == '/' || path.start[length] == '/');
}

/* --- The list ------------------------------------------------------------------ */

static void forget(int index)
{
    free(cookies[index].domain);
    cookie_count--;
    memmove(&cookies[index], &cookies[index + 1],
            (size_t)(cookie_count - index) * sizeof(cookies[0]));
}

/* Make room in the list, and for the site, by forgetting the oldest. */
static void make_room(const char *domain)
{
    int count = 0, oldest = -1;
    for (int i = cookie_count - 1; i >= 0; i--) {
        if (strcmp(site_of(cookies[i].domain), site_of(domain)) == 0) {
            count++;
            oldest = i;
        }
    }
    if (count >= MAX_PER_SITE)
        forget(oldest);
    if (cookie_count == MAX_COOKIES)
        forget(0);
}

/* Add a cookie, or replace the one that it is a new version of. Its parts are copied. */
static void keep(const struct cookie *cookie, int64_t now)
{
    int index = 0;
    while (index < cookie_count && (strcmp(cookies[index].name, cookie->name) != 0 ||
                                    strcmp(cookies[index].domain, cookie->domain) != 0 ||
                                    strcmp(cookies[index].path, cookie->path) != 0 ||
                                    (cookies[index].flags ^ cookie->flags) & ONLY_HOST))
        index++;
    bool is_new = index == cookie_count;
    if (cookie->expires && cookie->expires <= now) {
        if (!is_new)
            forget(index);
        return;
    }
    const char *const parts[] = { cookie->domain, cookie->path, cookie->name, cookie->value };
    size_t size = 0;
    for (int i = 0; i < 4; i++)
        size += strlen(parts[i]) + 1;
    char *memory = malloc(size), *copies[4];
    if (!memory)
        return;
    for (int i = 0; i < 4; i++) {
        copies[i] = strcpy(memory, parts[i]);
        memory += strlen(parts[i]) + 1;
    }
    if (is_new) {
        make_room(cookie->domain);
        index = cookie_count++;
    } else {
        free(cookies[index].domain);
    }
    cookies[index] = (struct cookie){ copies[0], copies[1], copies[2], copies[3], cookie->flags,
                                      cookie->expires };
}

/* --- As text ------------------------------------------------------------------- */

static int64_t parse_time(const char *text)
{
    int64_t time = 0;
    for (; is_digit(*text) && time < INT64_MAX / 100; text++)
        time = time * 10 + (*text - '0');
    return time;
}

/* Read a line, which is changed for that. */
static void read_line(char *line, int64_t now)
{
    char *parts[6] = { line };
    int count = 1;
    for (char *c = line; *c && count < 6; c++) {
        if (*c == '\t') {
            *c = '\0';
            parts[count++] = c + 1;
        }
    }
    if (count == 6 && parts[0][0] && parts[2][0] == '/')
        keep(&(struct cookie){ parts[0], parts[2], parts[4], parts[5], parse_int(parts[1], 0),
                               parse_time(parts[3]) }, now);
}

static size_t write_line(const struct cookie *cookie, char *text, size_t size)
{
    return (size_t)snprintf(text, size, "%s\t%d\t%s\t%lld\t%s\t%s\n", cookie->domain,
                            cookie->flags, cookie->path, (long long)cookie->expires, cookie->name,
                            cookie->value);
}

void cookies_read(char *text)
{
    int64_t now = http_now();
    while (*text) {
        char *line = text;
        while (*text && *text != '\n')
            text++;
        if (*text)
            *text++ = '\0';
        read_line(line, now);
    }
}

enum choice { ALL, KEPT, SESSION };

static char *write_all_lines(enum choice choice, size_t *length)
{
    size_t size = 1;
    *length = 0;
    for (int i = 0; i < cookie_count; i++)
        size += write_line(&cookies[i], NULL, 0);
    char *text = malloc(size);
    if (!text)
        return NULL;
    text[0] = '\0';
    for (int i = 0; i < cookie_count; i++) {
        if (choice == ALL || (choice == KEPT) == (cookies[i].expires != 0))
            *length += write_line(&cookies[i], text + *length, size - *length);
    }
    return text;
}

char *cookies_write(size_t *length)
{
    return write_all_lines(ALL, length);
}

/* --- Files --------------------------------------------------------------------- */

static void kept_path(char path[PATH_MAX])
{
    const char *home = home_directory();
    snprintf(path, PATH_MAX, "%s" KEPT_FILE, strcmp(home, "/") == 0 ? "" : home);
}

static uint64_t version_of(const char *path)
{
    struct file_status status;
    return stat(path, &status) == 0 ? status.version : 0;
}

static void load_file(const char *path)
{
    size_t length;
    char *text = file_read(path, MAX_FILE, &length);
    if (text)
        cookies_read(text);
    free(text);
}

/* Look whether another window has changed the files. */
void cookies_update(void)
{
    char path[PATH_MAX];
    kept_path(path);
    uint64_t kept = version_of(path), session = version_of(SESSION_FILE);
    if (is_changed || (kept == kept_version && session == session_version))
        return;
    while (cookie_count > 0)
        forget(cookie_count - 1);
    load_file(path);
    load_file(SESSION_FILE);
    kept_version = kept;
    session_version = session;
}

void cookies_take(char *text)
{
    cookies_update();
    cookies_read(text);
    is_changed = true;
}

void cookies_save(void)
{
    char path[PATH_MAX];
    if (!is_changed)
        return;
    kept_path(path);
    for (enum choice choice = KEPT; choice <= SESSION; choice++) {
        size_t length;
        char *text = write_all_lines(choice, &length);
        /* If this fails, they are still there for this window. */
        if (text)
            file_write(choice == KEPT ? path : SESSION_FILE, text, length);
        free(text);
    }
    kept_version = version_of(path);
    session_version = version_of(SESSION_FILE);
    is_changed = false;
}

int cookies_count(void)
{
    cookies_update();
    return cookie_count;
}

void cookies_clear(void)
{
    while (cookie_count > 0)
        forget(cookie_count - 1);
    is_changed = true;
    cookies_save();
}

/* --- Requests ------------------------------------------------------------------ */

/* What the requests of this process are for. */
static const char *page_address = ""; /* of the page that has sent us here, or that needs the file */
static bool is_for_page;              /* it is the latter */
static bool is_from_script;           /* it is a script that gets and sets them */
static void (*tell)(const char *line);

void cookies_start(const char *page, bool is_part, void (*changed)(const char *line))
{
    page_address = page;
    is_for_page = is_part;
    tell = changed;
}

/* Files of other sites that a page uses get no cookies, as these would only show them where the user
 * goes. */
static bool is_refused(const char *address)
{
    return is_for_page && !is_same_site(address, page_address);
}

void cookies_get(const char *address, bool with_form, char text[MAX_COOKIES_SENT])
{
    char host[256];
    host_of(address, host);
    text[0] = '\0';
    if (is_refused(address))
        return;
    bool is_secure = url_has_scheme(address, "https");
    bool is_from_other = !is_for_page && (url_has_scheme(page_address, "http") ||
                                          url_has_scheme(page_address, "https")) &&
                         !is_same_site(address, page_address);
    struct text path = path_of(address);
    int64_t now = http_now();
    const struct cookie *chosen[MAX_COOKIES];
    int count = 0;
    for (int i = 0; i < cookie_count; i++) {
        const struct cookie *cookie = &cookies[i];
        if (!(cookie->flags & ONLY_HOST ? strcmp(host, cookie->domain) == 0
                                        : is_below(host, cookie->domain)) ||
            !is_path_below(path, cookie->path) || (cookie->flags & ONLY_SECURE && !is_secure) ||
            (cookie->expires && cookie->expires <= now) ||
            (is_from_script && !(cookie->flags & FOR_SCRIPTS)) ||
            (is_from_other && (cookie->flags & IS_STRICT ||
                               (with_form && !(cookie->flags & IS_FOR_ALL)))))
            continue;
        int j = count++; /* those with the longest path come first */
        for (; j > 0 && strlen(chosen[j - 1]->path) < strlen(cookie->path); j--)
            chosen[j] = chosen[j - 1];
        chosen[j] = cookie;
    }
    size_t length = 0;
    for (int i = 0; i < count; i++) {
        size_t needed = strlen(chosen[i]->name) + strlen(chosen[i]->value) + 4;
        if (needed > MAX_COOKIES_SENT - length)
            continue;
        length += (size_t)snprintf(text + length, MAX_COOKIES_SENT - length, "%s%s%s%s",
                                   length > 0 ? "; " : "", chosen[i]->name,
                                   chosen[i]->name[0] ? "=" : "", chosen[i]->value);
    }
}

/* Whether a script would replace a cookie that it is not allowed to see. */
static bool hides_other(const struct cookie *cookie)
{
    for (int i = 0; i < cookie_count; i++) {
        if (!(cookies[i].flags & FOR_SCRIPTS) && strcmp(cookies[i].name, cookie->name) == 0 &&
            strcmp(cookies[i].domain, cookie->domain) == 0 &&
            strcmp(cookies[i].path, cookie->path) == 0)
            return true;
    }
    return false;
}

/* Whether a cookie from a connection without encryption would hide one from an encrypted one. */
static bool hides_secure(const struct cookie *cookie)
{
    for (int i = 0; i < cookie_count; i++) {
        if (cookies[i].flags & ONLY_SECURE && strcmp(cookies[i].name, cookie->name) == 0 &&
            (is_below(cookies[i].domain, cookie->domain) ||
             is_below(cookie->domain, cookies[i].domain)))
            return true;
    }
    return false;
}

static bool starts_with(const char *text, const char *start)
{
    size_t length = strlen(start);
    return strlen(text) >= length && text_is((struct text){ text, length }, start);
}

static char *copy_part(char **memory, struct text text)
{
    char *copy = *memory;
    memcpy(copy, text.start, text.length);
    copy[text.length] = '\0';
    *memory += text.length + 1;
    return copy;
}

void cookies_set(const char *address, const char *text, int64_t server_time)
{
    static char memory[MAX_COOKIE + URL_SIZE + 16], line[2 * MAX_COOKIE + URL_SIZE + 512];
    char host[256], domain[256] = "", *free_memory = memory;
    bool is_secure = url_has_scheme(address, "https"), has_age = false;
    int64_t now = http_now(), lifetime = 0;
    bool has_lifetime = false;
    host_of(address, host);
    if (is_refused(address) || !host[0])
        return;
    for (const char *c = text; *c; c++) {
        if ((uint8_t)*c < ' ' || *c == 0x7F)
            return;
    }

    struct text rest = { text, strlen(text) };
    struct text pair = text_trim(text_until(&rest, ';')), value = pair;
    struct text name = text_trim(text_until(&value, '='));
    if (name.length == pair.length && (name.length == 0 || pair.start[pair.length - 1] != '=')) {
        value = name; /* there is only a value */
        name.length = 0;
    }
    value = text_trim(value);
    if (name.length + value.length == 0 || name.length + value.length > 4096)
        return;
    struct cookie cookie = { .flags = ONLY_HOST | FOR_SCRIPTS };
    cookie.name = copy_part(&free_memory, name);
    cookie.value = copy_part(&free_memory, value);

    struct text path = path_of(address); /* without the last part */
    while (path.length > 1 && path.start[path.length - 1] != '/')
        path.length--;
    path.length -= path.length > 1;
    if (path.length == 0)
        path = (struct text){ "/", 1 };
    while (rest.length > 0) {
        struct text setting = text_until(&rest, ';');
        struct text key = text_trim(text_until(&setting, '='));
        setting = text_trim(setting);
        char number[64];
        snprintf(number, sizeof(number), "%.*s", (int)(setting.length < 63 ? setting.length : 63),
                 setting.start);
        if (text_is(key, "domain") && setting.length < sizeof(domain)) {
            while (setting.length > 0 && setting.start[0] == '.')
                setting.start++, setting.length--;
            for (size_t i = 0; i < setting.length; i++)
                domain[i] = to_lower(setting.start[i]);
            domain[setting.length] = '\0';
        } else if (text_is(key, "path")) {
            if (setting.length > 0 && setting.start[0] == '/')
                path = setting;
        } else if (text_is(key, "max-age") && (is_digit(number[0]) || number[0] == '-')) {
            lifetime = number[0] == '-' ? 0 : parse_time(number);
            has_age = has_lifetime = true;
        } else if (text_is(key, "expires") && !has_age && http_time(number)) {
            /* The clock of this computer can be in another time zone, so only the difference to that
             * of the server counts. */
            lifetime = http_time(number) - (server_time ? server_time : now);
            has_lifetime = true;
        } else if (text_is(key, "httponly")) {
            cookie.flags &= ~FOR_SCRIPTS;
        } else if (text_is(key, "secure")) {
            cookie.flags |= ONLY_SECURE;
        } else if (text_is(key, "samesite")) {
            cookie.flags &= ~(IS_STRICT | IS_FOR_ALL);
            cookie.flags |= text_is(setting, "strict") ? IS_STRICT
                          : text_is(setting, "none") ? IS_FOR_ALL : 0;
        }
    }
    if (path.length >= URL_SIZE)
        return;
    cookie.path = copy_part(&free_memory, path);
    if (domain[0] && strcmp(domain, host) != 0) {
        if (!is_below(host, domain) || is_public(domain))
            return;
        cookie.flags &= ~ONLY_HOST;
    } else if (domain[0] && !is_number(host) && !is_public(domain)) {
        cookie.flags &= ~ONLY_HOST;
    }
    cookie.domain = cookie.flags & ONLY_HOST ? host : domain;
    if (has_lifetime) {
        lifetime = lifetime > MAX_LIFETIME ? MAX_LIFETIME : lifetime;
        cookie.expires = lifetime > 0 ? now + lifetime : 1; /* or it is to be forgotten */
    }
    bool is_for_host = cookie.flags & ONLY_HOST && !domain[0] && strcmp(cookie.path, "/") == 0;
    bool needs_secure = starts_with(cookie.name, "__secure-") ||
                        starts_with(cookie.name, "__host-") || cookie.flags & IS_FOR_ALL;
    if ((cookie.flags & ONLY_SECURE && !is_secure) ||
        (needs_secure && !(cookie.flags & ONLY_SECURE)) ||
        (starts_with(cookie.name, "__host-") && !is_for_host) ||
        (!is_secure && hides_secure(&cookie)) ||
        (is_from_script && (!(cookie.flags & FOR_SCRIPTS) || hides_other(&cookie))))
        return;
    keep(&cookie, now);
    if (tell && write_line(&cookie, line, sizeof(line)) < sizeof(line))
        tell(line);
}

void cookies_for_script(const char *address, char text[MAX_COOKIES_SENT])
{
    cookies_update();
    is_from_script = true;
    cookies_get(address, false, text);
    is_from_script = false;
}

void cookies_from_script(const char *address, const char *text)
{
    cookies_update();
    is_from_script = is_changed = true;
    cookies_set(address, text, 0);
    is_from_script = false;
    cookies_save();
}
