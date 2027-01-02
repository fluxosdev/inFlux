#include "scripts.h"

/*
 * Running the scripts of a page. The whole page is there before the first one runs, but otherwise
 * they have the order that they should have: first those that are in the text, one after the other,
 * then those with `defer`. Those with `async` can come at any time.
 */

#define TIME_LIMIT 5000 /* in milliseconds, for what is done at once */
#define MAX_SCRIPTS 1000
#define MAX_REPORTS 200

struct script {
    struct script *next;
    struct node *node;
    const char *address; /* or NULL if it is in the page itself */
    enum { SCRIPT_IN_ORDER, SCRIPT_DEFERRED, SCRIPT_ASYNC, SCRIPT_ADDED } kind;
    enum { SCRIPT_NEW, SCRIPT_LOADING, SCRIPT_READY, SCRIPT_FAILED, SCRIPT_DONE } state;
    char *text; /* from malloc() */
    size_t length;
};

struct script_run {
    const struct script *script;
    struct script_run *parent;
    enum js_phase phase;
    uint64_t phase_start, elapsed[JS_PHASE_END];
    unsigned phases_seen;
};

static struct {
    bool is_off; /* the user does not want scripts */
    char *stack_start, *stack_end;

    struct page *page;
    bool is_open;
    int depth; /* how many functions below script_call() there are */
    enum js_failure failure;
    struct script_run *traced_run;
    int report_count;

    struct script *scripts;
    int count;
    struct script *current; /* the one that is running, if it is not just a function of it */
    struct script *last_written; /* where the next one from document.write() goes in the list */
    enum { STATE_READING, STATE_READ, STATE_COMPLETE } state;

    /* For document.write(). */
    struct output written;
    struct output inserted; /* what is just being put into the page */
    struct node *write_after;
    bool is_writing;  /* what is found now comes from there */
    bool has_cleared; /* the page has been replaced by what is written */
} world;

bool scripts_are_on(void)
{
    return !world.is_off;
}

void scripts_switch(bool is_on)
{
    world.is_off = !is_on;
}

void scripts_set_stack(char *start, char *end)
{
    world.stack_start = start;
    world.stack_end = end;
}

struct page *script_page(void)
{
    return world.page;
}

bool scripts_are_running(void)
{
    return world.depth > 0;
}

js_value text_value(const char *text)
{
    return js_word(text ? text : "");
}

const char *value_text(js_value value)
{
    size_t length;
    return value == JS_UNDEFINED ? "" : js_to_text(value, &length);
}

/* --- For the library ------------------------------------------------------------------ */

static void trace_phase(enum js_phase phase, void *context)
{
    struct script_run *run = context;
    uint64_t now = uptime();
    if (run->phase != JS_PHASE_END)
        run->elapsed[run->phase] = now - run->phase_start;
    run->phase = phase;
    if (phase != JS_PHASE_END) {
        run->phase_start = now;
        run->phases_seen |= 1u << phase;
    }
}

static _Noreturn void host_fail(enum js_failure failure)
{
    world.failure = failure;
    /* A time or heap limit bypasses the normal JavaScript exception handlers. */
    for (struct script_run *run = world.traced_run; run; run = run->parent)
        trace_phase(JS_PHASE_END, run);
    memory_leave();
}

static void *host_memory(size_t size)
{
    return memory_get(size, false);
}

static void host_mark(void)
{
    events_mark();
    dom_mark();
    elements_mark();
    globals_mark();
}

static void host_reached(void *data, int type)
{
    if (type == OBJECT_TARGET)
        target_reached(data);
    else if (type == OBJECT_LIST)
        list_reached(data);
    else if (type >= OBJECT_CLASSES && type <= OBJECT_COMPUTED_STYLE)
        tree_reached(data);
}

static void host_lost(void *data, int type)
{
    if (type == OBJECT_TARGET)
        target_lost(data);
    else if (type == OBJECT_LIST)
        list_lost(data);
    else if (type == OBJECT_EVENT)
        free(data);
}

