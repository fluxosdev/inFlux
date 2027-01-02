#include "scripts.h"

/*
 * Events: what happens to an element first goes through all elements around it, from the outside to
 * the inside, and then back. Scripts can add functions that are called on the way. See
 * https://dom.spec.whatwg.org/#events.
 */

#define MAX_PATH 210 /* as deep as a page can be, with the document and the window */

enum phase { PHASE_NONE, PHASE_CAPTURING, PHASE_AT_TARGET, PHASE_BUBBLING };

struct listener {
    struct listener *next;
    const struct atom *type;
    js_value function;  /* or an object with handleEvent() */
    unsigned number;    /* those that have been added later do not get an event any more */
    bool captures, is_once, is_passive;
    bool is_handler;    /* it is from a property or attribute such as `onclick` */
    bool is_removed;
};

static struct {
    struct target *targets;
    struct target *window, *document;
    js_value target_prototype, event_prototype;
    unsigned last_number;
    int depth; /* how many events are on their way */
    bool has_removed;
    bool follows_mouse; /* somebody wants to know where the pointer is */
} events;

/* --- Targets ------------------------------------------------------------------------ */

js_value target_object(enum target_kind kind, struct node *node, js_value prototype)
{
    struct target *target = malloc(sizeof(*target));
    if (!target)
        memory_leave();
    *target = (struct target){ .next = events.targets, .kind = kind, .node = node };
    if (events.targets)
        events.targets->previous = target;
    events.targets = target;
    target->object = js_host_object(prototype, target, OBJECT_TARGET);
    if (node)
        node->target = target;
    return target->object;
}

void target_lost(struct target *target)
{
    while (target->listeners) {
        struct listener *listener = target->listeners;
        target->listeners = listener->next;
        free(listener);
    }
    *(target->previous ? &target->previous->next : &events.targets) = target->next;
    if (target->next)
        target->next->previous = target->previous;
    if (target->node)
        target->node->target = NULL;
    free(target);
}

static void mark_listeners(const struct target *target)
{
    for (const struct listener *listener = target->listeners; listener; listener = listener->next)
        js_mark(listener->function);
}

void target_reached(struct target *target)
{
    mark_listeners(target);
    if (target->node)
        tree_reached(target->node);
}

static bool waits_for_picture(const struct node *node)
{
    return node->name && node->picture && !node->picture->is_known;
}

/* The objects for the nodes of the page are made again when a script wants them, unless there is
 * something about them that would be lost. */
void events_mark(void)
{
    js_mark(events.target_prototype);
    js_mark(events.event_prototype);
    for (const struct target *target = events.targets; target; target = target->next) {
        if (target->kind == TARGET_DOCUMENT || target->kind == TARGET_WINDOW ||
            (target->node && (target->listeners || js_has_properties(target->object)) &&
             (node_is_in_page(target->node) || waits_for_picture(target->node))))
            js_mark(target->object);
    }
    if (events.window)
        mark_listeners(events.window);
}

/* Functions that are called as they are mean the window. */
static struct target *need_target(js_value value)
{
    if (js_is_nothing(value) || value == js_global())
        return events.window;
    struct target *target = js_host_data(value, OBJECT_TARGET);
    if (!target)
        js_throw(JS_TYPE_ERROR, "events cannot happen to this object");
    return target;
}

/* --- Functions that wait for events ------------------------------------------------------ */

static const struct atom *type_atom(const char *type)
{
    return page_atom(script_page(), (struct text){ type, strlen(type) });
}

static void look_at_type(const char *type)
{
    events.follows_mouse |= strncmp(type, "mouse", 5) == 0 || strncmp(type, "pointer", 7) == 0;
}

static struct listener *add_listener(struct target *target, const struct atom *type,
                                     js_value function)
{
    struct listener *listener = malloc(sizeof(*listener)), **end = &target->listeners;
    if (!listener)
        memory_leave();
    *listener = (struct listener){ .type = type, .function = function,
                                   .number = ++events.last_number };
    while (*end)
        end = &(*end)->next;
    *end = listener;
    look_at_type(type->text);
    return listener;
}

