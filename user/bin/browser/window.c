#include "scripts.h"

/*
 * What belongs to the window and not to the page: timers, sizes, questions for the user, where we
 * are, and what a site keeps. Some of it is only used by the script in library.c, which makes of it
 * what scripts know.
 */

#define STEP_TIME 15 /* milliseconds that timers can take before the user gets a turn */
#define MAX_TIMERS 10000
#define MAX_QUESTIONS 20 /* of one page */
#define MAX_LINES 1000   /* that it can print */

/* --- Timers ------------------------------------------------------------------------------ */

struct timer {
    struct timer *next;
    int number;
    js_value function;
    js_value arguments; /* an array, or JS_UNDEFINED */
    uint64_t time;      /* when it is its turn */
    int interval;       /* or -1 if it only comes once */
    bool is_frame;      /* from requestAnimationFrame() */
};

static struct {
    struct timer *timers;
    int count, last_number;
    int question_count, line_count;
    uint64_t start_time;
    js_value store_prototype;
} window;

static void timer_remove(int number)
{
    for (struct timer **link = &window.timers; *link; link = &(*link)->next) {
        struct timer *timer = *link;
        if (timer->number != number)
            continue;
        *link = timer->next;
        free(timer);
        window.count--;
        return;
    }
}

/* They are in the order of their times. Of two with the same time, the older one is first. */
static void timer_add(struct timer *timer)
{
    struct timer **link = &window.timers;
    while (*link && (*link)->time <= timer->time)
        link = &(*link)->next;
    timer->next = *link;
    *link = timer;
}

static struct timer *timer_new(js_value function)
{
    struct timer *timer = window.count < MAX_TIMERS ? malloc(sizeof(*timer)) : NULL;
    if (!timer)
        memory_leave();
    window.count++;
    *timer = (struct timer){ .number = ++window.last_number, .function = function,
                             .arguments = JS_UNDEFINED, .interval = -1, .time = uptime() };
    return timer;
}

/* setTimeout() and setInterval(). The function can also be a text. */
JS_FUNCTION(set_timer)
{
    js_value function = arguments[0], others = JS_UNDEFINED;
    double delay = js_to_integer(arguments[1]);
    size_t length;
    if (!js_is_function(function)) {
        const char *text = js_to_text(function, &length);
        function = js_compile_function("", text, length, "a timer", 1);
    }
    if (count > 2) {
        others = js_new_array();
        for (int i = 2; i < count; i++)
            js_append(others, arguments[i]);
    }
    int pause = delay < 1 ? 1 : delay > INT32_MAX ? INT32_MAX : (int)delay;
    struct timer *timer = timer_new(function);
    timer->arguments = others;
    timer->time += (unsigned)pause;
    timer->interval = !option ? -1 : pause < 4 ? 4 : pause;
    timer_add(timer);
    return js_number(timer->number);
}

JS_FUNCTION(request_frame)
{
    if (!js_is_function(arguments[0]))
        js_throw(JS_TYPE_ERROR, "a function is needed here");
    struct timer *timer = timer_new(arguments[0]);
    timer->is_frame = true;
    timer_add(timer);
    return js_number(timer->number);
}

JS_FUNCTION(clear_timer)
{
    if (arguments[0] != JS_UNDEFINED)
        timer_remove(js_to_int32(arguments[0]));
    return JS_UNDEFINED;
}

static double time_now(void)
{
    return (double)(uptime() - window.start_time);
}

static void call_timer(void *context)
{
    const struct timer *timer = context;
    js_value values[16];
    int count = 0;
    if (timer->is_frame)
        values[count++] = js_number(time_now());
    if (timer->arguments != JS_UNDEFINED) {
        int length = js_to_int32(js_get(timer->arguments, "length"));
        for (; count < length && count < 16; count++)
            values[count] = js_get_at(timer->arguments, (uint32_t)count);
    }
    js_call(timer->function, js_global(), values, count);
}

static void run_timer(struct timer *timer)
{
    struct timer now = *timer;
    int number = timer->number;
    if (timer->interval < 0) {
        timer_remove(number);
    } else {
        /* If we are too slow for it, leave some out. */
        struct timer **link = &window.timers;
        while (*link != timer)
            link = &(*link)->next;
        *link = timer->next;
        timer->time = uptime() + (unsigned)timer->interval;
        timer_add(timer);
    }
    script_call(call_timer, &now);
}