/* Elements with an id are there as global variables. */
static bool host_find(const char *name, js_value *value)
{
    struct page *page = world.page;
    struct node *node = find_id(page->root, page_atom(page, (struct text){ name, strlen(name) }));
    if (node)
        *value = node_object(node);
    return node;
}

static void host_report(const char *message)
{
    if (world.report_count++ < MAX_REPORTS)
        fdprintf(STDERR, "browser: %s\n", message);
}

/* --- Calling scripts ------------------------------------------------------------------- */

static void forget_scripts(void)
{
    for (struct script *script = world.scripts; script; script = script->next)
        free(script->text); /* the rest is in the memory of the page */
    world.scripts = world.current = world.last_written = NULL;
    world.count = 0;
}

void scripts_close(void)
{
    if (world.is_open) {
        world.is_open = false;
        requests_close();
        js_close();
        globals_close();
        events_close();
        forget_scripts();
        for (struct node *node = world.page->root; node; node = node_next(node, world.page->root))
            node->target = NULL;
    }
    world.page = NULL;
    world.depth = 0;
    world.traced_run = NULL;
    free(world.written.text); /* they can be very large */
    free(world.inserted.text);
    world.written = world.inserted = (struct output){ 0 };
}

/* They have been left in the middle of something, so there is no way to go on. */
static void give_up(void)
{
    if (browser_trace)
        fdprintf(STDERR, "browser trace: scripts stopped reason=%s\n",
                 world.failure == JS_NO_TIME ? "execution limit" : "memory limit or setup failure");
    scripts_close();
    browser_changed();
    browser_tell(world.failure == JS_NO_TIME
                     ? "The scripts of this page have been stopped, as they took too long."
                     : "The scripts of this page have been stopped, as they need too much memory.");
}

struct call {
    void (*work)(void *context);
    void *context;
    bool is_done;
};

static void call_from_outside(void *context)
{
    struct call *call = context;
    js_value exception;
    call->is_done = js_attempt(call->work, call->context, &exception);
    if (!call->is_done)
        js_report(exception);
    js_run_jobs();
    script_finish_writing();
}

bool script_call(void (*work)(void *context), void *context)
{
    js_value exception;
    if (!world.is_open)
        return false;
    if (world.depth > 0) {
        if (js_attempt(work, context, &exception))
            return true;
        js_report(exception);
        return false;
    }
    struct call call = { work, context, false };
    world.failure = JS_NO_MEMORY;
    world.depth++;
    js_start_time();
    struct script_run *timing = world.traced_run;
    if (!with_memory(call_from_outside, &call)) {
        if (timing)
            trace_phase(JS_PHASE_END, timing);
        give_up();
        return false;
    }
    world.depth--;
    return call.is_done;
}

/* --- document.write() -------------------------------------------------------------------- */

static void insert_all_written(void *context)
{
    (void)context;
    world.write_after = insert_written(world.write_after, world.inserted.text,
                                       world.inserted.length);
}

void script_finish_writing(void)
{
    if (world.written.length == 0 || world.is_writing)
        return;
    world.inserted = world.written;
    world.written = (struct output){ 0 };
    world.is_writing = true;
    script_call(insert_all_written, NULL);
    world.is_writing = false;
    free(world.inserted.text); /* it is gone already if the memory has run out */
    world.inserted = (struct output){ 0 };
}

JS_FUNCTION(document_write)
{
    struct node *body = world.page->body;
    bool is_late = world.state != STATE_READING;
    if (is_late && world.current)
        return JS_UNDEFINED; /* one that came later must not replace the page */
    if (is_late && !world.has_cleared && body) {
        world.has_cleared = true;
        world.write_after = NULL;
        js_set(node_object(body), "textContent", js_word(""));
    }
    for (int i = 0; i < count; i++) {
        size_t length;
        const char *text = js_to_text(arguments[i], &length);
        put(&world.written, text, length);
    }
    if (option)
        put_text(&world.written, "\n");
    if (world.written.is_partial)
        memory_leave();
    return JS_UNDEFINED;
}