/* Those that have been removed are only freed when nobody goes through the lists. */
static void clean_up(void)
{
    if (events.depth > 0 || !events.has_removed)
        return;
    events.has_removed = false;
    for (struct target *target = events.targets; target; target = target->next) {
        for (struct listener **link = &target->listeners; *link;) {
            struct listener *listener = *link;
            if (listener->is_removed) {
                *link = listener->next;
                free(listener);
            } else {
                link = &listener->next;
            }
        }
    }
}

static void remove_listener(struct listener *listener)
{
    listener->is_removed = events.has_removed = true;
    clean_up();
}

static bool option_is_set(js_value options, const char *name)
{
    return js_is(options, JS_OBJECT) && js_to_boolean(js_get(options, name));
}

static struct listener *find_listener(struct target *target, const struct atom *type,
                                      js_value function, bool captures)
{
    for (struct listener *listener = target->listeners; listener; listener = listener->next) {
        if (!listener->is_removed && !listener->is_handler && listener->type == type &&
            listener->function == function && listener->captures == captures)
            return listener;
    }
    return NULL;
}

JS_FUNCTION(add_event_listener)
{
    struct target *target = need_target(self);
    js_value options = arguments[2];
    bool captures = options == JS_TRUE || option_is_set(options, "capture");
    if (!js_is(arguments[1], JS_OBJECT))
        return JS_UNDEFINED;
    bool is_once = option_is_set(options, "once"), is_passive = option_is_set(options, "passive");
    const struct atom *type = type_atom(value_text(arguments[0]));
    if (find_listener(target, type, arguments[1], captures))
        return JS_UNDEFINED;
    struct listener *listener = add_listener(target, type, arguments[1]);
    listener->captures = captures;
    listener->is_once = is_once;
    listener->is_passive = is_passive;
    return JS_UNDEFINED;
}

JS_FUNCTION(remove_event_listener)
{
    struct target *target = need_target(self);
    bool captures = arguments[2] == JS_TRUE || option_is_set(arguments[2], "capture");
    struct listener *listener = find_listener(target, type_atom(value_text(arguments[0])),
                                              arguments[1], captures);
    if (listener)
        remove_listener(listener);
    return JS_UNDEFINED;
}

/* --- Functions such as `onclick` ------------------------------------------------------------ */

static const char *const handlers[] = {
    "onabort", "onanimationend", "onbeforeunload", "onblur", "oncanplay", "onchange", "onclick",
    "onclose", "oncontextmenu", "oncopy", "oncut", "ondblclick", "ondrag", "ondragend",
    "ondragenter", "ondragleave", "ondragover", "ondragstart", "ondrop", "onended", "onerror", "onfocus",
    "onfocusin", "onfocusout", "onhashchange", "oninput", "oninvalid", "onkeydown", "onkeypress",
    "onkeyup", "onload", "onloadend", "onloadstart", "onmessage", "onmessageerror", "onmousedown", "onmouseenter",
    "onmouseleave", "onmousemove",
    "onmouseout", "onmouseover", "onmouseup", "onpagehide", "onpageshow", "onpaste",
    "onpointerdown", "onpointermove", "onpointerup", "onpopstate", "onprogress", "onreadystatechange", "onreset",
    "onresize", "onscroll", "onselect", "onstorage", "onsubmit", "ontimeout", "ontoggle", "ontouchend",
    "ontouchmove", "ontouchstart", "ontransitionend", "onunload", "onwheel",
};

#define HANDLERS ((int)(sizeof(handlers) / sizeof(handlers[0])))

static struct listener *find_handler(const struct target *target, const struct atom *type)
{
    struct listener *listener = target ? target->listeners : NULL;
    while (listener && (!listener->is_handler || listener->is_removed || listener->type != type))
        listener = listener->next;
    return listener;
}

/* The attributes of <body> for these are for the window. */
static bool is_for_window(const struct node *node, const struct atom *type)
{
    static const char *const types[] = { "blur", "error", "focus", "hashchange", "load", "message",
                                         "messageerror",
                                         "pagehide", "pageshow", "popstate", "resize", "scroll",
                                         "storage", "unload", "beforeunload" };
    if (!node || node != script_page()->body)
        return false;
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
        if (strcmp(type->text, types[i]) == 0)
            return true;
    }
    return false;
}