bool globals_step(void)
{
    uint64_t start = uptime();
    int last = window.last_number; /* frames that are asked for from now on are for the next time */
    for (struct timer *timer = window.timers; timer;) {
        if (timer->is_frame && timer->number <= last && timer->time <= start) {
            run_timer(timer);
            timer = window.timers; /* the list can be another one now */
            continue;
        }
        timer = timer->next;
    }
    for (;;) {
        uint64_t now = uptime();
        struct timer *timer = window.timers;
        while (timer && timer->is_frame)
            timer = timer->next;
        if (!timer || timer->time > now || now - start >= STEP_TIME)
            break;
        run_timer(timer);
    }
    return window.timers;
}

/* --- Sizes and positions --------------------------------------------------------------------- */

enum view { VIEW_WIDTH, VIEW_HEIGHT, VIEW_X, VIEW_Y, VIEW_RATIO, VIEW_ZERO, VIEW_DEPTH };

JS_FUNCTION(get_view)
{
    const struct page *page = script_page();
    int x, y;
    browser_position(&x, &y);
    switch ((enum view)option) {
    case VIEW_WIDTH:  return js_number(unzoomed(page->view_width));
    case VIEW_HEIGHT: return js_number(unzoomed(page->view_height));
    case VIEW_X:      return js_number(unzoomed(x));
    case VIEW_Y:      return js_number(unzoomed(y));
    case VIEW_RATIO:  return js_number(page->zoom / 100.0);
    case VIEW_DEPTH:  return js_number(24);
    default:          return js_number(0);
    }
}

/* Scripts often set a global variable with such a name. Then it is that from there on. */
JS_FUNCTION(ignore)
{
    return JS_UNDEFINED;
}

/* scrollTo(x, y) or scrollTo({ left, top }), and the same for scrollBy(). */
JS_FUNCTION(scroll_to)
{
    int x, y;
    browser_position(&x, &y);
    js_value left = arguments[0], top = arguments[1];
    if (js_is(left, JS_OBJECT)) {
        top = js_get(arguments[0], "top");
        left = js_get(arguments[0], "left");
    }
    int base_x = option ? x : 0, base_y = option ? y : 0;
    browser_scroll(left == JS_UNDEFINED ? x : base_x + zoomed(js_to_int32(left)),
                   top == JS_UNDEFINED ? y : base_y + zoomed(js_to_int32(top)));
    return JS_UNDEFINED;
}

JS_FUNCTION(get_computed_style)
{
    return computed_style(need_element(arguments[0]));
}

JS_FUNCTION(media_fits)
{
    size_t length;
    const char *text = js_to_text(arguments[0], &length);
    return js_boolean(media_matches(script_page(), (struct text){ text, length }));
}

/* --- Questions -------------------------------------------------------------------------------- */

JS_FUNCTION(ask)
{
    char answer[NAME_MAX + 1] = "", message[2048];
    enum question question = (enum question)option;
    js_value none = question == QUESTION_ALERT ? JS_UNDEFINED
                  : question == QUESTION_CONFIRM ? JS_FALSE : JS_NULL;
    snprintf(message, sizeof(message), "%s", value_text(arguments[0]));
    if (window.question_count++ >= MAX_QUESTIONS)
        return none;
    char input[NAME_MAX + 1] = "";
    if (question == QUESTION_PROMPT)
        snprintf(input, sizeof(input), "%s", value_text(arguments[1]));
    bool is_yes = browser_ask(question, message, input, answer);
    js_start_time(); /* the user can take as long as they want */
    return !is_yes ? none : question == QUESTION_ALERT ? JS_UNDEFINED
                          : question == QUESTION_CONFIRM ? JS_TRUE : js_word(answer);
}

/* --- What a site keeps ------------------------------------------------------------------------ */

#define MAX_STORES 64
#define MAX_STORED 0x200000 /* bytes for one of them */

/* It is there as long as the browser is. */
struct store {
    struct store *next;
    char *origin;
    bool is_session;
    size_t used;
    struct stored {
        struct stored *next;
        char *value;
        size_t length;
        char name[];
    } *first;
};

static struct store *stores;

static void store_remove(struct store *store, const char *name)
{
    for (struct stored **link = &store->first; *link; link = &(*link)->next) {
        struct stored *stored = *link;
        if (strcmp(stored->name, name) != 0)
            continue;
        *link = stored->next;
        store->used -= stored->length + strlen(name);
        free(stored->value);
        free(stored);
        return;
    }
}