/* document.open() and document.close(): the next text that is written replaces the page. */
JS_FUNCTION(document_start)
{
    script_finish_writing();
    world.has_cleared = false;
    return option ? node_object(world.page->root) : JS_UNDEFINED;
}

/* --- Each script ---------------------------------------------------------------------------- */

static bool is_javascript(const struct node *node)
{
    static const char *const types[] = {
        "text/javascript", "application/javascript", "text/ecmascript", "application/ecmascript",
        "application/x-javascript", "text/x-javascript", "text/jscript",
    };
    const char *type = node_attribute(node, "type");
    struct text text = { type, type ? strlen(type) : 0 };
    text = text_trim(text);
    if (text.length == 0)
        return true;
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
        if (text_is(text, types[i]))
            return true;
    }
    return false;
}

static void run_text(void *context)
{
    struct script_run *run = context;
    const struct script *script = run->script;
    const char *name = script->address ? script->address : "the page";
    if (browser_trace)
        js_run_traced(script->text, script->length, name, 1, trace_phase, run);
    else
        js_run(script->text, script->length, name, 1);
}

static void run(struct script *script)
{
    struct script *before = world.current;
    struct node *node = script->node, *written_before = world.write_after;
    bool is_there = script->state == SCRIPT_READY;
    script->state = SCRIPT_DONE;
    if (is_there) {
        bool is_first = world.state == STATE_READING;
        world.current = world.last_written = script;
        if (is_first)
            world.write_after = node;
        char address[256];
        uint64_t started = 0;
        struct script_run timing = { .script = script, .parent = world.traced_run,
                                     .phase = JS_PHASE_END };
        if (browser_trace) {
            trace_address(script->address ? script->address : "(inline)", address, sizeof(address));
            started = uptime();
            world.traced_run = &timing;
        }
        bool ran = script_call(run_text, &timing);
        if (browser_trace) {
            trace_phase(JS_PHASE_END, &timing);
            uint64_t total = uptime() - started;
            world.traced_run = world.is_open ? timing.parent : NULL;
            char times[JS_PHASE_END][24];
            for (int i = 0; i < JS_PHASE_END; i++) {
                if (timing.phases_seen & (1u << i))
                    snprintf(times[i], sizeof(times[i]), "%lums", timing.elapsed[i]);
                else
                    snprintf(times[i], sizeof(times[i]), "-");
            }
            fdprintf(STDERR, "browser trace: script execution %s elapsed=%lums parse=%s compile=%s "
                     "execute=%s source=%s\n", ran ? "finished" : "failed", total, times[JS_PARSE],
                     times[JS_COMPILE], times[JS_EXECUTE], address);
        }
        if (!world.is_open)
            return;
        world.current = before;
        if (is_first)
            world.write_after = written_before;
        free(script->text);
        script->text = NULL;
    }
    if (script->address)
        event_simple(is_there ? "load" : "error", node, 0);
}

/* The next script whose turn it is, or NULL. */
static struct script *next_ready(void)
{
    bool waits[] = { false, false, false, false };
    for (struct script *script = world.scripts; script; script = script->next) {
        bool is_ready = script->state == SCRIPT_READY || script->state == SCRIPT_FAILED;
        if (script->state == SCRIPT_DONE)
            continue;
        if (is_ready && script->kind != SCRIPT_DEFERRED && !waits[script->kind])
            return script;
        waits[script->kind] = script->kind != SCRIPT_ASYNC;
    }
    if (waits[SCRIPT_IN_ORDER])
        return NULL;
    for (struct script *script = world.scripts; script; script = script->next) {
        if (script->kind == SCRIPT_DEFERRED && script->state != SCRIPT_DONE)
            return script->state >= SCRIPT_READY ? script : NULL;
    }
    return NULL;
}