struct compiling {
    const char *text, *name;
    js_value function;
};

static void compile(void *context)
{
    struct compiling *compiling = context;
    compiling->function = js_compile_function("event", compiling->text, strlen(compiling->text),
                                              compiling->name, 1);
}

/* If there is no function yet, but an attribute, make one of that. */
static void use_attribute(struct target *target, struct node *node, const struct atom *type)
{
    char name[40];
    if (!node || !node->name || type->length > sizeof(name) - 3 || find_handler(target, type))
        return;
    snprintf(name, sizeof(name), "on%s", type->text);
    const char *text = node_attribute(node, name);
    if (!text)
        return;
    if (!target)
        target = js_host_data(node_object(node), OBJECT_TARGET);
    struct compiling compiling = { text, name, JS_NULL };
    script_call(compile, &compiling);
    struct listener *listener = add_listener(target, type, compiling.function);
    listener->is_handler = true;
    listener->number = 0; /* as if it had been there from the start */
}

/* The target for a property such as `onclick`. */
static struct target *handler_target(js_value object, const struct atom *type)
{
    struct target *target = need_target(object);
    return is_for_window(target->node, type) ? events.window : target;
}

static void look_for_attribute(struct target *target, const struct atom *type)
{
    struct node *body = script_page()->body;
    if (target->kind == TARGET_NODE && !is_for_window(target->node, type))
        use_attribute(target, target->node, type);
    else if (target->kind == TARGET_WINDOW && is_for_window(body, type))
        use_attribute(target, body, type);
}

JS_FUNCTION(get_handler)
{
    const struct atom *type = type_atom(handlers[option] + 2);
    struct target *target = handler_target(self, type);
    look_for_attribute(target, type);
    struct listener *listener = find_handler(target, type);
    return listener ? listener->function : JS_NULL;
}

JS_FUNCTION(set_handler)
{
    const struct atom *type = type_atom(handlers[option] + 2);
    struct target *target = handler_target(self, type);
    struct listener *listener = find_handler(target, type);
    bool is_function = js_is_function(arguments[0]);
    if (is_function && listener)
        listener->function = arguments[0];
    else if (is_function)
        add_listener(target, type, arguments[0])->is_handler = true;
    else if (listener)
        remove_listener(listener);
    if (target->node && !is_function)
        node_set_attribute(script_page(), target->node, handlers[option], NULL);
    return JS_UNDEFINED;
}

void events_add_handlers(js_value prototype)
{
    for (int i = 0; i < HANDLERS; i++) {
        const struct js_member member = { handlers[i], get_handler, -1, i, set_handler };
        js_add_members(prototype, &member, 1);
    }
}

void event_attribute_changed(struct node *node, const char *name)
{
    if (strncmp(name, "on", 2) != 0)
        return;
    struct listener *listener = find_handler(node->target, type_atom(name + 2));
    if (listener)
        remove_listener(listener); /* it is made again when it is needed */
    look_at_type(name + 2);
}

void events_look_for(const struct node *top)
{
    for (const struct node *node = top; node; node = node_next(node, top)) {
        for (const struct attribute *a = node->name ? node->attributes : NULL; a; a = a->next) {
            if (strncmp(a->name->text, "on", 2) == 0)
                look_at_type(a->name->text + 2);
        }
    }
}

/* --- The events themselves --------------------------------------------------------------- */

static struct page_event *need_event(js_value value)
{
    struct page_event *event = js_host_data(value, OBJECT_EVENT);
    if (!event)
        js_throw(JS_TYPE_ERROR, "this is no event");
    return event;
}

static js_value new_event(js_value prototype, const char *type)
{
    struct page_event *event = malloc(sizeof(*event));
    if (!event)
        memory_leave();
    *event = (struct page_event){ .time = (double)uptime() };
    js_value object = js_host_object(prototype, event, OBJECT_EVENT);
    js_set(object, "type", js_word(type));
    js_set(object, "target", JS_NULL);
    js_set(object, "currentTarget", JS_NULL);
    return object;
}