static struct stored *store_find(const struct store *store, const char *name)
{
    struct stored *stored = store->first;
    while (stored && strcmp(stored->name, name) != 0)
        stored = stored->next;
    return stored;
}

static void store_set(struct store *store, const char *name, const char *value, size_t length)
{
    size_t name_length = strlen(name);
    const struct stored *old = store_find(store, name);
    size_t used = store->used - (old ? old->length + name_length : 0);
    if (length + name_length > MAX_STORED - used)
        js_throw(JS_ERROR, "QuotaExceededError: there is no more room for this site");
    struct stored *stored = malloc(sizeof(*stored) + name_length + 1), **end = &store->first;
    char *copy = malloc(length + 1);
    if (!stored || !copy) {
        free(stored);
        free(copy);
        js_throw(JS_ERROR, "QuotaExceededError: there is no more memory");
    }
    store_remove(store, name); /* not before, as it stays if there is no room */
    memcpy(copy, value, length);
    memcpy(stored->name, name, name_length + 1);
    stored->value = copy;
    stored->length = length;
    stored->next = NULL;
    store->used += length + name_length;
    while (*end)
        end = &(*end)->next;
    *end = stored;
}

static struct store *need_store(js_value self)
{
    struct store *store = js_host_data(self, OBJECT_STORE);
    if (!store)
        js_throw(JS_TYPE_ERROR, "this is no Storage");
    return store;
}

/* The name has to stay while the value is made a text. */
struct name {
    char text[1024];
};

static struct name read_name(js_value value)
{
    struct name name;
    size_t length;
    snprintf(name.text, sizeof(name.text), "%s", js_to_text(value, &length));
    return name;
}

JS_FUNCTION(store_get_item)
{
    const struct store *store = need_store(self);
    const struct stored *stored = store_find(store, read_name(arguments[0]).text);
    return stored ? js_text(stored->value, stored->length) : JS_NULL;
}

JS_FUNCTION(store_set_item)
{
    struct store *store = need_store(self);
    struct name name = read_name(arguments[0]);
    size_t length;
    const char *value = js_to_text(arguments[1], &length);
    store_set(store, name.text, value, length);
    return JS_UNDEFINED;
}

JS_FUNCTION(store_remove_item)
{
    store_remove(need_store(self), read_name(arguments[0]).text);
    return JS_UNDEFINED;
}

JS_FUNCTION(store_clear)
{
    struct store *store = need_store(self);
    while (store->first)
        store_remove(store, store->first->name);
    return JS_UNDEFINED;
}

JS_FUNCTION(store_key)
{
    const struct stored *stored = need_store(self)->first;
    uint32_t index = (uint32_t)js_to_int32(arguments[0]);
    for (; stored && index > 0; index--)
        stored = stored->next;
    return stored ? js_word(stored->name) : JS_NULL;
}

JS_FUNCTION(store_length)
{
    int number = 0;
    for (const struct stored *stored = need_store(self)->first; stored; stored = stored->next)
        number++;
    return js_number(number);
}

static bool store_get_name(void *data, const char *name, js_value *value)
{
    const struct stored *stored = store_find(data, name);
    if (stored)
        *value = js_text(stored->value, stored->length);
    return stored;
}

static bool store_set_name(void *data, const char *name, js_value value)
{
    size_t length;
    struct name copy;
    snprintf(copy.text, sizeof(copy.text), "%s", name);
    if (value == JS_EMPTY) {
        store_remove(data, copy.text);
    } else {
        const char *text = js_to_text(value, &length);
        store_set(data, copy.text, text, length);
    }
    return true;
}

static void store_list(void *data, js_value array)
{
    const struct store *store = data;
    for (const struct stored *stored = store->first; stored; stored = stored->next)
        js_append(array, js_word(stored->name));
}

/* The part of an address that is the same for all pages of a site, such as "https://a.b". */
static size_t origin_length(const char *address)
{
    size_t length = 0;
    while (is_letter(address[length]) || is_digit(address[length]))
        length++;
    length = strncmp(address + length, "://", 3) == 0 ? length + 3 : 0;
    while (address[length] && address[length] != '/' && address[length] != '?' &&
           address[length] != '#')
        length++;
    return length;
}