static bool is_waiting_for(int kind)
{
    for (const struct script *script = world.scripts; script; script = script->next) {
        if (script->kind == (unsigned)kind && script->state != SCRIPT_DONE)
            return true;
    }
    return false;
}

static void run_ready(void)
{
    if (world.depth > 0)
        return;
    for (struct script *script; world.is_open && (script = next_ready());)
        run(script);
    if (!world.is_open || world.state != STATE_READING || is_waiting_for(SCRIPT_IN_ORDER) ||
        is_waiting_for(SCRIPT_DEFERRED))
        return;
    world.state = STATE_READ;
    event_simple("readystatechange", NULL, EVENT_FOR_DOCUMENT);
    event_simple("DOMContentLoaded", NULL, EVENT_FOR_DOCUMENT | EVENT_GOES_UP);
}

/* The text in the element itself. */
static void read_inside(struct script *script)
{
    struct output text = { 0 };
    for (const struct node *child = script->node->first; child; child = child->next)
        put(&text, child->text, child->length);
    if (text.is_partial) {
        free(text.text);
        memory_leave();
    }
    script->text = text.text;
    script->length = text.length;
    script->state = SCRIPT_READY;
}

static void add_to_list(struct script *script)
{
    struct script **end = &world.scripts;
    if (world.is_writing && world.last_written)
        end = &world.last_written->next;
    else
        while (*end)
            end = &(*end)->next;
    script->next = *end;
    *end = script;
    if (world.is_writing)
        world.last_written = script;
    world.count++;
}

/* `is_first` is for those that are in the page from the start. */
static void find_script(struct node *node, bool is_first)
{
    struct page *page = world.page;
    const char *source = node_attribute(node, "src");
    if (node->has_run || (!source && !node->first) || world.count >= MAX_SCRIPTS)
        return;
    if (!is_javascript(node)) {
        const char *type = node_attribute(node, "type");
        if (browser_trace && type && text_is(text_trim((struct text){ type, strlen(type) }), "module"))
            fdprintf(STDERR, "browser trace: script skipped reason=JavaScript modules are unsupported\n");
        return;
    }
    node->has_run = true;
    is_first |= world.is_writing && world.state == STATE_READING;
    struct script *script = arena_get(&page->arena, sizeof(*script));
    script->node = node;
    script->kind = !is_first ? SCRIPT_ADDED : SCRIPT_IN_ORDER;
    if (!source) {
        read_inside(script);
        if (is_first || world.is_writing) {
            add_to_list(script);
            return;
        }
        run(script);
        return;
    }
    char address[URL_SIZE];
    if (!url_resolve(page->base, source, address))
        script->state = SCRIPT_FAILED;
    script->address = arena_copy(&page->arena, address, strlen(address));
    if (node_attribute(node, "async"))
        script->kind = SCRIPT_ASYNC;
    else if (is_first && !world.is_writing && node_attribute(node, "defer"))
        script->kind = SCRIPT_DEFERRED;
    add_to_list(script);
}

void script_found(struct node *node)
{
    find_script(node, false);
}

/* --- Loading them ----------------------------------------------------------------------------- */

struct script *scripts_next(void)
{
    struct script *script = world.scripts;
    while (script && script->state != SCRIPT_NEW)
        script = script->next;
    if (script)
        script->state = SCRIPT_LOADING;
    return script;
}

const char *script_address(const struct script *script)
{
    return script->address;
}

void script_loaded(struct script *script, char *text, size_t length)
{
    script->text = text;
    script->length = length;
    script->state = text ? SCRIPT_READY : SCRIPT_FAILED;
    run_ready();
}

void script_not_loaded(struct script *script)
{
    script->state = SCRIPT_NEW;
}

void scripts_load_no_more(void)
{
    for (struct script *script = world.scripts; script; script = script->next) {
        if (script->state == SCRIPT_NEW || script->state == SCRIPT_LOADING)
            script->state = SCRIPT_FAILED;
    }
}

bool scripts_are_missing(void)
{
    const struct script *script = world.scripts;
    while (script && script->state == SCRIPT_DONE)
        script = script->next;
    return script;
}