/* What the classes of events know besides that. */
static const char *const details[] = {
    "detail", "key", "code", "keyCode", "which", "charCode", "location", "repeat", "clientX",
    "clientY", "x", "y", "pageX", "pageY", "offsetX", "offsetY", "screenX", "screenY", "button",
    "buttons", "ctrlKey", "shiftKey", "altKey", "metaKey", "relatedTarget", "data", "inputType",
    "deltaX", "deltaY", "state", "newURL", "oldURL", "message", "submitter", "pointerId",
    "pointerType", "origin",
};

JS_FUNCTION(event_new)
{
    js_value prototype = js_made_prototype(events.event_prototype);
    js_value object = new_event(prototype, value_text(arguments[0])), options = arguments[1];
    struct page_event *event = need_event(object);
    event->bubbles = option_is_set(options, "bubbles");
    event->cancelable = option_is_set(options, "cancelable");
    for (size_t i = 0; js_is(options, JS_OBJECT) && i < sizeof(details) / sizeof(details[0]);
         i++) {
        js_value value = js_get(options, details[i]);
        if (value != JS_UNDEFINED)
            js_set(object, details[i], value);
    }
    return object;
}

/* The old way to make an event, after document.createEvent(). */
JS_FUNCTION(event_init)
{
    struct page_event *event = need_event(self);
    js_set(self, "type", js_word(value_text(arguments[0])));
    event->bubbles = js_to_boolean(arguments[1]);
    event->cancelable = js_to_boolean(arguments[2]);
    if (option)
        js_set(self, "detail", arguments[3]);
    return JS_UNDEFINED;
}

enum event_part { EVENT_BUBBLES, EVENT_CANCELABLE, EVENT_PREVENTED, EVENT_NOT_PREVENTED, EVENT_PHASE,
                  EVENT_TIME, EVENT_TRUSTED, EVENT_STOPPED, EVENT_FALSE };

JS_FUNCTION(event_get)
{
    const struct page_event *event = need_event(self);
    switch ((enum event_part)option) {
    case EVENT_BUBBLES:       return js_boolean(event->bubbles);
    case EVENT_CANCELABLE:    return js_boolean(event->cancelable);
    case EVENT_PREVENTED:     return js_boolean(event->is_prevented);
    case EVENT_NOT_PREVENTED: return js_boolean(!event->is_prevented);
    case EVENT_PHASE:         return js_number(event->phase);
    case EVENT_TIME:          return js_number(event->time);
    case EVENT_TRUSTED:       return js_boolean(event->is_trusted);
    case EVENT_STOPPED:       return js_boolean(event->is_stopped);
    default:                  return JS_FALSE;
    }
}

JS_FUNCTION(event_prevent)
{
    struct page_event *event = need_event(self);
    event->is_prevented |= event->cancelable && !event->is_passive;
    return JS_UNDEFINED;
}

JS_FUNCTION(event_stop)
{
    struct page_event *event = need_event(self);
    event->is_stopped = true;
    event->is_stopped_here |= option;
    return JS_UNDEFINED;
}

/* The old names of these two: returnValue = false, and cancelBubble = true. */
JS_FUNCTION(event_set_return)
{
    return js_to_boolean(arguments[0]) ? JS_UNDEFINED : event_prevent(self, arguments, 0, 0);
}

JS_FUNCTION(event_set_stopped)
{
    return js_to_boolean(arguments[0]) ? event_stop(self, arguments, 0, 0) : JS_UNDEFINED;
}

/* --- On the way ------------------------------------------------------------------------------- */

struct path {
    struct stop {
        struct node *node; /* or NULL for these: */
        struct target *target;
    } stops[MAX_PATH]; /* from the inside to the outside */
    int count;
};

struct calling {
    js_value function, self, event, result;
};

static void call_listener(void *context)
{
    struct calling *calling = context;
    js_value function = calling->function, self = calling->self;
    if (function == JS_NULL)
        return; /* there was something wrong with it */
    if (!js_is_function(function)) {
        self = function;
        function = js_get(function, "handleEvent");
    }
    calling->result = js_call(function, self, &calling->event, 1);
}