static struct store *find_store(const char *address, bool is_session)
{
    size_t length = origin_length(address);
    int count = 0;
    for (struct store *store = stores; store; store = store->next, count++) {
        if (store->is_session == is_session && strlen(store->origin) == length &&
            strncmp(store->origin, address, length) == 0)
            return store;
    }
    if (count >= MAX_STORES) { /* then the oldest one goes */
        struct store **link = &stores;
        while ((*link)->next)
            link = &(*link)->next;
        struct store *oldest = *link;
        *link = NULL;
        while (oldest->first)
            store_remove(oldest, oldest->first->name);
        free(oldest->origin);
        free(oldest);
    }
    struct store *store = malloc(sizeof(*store));
    char *origin = malloc(length + 1);
    if (!store || !origin) {
        free(store);
        free(origin);
        memory_leave();
    }
    memcpy(origin, address, length);
    origin[length] = '\0';
    *store = (struct store){ .next = stores, .origin = origin, .is_session = is_session };
    stores = store;
    return store;
}

static void add_store(const char *name, bool is_session)
{
    static const struct js_names names = { store_get_name, store_set_name, store_list };
    js_value object = js_host_object(window.store_prototype,
                                     find_store(script_page()->address, is_session), OBJECT_STORE);
    js_set_names(object, &names);
    js_set(js_global(), name, object);
}

JS_FUNCTION(get_cookies)
{
    char text[MAX_COOKIES_SENT];
    cookies_for_script(script_page()->address, text);
    return js_word(text);
}

JS_FUNCTION(set_cookie)
{
    cookies_from_script(script_page()->address, value_text(arguments[0]));
    return JS_UNDEFINED;
}

/* --- For the library -------------------------------------------------------------------------- */

/* resolve(address, base), where the base can be left out. Returns null if it is not valid. */
JS_FUNCTION(resolve)
{
    char base[URL_SIZE], result[URL_SIZE];
    bool has_base = arguments[1] != JS_UNDEFINED;
    snprintf(base, sizeof(base), "%s", value_text(arguments[1]));
    return url_resolve(has_base ? base : NULL, value_text(arguments[0]), result) ? js_word(result)
                                                                                 : JS_NULL;
}

JS_FUNCTION(get_address)
{
    return js_word(option ? script_page()->base : script_page()->address);
}

enum way { WAY_GO, WAY_REPLACE, WAY_STEPS, WAY_SHOW, WAY_SHOW_INSTEAD };

JS_FUNCTION(go)
{
    char address[URL_SIZE];
    if (option == WAY_STEPS) {
        browser_go_by(js_to_int32(arguments[0]));
        return JS_UNDEFINED;
    }
    if (!url_resolve(script_page()->base, value_text(arguments[0]), address))
        js_throw(JS_SYNTAX_ERROR, "this is no valid address");
    if (option == WAY_GO || option == WAY_REPLACE) {
        browser_go(address, option == WAY_REPLACE);
        return JS_UNDEFINED;
    }
    size_t length = origin_length(address);
    if (length != origin_length(script_page()->address) ||
        strncmp(address, script_page()->address, length) != 0)
        js_throw(JS_ERROR, "SecurityError: the address is that of another site");
    browser_set_address(address, option == WAY_SHOW_INSTEAD);
    return JS_UNDEFINED;
}

JS_FUNCTION(get_entry)
{
    return js_number(option ? browser_history_length() : browser_entry());
}

JS_FUNCTION(print)
{
    if (window.line_count++ < MAX_LINES)
        fdprintf(STDERR, "%s\n", value_text(arguments[0]));
    return JS_UNDEFINED;
}

JS_FUNCTION(random_byte)
{
    uint8_t byte = 0;
    random_bytes(&byte, 1);
    return js_number(byte);
}

JS_FUNCTION(get_time)
{
    return js_number(time_now());
}

/* A rule from insertRule() goes to the end of the text of the <style>. */
JS_FUNCTION(add_rule)
{
    js_value text = js_word(value_text(arguments[1]));
    js_value child = node_object(node_new_text(script_page(), "", 0));
    js_set(child, "data", text);
    js_call(js_get(arguments[0], "appendChild"), arguments[0], &child, 1);
    return JS_UNDEFINED;
}

/* --- At the start ----------------------------------------------------------------------------- */