void scripts_all_loaded(void)
{
    if (!world.is_open || world.state != STATE_READ || world.depth > 0)
        return;
    world.state = STATE_COMPLETE;
    event_simple("readystatechange", NULL, EVENT_FOR_DOCUMENT);
    event_simple("load", NULL, 0);
    event_simple("pageshow", NULL, 0);
}

bool scripts_step(void)
{
    if (!world.is_open)
        return false;
    run_ready();
    bool timers = globals_step();
    bool requests = requests_step();
    return timers || requests || next_ready();
}

/* --- At the start ----------------------------------------------------------------------------- */

JS_FUNCTION(get_current)
{
    return node_object(world.current ? world.current->node : NULL);
}

JS_FUNCTION(get_ready_state)
{
    return js_word(world.state == STATE_READING ? "loading"
                   : world.state == STATE_READ ? "interactive" : "complete");
}

/* Whether there is anything in the page that needs scripts. */
static bool is_needed(const struct page *page)
{
    for (const struct node *node = page->root; node; node = node_next(node, page->root)) {
        if (!node->name)
            continue;
        if (node->tag == TAG_SCRIPT)
            return true;
        for (const struct attribute *a = node->attributes; a; a = a->next) {
            if (strncmp(a->name->text, "on", 2) == 0 ||
                (strcmp(a->name->text, "href") == 0 && url_has_scheme(a->value, "javascript")))
                return true;
        }
    }
    return false;
}

static void open_objects(void *context)
{
    static const struct js_member members[] = {
        { "currentScript", get_current, -1 },
        { "readyState", get_ready_state, -1 },
        { "write", document_write, 1, false },
        { "writeln", document_write, 1, true },
        { "open", document_start, 0, true },
        { "close", document_start, 0, false },
    };
    (void)context;
    events_open();
    dom_open();
    js_value document = js_get(js_global(), "document");
    events_start(document);
    JS_ADD_MEMBERS(document, members);
    js_value native = globals_open();
    js_value library = js_compile_function("native", script_library, strlen(script_library),
                                           "the library", 1);
    js_call(library, JS_UNDEFINED, &native, 1);
}

static void open_world(void *context)
{
    static struct js_host host;
    host = (struct js_host){
        .get_memory = host_memory, .fail = host_fail, .mark = host_mark, .reached = host_reached,
        .lost = host_lost, .find = host_find, .report = host_report,
        .stack_start = world.stack_start, .stack_end = world.stack_end, .time_limit = TIME_LIMIT,
    };
    js_open(&host);
    js_start_time();
    js_value exception;
    bool *is_done = context;
    *is_done = js_attempt(open_objects, NULL, &exception);
    if (!*is_done)
        js_report(exception);
    struct page *page = world.page;
    events_look_for(page->root);
    for (struct node *node = page->root; node; node = node_next(node, page->root)) {
        if (node->name && node->tag == TAG_SCRIPT)
            find_script(node, true);
    }
}

void scripts_open(struct page *page)
{
    bool is_done = false;
    if (!page->runs_scripts || !is_needed(page))
        return;
    world.page = page;
    world.failure = JS_NO_MEMORY;
    world.state = STATE_READING;
    world.report_count = 0;
    world.write_after = NULL;
    world.is_writing = world.has_cleared = false;
    world.is_open = true;
    world.depth = 1;
    bool has_memory = with_memory(open_world, &is_done);
    world.depth = 0;
    if (!has_memory || !is_done)
        give_up();
    else
        run_ready();
}

struct address {
    const char *text;
};

static void run_address(void *context)
{
    const struct address *address = context;
    js_run(address->text, strlen(address->text), "the address", 1);
}

void script_run_address(const char *address)
{
    char text[URL_SIZE];
    snprintf(text, sizeof(text), "%s", address + strlen("javascript:"));
    url_decode(text);
    script_call(run_address, &(struct address){ text });
}