/* Call what waits for the event at one place. */
static void visit(const struct stop *stop, js_value object, struct page_event *event,
                  const struct atom *type, bool captures, unsigned last_number)
{
    struct target *target = stop->node ? stop->node->target : stop->target;
    if (!captures && target)
        look_for_attribute(target, type);
    else if (!captures && !is_for_window(stop->node, type))
        use_attribute(NULL, stop->node, type);
    target = stop->node ? stop->node->target : stop->target;
    if (!target)
        return;
    js_value self = target->kind == TARGET_WINDOW ? js_global() : target->object;
    js_set(object, "currentTarget", self);
    for (struct listener *listener = target->listeners; listener; listener = listener->next) {
        if (listener->is_removed || listener->type != type || listener->captures != captures ||
            listener->number > last_number || event->is_stopped_here)
            continue;
        struct calling calling = { listener->function, self, object, JS_UNDEFINED };
        bool is_handler = listener->is_handler;
        event->is_passive = listener->is_passive;
        if (listener->is_once)
            remove_listener(listener);
        script_call(call_listener, &calling);
        event->is_passive = false;
        if (is_handler && calling.result == JS_FALSE && event->cancelable)
            event->is_prevented = true;
    }
}

static void find_path(struct path *path, struct target *target, const char *type)
{
    path->count = 0;
    if (target->kind != TARGET_NODE) {
        path->stops[path->count++].target = target;
        if (target->kind == TARGET_DOCUMENT)
            path->stops[path->count++].target = events.window;
        return;
    }
    bool is_in_page = node_is_in_page(target->node);
    for (struct node *node = target->node; node && path->count < MAX_PATH - 2; node = node->parent)
        path->stops[path->count++].node = node;
    if (!is_in_page)
        return;
    path->stops[path->count++].target = events.document;
    if (strcmp(type, "load") != 0) /* so that the window does not take it for its own */
        path->stops[path->count++].target = events.window;
}

/* Returns whether no script has prevented what would happen next. */
static bool dispatch(js_value object, struct target *target)
{
    struct page_event *event = need_event(object);
    struct path path = { 0 };
    size_t length;
    const struct atom *type = type_atom(js_to_text(js_get(object, "type"), &length));
    if (event->is_running)
        js_throw(JS_ERROR, "the event is already on its way");
    js_value self = target->kind == TARGET_WINDOW ? js_global() : target->object;
    js_set(object, "target", self);
    js_set(object, "srcElement", self);
    js_value before = js_get(js_global(), "event");
    js_set(js_global(), "event", object);
    event->is_running = true;
    event->is_stopped = event->is_stopped_here = event->is_prevented = false;
    find_path(&path, target, type->text);
    unsigned last_number = events.last_number;
    events.depth++;
    for (int i = path.count - 1; i >= 0 && !event->is_stopped; i--) {
        event->phase = i == 0 ? PHASE_AT_TARGET : PHASE_CAPTURING;
        visit(&path.stops[i], object, event, type, true, last_number);
    }
    for (int i = 0; i < path.count && !event->is_stopped && (i == 0 || event->bubbles); i++) {
        event->phase = i == 0 ? PHASE_AT_TARGET : PHASE_BUBBLING;
        visit(&path.stops[i], object, event, type, false, last_number);
    }
    events.depth--;
    event->is_running = false;
    event->phase = PHASE_NONE;
    js_set(object, "currentTarget", JS_NULL);
    js_set(js_global(), "event", before);
    clean_up();
    return !event->is_prevented;
}

JS_FUNCTION(dispatch_event)
{
    need_event(arguments[0]);
    return js_boolean(dispatch(arguments[0], need_target(self)));
}

JS_FUNCTION(event_path)
{
    struct page_event *event = need_event(self);
    struct path path;
    js_value result = js_new_array(), target = js_get(self, "target");
    size_t length;
    if (!event->is_running)
        return result;
    find_path(&path, need_target(target), js_to_text(js_get(self, "type"), &length));
    for (int i = 0; i < path.count; i++) {
        const struct stop *stop = &path.stops[i];
        js_append(result, stop->node ? node_object(stop->node)
                        : stop->target == events.window ? js_global() : stop->target->object);
    }
    return result;
}