static void add_to_window(void)
{
    static const struct js_member members[] = {
        { "setTimeout", set_timer, 2, false },
        { "setInterval", set_timer, 2, true },
        { "clearTimeout", clear_timer, 1 },
        { "clearInterval", clear_timer, 1 },
        { "requestAnimationFrame", request_frame, 1 },
        { "cancelAnimationFrame", clear_timer, 1 },
        { "scroll", scroll_to, 2, false },
        { "scrollTo", scroll_to, 2, false },
        { "scrollBy", scroll_to, 2, true },
        { "getComputedStyle", get_computed_style, 1 },
        { "alert", ask, 1, QUESTION_ALERT },
        { "confirm", ask, 1, QUESTION_CONFIRM },
        { "prompt", ask, 2, QUESTION_PROMPT },
        { "innerWidth", get_view, -1, VIEW_WIDTH, ignore },
        { "innerHeight", get_view, -1, VIEW_HEIGHT, ignore },
        { "outerWidth", get_view, -1, VIEW_WIDTH, ignore },
        { "outerHeight", get_view, -1, VIEW_HEIGHT, ignore },
        { "scrollX", get_view, -1, VIEW_X, ignore },
        { "scrollY", get_view, -1, VIEW_Y, ignore },
        { "pageXOffset", get_view, -1, VIEW_X, ignore },
        { "pageYOffset", get_view, -1, VIEW_Y, ignore },
        { "screenX", get_view, -1, VIEW_ZERO, ignore },
        { "screenY", get_view, -1, VIEW_ZERO, ignore },
        { "devicePixelRatio", get_view, -1, VIEW_RATIO, ignore },
        { "stop", ignore, 0 },
        { "print", ignore, 0 },
        { "close", ignore, 0 },
        { "moveTo", ignore, 2 },
        { "resizeTo", ignore, 2 },
    };
    static const struct js_member screen_members[] = {
        { "width", get_view, -1, VIEW_WIDTH },
        { "height", get_view, -1, VIEW_HEIGHT },
        { "availWidth", get_view, -1, VIEW_WIDTH },
        { "availHeight", get_view, -1, VIEW_HEIGHT },
        { "colorDepth", get_view, -1, VIEW_DEPTH },
        { "pixelDepth", get_view, -1, VIEW_DEPTH },
    };
    static const struct js_member cookie = { "cookie", get_cookies, -1, 0, set_cookie };
    js_value global = js_global(), screen = js_new_object();
    JS_ADD_MEMBERS(global, members);
    JS_ADD_MEMBERS(screen, screen_members);
    js_set(global, "screen", screen);
    js_add_members(js_get(global, "document"), &cookie, 1);
}

js_value globals_open(void)
{
    static const struct js_member members[] = {
        { "resolve", resolve, 2 },
        { "address", get_address, 0, false },
        { "base", get_address, 0, true },
        { "go", go, 1, WAY_GO },
        { "replace", go, 1, WAY_REPLACE },
        { "goBy", go, 1, WAY_STEPS },
        { "show", go, 1, WAY_SHOW },
        { "showInstead", go, 1, WAY_SHOW_INSTEAD },
        { "entry", get_entry, 0, false },
        { "entries", get_entry, 0, true },
        { "print", print, 1 },
        { "randomByte", random_byte, 0 },
        { "now", get_time, 0 },
        { "fits", media_fits, 1 },
        { "addRule", add_rule, 2 },
    };
    static const struct js_member store_members[] = {
        { "getItem", store_get_item, 1 },
        { "setItem", store_set_item, 2 },
        { "removeItem", store_remove_item, 1 },
        { "clear", store_clear, 0 },
        { "key", store_key, 1 },
        { "length", store_length, -1 },
    };
    memset(&window, 0, sizeof(window));
    window.start_time = uptime();
    window.store_prototype = js_add_class("Storage", NULL, 0, JS_UNDEFINED);
    JS_ADD_MEMBERS(window.store_prototype, store_members);
    add_to_window();
    add_store("localStorage", false);
    add_store("sessionStorage", true);
    js_value native = js_new_object();
    JS_ADD_MEMBERS(native, members);
    requests_add(native);
    return native;
}

void globals_mark(void)
{
    requests_mark();
    js_mark(window.store_prototype);
    for (const struct timer *timer = window.timers; timer; timer = timer->next) {
        js_mark(timer->function);
        js_mark(timer->arguments);
    }
}

void globals_close(void)
{
    while (window.timers)
        timer_remove(window.timers->number);
    memset(&window, 0, sizeof(window));
}