/* --- What the browser tells ------------------------------------------------------------------- */

struct happening {
    const char *type;
    struct node *node; /* or NULL for the window */
    int flags;
    const struct pointer *pointer;
    int x, y; /* on the page */
    struct node *related;
    const struct key *key;
    bool goes_on; /* the result */
};

static js_value find_prototype(const char *name)
{
    js_value class = js_get(js_global(), name);
    js_value prototype = js_is(class, JS_OBJECT) ? js_get(class, "prototype") : JS_UNDEFINED;
    return js_is(prototype, JS_OBJECT) ? prototype : events.event_prototype;
}

static void set_numbers(js_value object, const char *const names[], const int values[], int count)
{
    for (int i = 0; i < count; i++)
        js_set(object, names[i], js_number(values[i]));
}

static void describe_pointer(js_value object, const struct happening *happening)
{
    static const char *const names[] = {
        "clientX", "clientY", "x", "y", "pageX", "pageY", "screenX", "screenY", "offsetX", "offsetY",
        "button", "buttons", "detail", "deltaX", "deltaY", "movementX", "movementY", "deltaMode",
    };
    const struct pointer *pointer = happening->pointer;
    const struct box *box = happening->node ? happening->node->box : NULL;
    int left, top, x = happening->x, y = happening->y;
    browser_position(&left, &top);
    int view_x = unzoomed(x - left), view_y = unzoomed(y - top);
    bool is_pressed = pointer->action == POINTER_PRESSED || pointer->action == POINTER_RELEASED;
    int button = !is_pressed || pointer->button == BUTTON_LEFT ? 0
               : pointer->button == BUTTON_RIGHT ? 2 : 1;
    const int values[] = {
        view_x, view_y, view_x, view_y, unzoomed(x), unzoomed(y), view_x, view_y,
        unzoomed(x - (box ? box->x : 0)), unzoomed(y - (box ? box->y : 0)), button,
        (pointer->held & BUTTON_LEFT ? 1 : 0) | (pointer->held & BUTTON_RIGHT ? 2 : 0),
        pointer->twice ? 2 : 1, 0, pointer->action == POINTER_WHEEL ? pointer->wheel * 100 : 0, 0,
        0, 0,
    };
    set_numbers(object, names, values, sizeof(values) / sizeof(values[0]));
    js_set(object, "relatedTarget", node_object(happening->related));
    if (strncmp(happening->type, "pointer", 7) == 0) {
        js_set(object, "pointerId", js_number(1));
        js_set(object, "pointerType", js_word("mouse"));
        js_set(object, "isPrimary", JS_TRUE);
    }
}

static const struct {
    int code;
    const char *name;
    int number; /* what it has been called in the past */
} special_keys[] = {
    { KEY_ENTER, "Enter", 13 }, { '\t', "Tab", 9 }, { KEY_ESCAPE, "Escape", 27 },
    { KEY_BACKSPACE, "Backspace", 8 }, { KEY_UP, "ArrowUp", 38 }, { KEY_DOWN, "ArrowDown", 40 },
    { KEY_LEFT, "ArrowLeft", 37 }, { KEY_RIGHT, "ArrowRight", 39 }, { KEY_HOME, "Home", 36 },
    { KEY_END, "End", 35 }, { KEY_PAGE_UP, "PageUp", 33 }, { KEY_PAGE_DOWN, "PageDown", 34 },
    { KEY_DELETE, "Delete", 46 },
};

static void describe_key(js_value object, const struct happening *happening)
{
    const struct key *key = happening->key;
    char name[24] = "Unidentified", code[24] = "";
    int number = 0, c = key->code;
    bool is_special = false, is_ctrl = key->ctrl, is_shift = key->shift;
    for (size_t i = 0; i < sizeof(special_keys) / sizeof(special_keys[0]); i++) {
        if (special_keys[i].code != c)
            continue;
        snprintf(name, sizeof(name), "%s", special_keys[i].name);
        snprintf(code, sizeof(code), "%s", special_keys[i].name);
        number = special_keys[i].number;
        is_special = true;
    }
    if (!is_special && c > 0 && c < ' ') {
        c += 'a' - 1;
        is_ctrl = true;
    }
    if (!is_special && c >= ' ' && c < 0x7F) {
        bool is_capital = c >= 'A' && c <= 'Z';
        is_shift |= is_capital;
        snprintf(name, sizeof(name), "%c", c);
        number = is_letter((char)c) ? c - (is_capital ? 0 : 'a' - 'A') : is_digit((char)c) ? c : 0;
        if (is_letter((char)c))
            snprintf(code, sizeof(code), "Key%c", number);
        else if (is_digit((char)c))
            snprintf(code, sizeof(code), "Digit%c", c);
        else if (c == ' ') {
            snprintf(code, sizeof(code), "Space");
            number = ' ';
        }
    }
    bool is_press = strcmp(happening->type, "keypress") == 0;
    int character = c == KEY_ENTER ? 13 : c;
    js_set(object, "key", js_word(name));
    js_set(object, "code", js_word(code));
    js_set(object, "keyCode", js_number(is_press ? character : number));
    js_set(object, "which", js_number(is_press ? character : number));
    js_set(object, "charCode", js_number(is_press ? character : 0));
    js_set(object, "ctrlKey", js_boolean(is_ctrl));
    js_set(object, "shiftKey", js_boolean(is_shift));
    js_set(object, "altKey", JS_FALSE);
    js_set(object, "metaKey", JS_FALSE);
    js_set(object, "repeat", JS_FALSE);
}

static void happen(void *context)
{
    struct happening *happening = context;
    const char *class = happening->pointer ? "MouseEvent" : happening->key ? "KeyboardEvent"
                                                                           : "Event";
    if (strcmp(happening->type, "popstate") == 0)
        class = "PopStateEvent";
    js_value object = new_event(find_prototype(class), happening->type);
    struct page_event *event = need_event(object);
    event->bubbles = happening->flags & EVENT_GOES_UP;
    event->cancelable = happening->flags & EVENT_CAN_BE_PREVENTED;
    event->is_trusted = true;
    if (happening->pointer)
        describe_pointer(object, happening);
    if (happening->pointer || happening->key)
        js_set(object, "view", js_global());
    if (happening->pointer) {
        js_set(object, "ctrlKey", JS_FALSE);
        js_set(object, "shiftKey", JS_FALSE);
        js_set(object, "altKey", JS_FALSE);
        js_set(object, "metaKey", JS_FALSE);
    }
    if (happening->key)
        describe_key(object, happening);
    if (strcmp(happening->type, "popstate") == 0)
        js_set(object, "state", js_get(js_get(js_global(), "history"), "state"));
    struct target *target = events.window;
    if (happening->flags & EVENT_FOR_DOCUMENT)
        target = events.document;
    else if (happening->node)
        target = js_host_data(node_object(happening->node), OBJECT_TARGET);
    happening->goes_on = dispatch(object, target);
}

static bool tell(struct happening happening)
{
    happening.goes_on = true;
    script_call(happen, &happening);
    return happening.goes_on;
}

bool event_simple(const char *type, struct node *node, int flags)
{
    return tell((struct happening){ .type = type, .node = node, .flags = flags });
}

bool event_pointer(const char *type, struct node *node, int flags, const struct pointer *pointer,
                   int x, int y, struct node *related)
{
    return tell((struct happening){ .type = type, .node = node, .flags = flags,
                                    .pointer = pointer, .x = x, .y = y, .related = related });
}

bool event_key(const char *type, struct node *node, const struct key *key)
{
    return tell((struct happening){ .type = type, .node = node,
                                    .flags = EVENT_GOES_UP | EVENT_CAN_BE_PREVENTED, .key = key });
}

#define MAX_COPIES 64 /* of one picture, that get an event */

void event_picture(const struct picture *picture)
{
    struct page *page = script_page();
    struct node *nodes[MAX_COPIES];
    int count = 0;
    if (!page)
        return;
    for (struct node *node = page->root; node && count < MAX_COPIES;
         node = node_next(node, page->root)) {
        if (node->name && node->tag == TAG_IMG && node->picture == picture)
            nodes[count++] = node;
    }
    for (struct target *target = events.targets; target && count < MAX_COPIES;
         target = target->next) { /* those that are not in the page */
        struct node *node = target->node;
        if (node && node->name && node->tag == TAG_IMG && node->picture == picture &&
            !node_is_in_page(node))
            nodes[count++] = node;
    }
    for (int i = 0; i < count; i++)
        event_simple(picture->state == PICTURE_FAILED ? "error" : "load", nodes[i], 0);
}

bool events_follow_mouse(void)
{
    return events.follows_mouse;
}

/* --- At the start ----------------------------------------------------------------------------- */

js_value event_target_prototype(void)
{
    return events.target_prototype;
}

JS_FUNCTION(target_new)
{
    return target_object(TARGET_OTHER, NULL, js_made_prototype(events.target_prototype));
}

void events_open(void)
{
    static const struct js_member target_members[] = {
        { "addEventListener", add_event_listener, 3 },
        { "removeEventListener", remove_event_listener, 3 },
        { "dispatchEvent", dispatch_event, 1 },
    };
    static const struct js_member event_members[] = {
        { "preventDefault", event_prevent, 0 },
        { "stopPropagation", event_stop, 0, false },
        { "stopImmediatePropagation", event_stop, 0, true },
        { "composedPath", event_path, 0 },
        { "initEvent", event_init, 3, false },
        { "initCustomEvent", event_init, 4, true },
        { "getModifierState", event_get, 1, EVENT_FALSE },
        { "bubbles", event_get, -1, EVENT_BUBBLES },
        { "cancelable", event_get, -1, EVENT_CANCELABLE },
        { "defaultPrevented", event_get, -1, EVENT_PREVENTED },
        { "returnValue", event_get, -1, EVENT_NOT_PREVENTED, event_set_return },
        { "cancelBubble", event_get, -1, EVENT_STOPPED, event_set_stopped },
        { "eventPhase", event_get, -1, EVENT_PHASE },
        { "timeStamp", event_get, -1, EVENT_TIME },
        { "isTrusted", event_get, -1, EVENT_TRUSTED },
        { "composed", event_get, -1, EVENT_FALSE },
    };
    static const struct {
        const char *name, *parent;
    } classes[] = {
        { "CustomEvent", NULL }, { "UIEvent", NULL }, { "MouseEvent", "UIEvent" },
        { "PointerEvent", "MouseEvent" }, { "WheelEvent", "MouseEvent" },
        { "KeyboardEvent", "UIEvent" }, { "FocusEvent", "UIEvent" }, { "InputEvent", "UIEvent" },
        { "TouchEvent", "UIEvent" }, { "SubmitEvent", NULL }, { "MessageEvent", NULL },
        { "PopStateEvent", NULL }, { "HashChangeEvent", NULL }, { "ErrorEvent", NULL },
        { "ProgressEvent", NULL }, { "StorageEvent", NULL },
    };
    memset(&events, 0, sizeof(events));
    events.target_prototype = js_add_class("EventTarget", target_new, 0, JS_UNDEFINED);
    JS_ADD_MEMBERS(events.target_prototype, target_members);
    events.event_prototype = js_add_class("Event", event_new, 1, JS_UNDEFINED);
    JS_ADD_MEMBERS(events.event_prototype, event_members);
    for (size_t i = 0; i < sizeof(classes) / sizeof(classes[0]); i++) {
        js_value parent = classes[i].parent ? find_prototype(classes[i].parent)
                                            : events.event_prototype;
        js_value prototype = js_add_class(classes[i].name, event_new, 1, parent);
        if (i == 0) /* only this one always has details */
            js_set(prototype, "detail", JS_NULL);
    }
    js_value window = js_add_class("Window", NULL, 0, events.target_prototype);
    js_set_global_prototype(window);
    events_add_handlers(js_global());
    target_object(TARGET_WINDOW, NULL, window);
    events.window = events.targets;
}

void events_close(void)
{
    memset(&events, 0, sizeof(events));
}

void events_start(js_value document)
{
    events.document = js_host_data(document, OBJECT_TARGET);
}
