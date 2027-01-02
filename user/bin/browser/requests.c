#include "scripts.h"

#define MAX_REQUESTS 8
#define REQUEST_STEP_TIME 8
#define REQUEST_TIMEOUT 60000

static struct pending {
    struct transfer transfer;
    js_value callback;
    unsigned id;
    uint64_t deadline;
    bool told_headers;
    bool paused;
} requests[MAX_REQUESTS];

static unsigned next_id;

static void clear(struct pending *pending)
{
    transfer_clear(&pending->transfer);
    pending->id = 0;
}

JS_FUNCTION(start_request)
{
    static char address[URL_SIZE], method[SCRIPT_METHOD_MAX + 1], headers[SCRIPT_HEADERS_MAX + 1];
    size_t length, method_length, header_length;
    const char *url = js_to_text(arguments[0], &length);
    if (length >= URL_SIZE || strlen(url) != length)
        js_throw(JS_TYPE_ERROR, "the request URL is invalid");
    memcpy(address, url, length + 1);
    const char *text = js_to_text(arguments[1], &method_length);
    if (!method_length || method_length > SCRIPT_METHOD_MAX || strlen(text) != method_length)
        js_throw(JS_TYPE_ERROR, "the request method is invalid");
    memcpy(method, text, method_length + 1);
    text = js_to_text(arguments[2], &header_length);
    if (header_length > SCRIPT_HEADERS_MAX || strlen(text) != header_length)
        js_throw(JS_TYPE_ERROR, "the request headers are invalid or too large");
    memcpy(headers, text, header_length + 1);
    const struct page *page = script_page();
    size_t size = 0;
    const void *body = js_is_nothing(arguments[3]) ? NULL : js_buffer_bytes(arguments[3], &size);
    if (size > SCRIPT_BODY_MAX || (!body && !js_is_nothing(arguments[3])) ||
        !js_is_function(arguments[5]))
        js_throw(JS_TYPE_ERROR, "the request body is invalid or too large");
    size_t slot = 0;
    while (slot < MAX_REQUESTS && requests[slot].id)
        slot++;
    if (slot == MAX_REQUESTS)
        return js_number(0);
    struct pending *pending = &requests[slot];
    struct script_request request = { method, headers, body, size,
                                      (unsigned)js_to_int32(arguments[4]) };
    pending->id = ++next_id;
    pending->callback = arguments[5];
    pending->deadline = uptime() + REQUEST_TIMEOUT;
    pending->told_headers = false;
    pending->paused = false;
    transfer_start_request(&pending->transfer, address, page->address, &request);
    browser_wake_scripts();
    return js_number(pending->id);
}

JS_FUNCTION(cancel_request)
{
    unsigned id = (unsigned)js_to_int32(arguments[0]);
    for (size_t i = 0; id && i < MAX_REQUESTS; i++) {
        if (requests[i].id == id) {
            clear(&requests[i]);
            break;
        }
    }
    return JS_UNDEFINED;
}

JS_FUNCTION(pause_request)
{
    unsigned id = (unsigned)js_to_int32(arguments[0]);
    for (size_t i = 0; id && i < MAX_REQUESTS; i++) {
        if (requests[i].id == id) {
            requests[i].paused = js_to_boolean(arguments[1]);
            break;
        }
    }
    return JS_UNDEFINED;
}

JS_FUNCTION(decode_response)
{
    size_t length = 0;
    const unsigned char *bytes = js_buffer_bytes(arguments[0], &length);
    if (!bytes)
        js_throw(JS_TYPE_ERROR, "an ArrayBuffer is needed here");
    if (length >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf) {
        bytes += 3;
        length -= 3;
    }
    return js_text((const char *)bytes, length);
}

struct delivery {
    js_value callback;
    const char *kind;
    const struct transfer *head;
    const void *bytes;
    size_t length;
};

static void deliver(void *context)
{
    const struct delivery *delivery = context;
    js_value value = JS_UNDEFINED;
    if (delivery->head) {
        const struct transfer *transfer = delivery->head;
        value = js_new_array();
        js_append(value, js_number(transfer->status));
        js_append(value, js_word(transfer->status_text));
        const char *fragment = url_fragment(transfer->address);
        size_t length = fragment ? (size_t)(fragment - transfer->address - 1) : strlen(transfer->address);
        js_append(value, js_text(transfer->address, length));
        js_append(value, js_word(transfer->headers));
    } else if (delivery->bytes) {
        value = js_buffer(delivery->bytes, delivery->length);
    }
    js_call(delivery->callback, JS_UNDEFINED, (js_value[]){ js_word(delivery->kind), value }, 2);
}

static void finish(struct pending *pending, const char *kind)
{
    struct delivery delivery = { .callback = pending->callback, .kind = kind };
    clear(pending);
    script_call(deliver, &delivery);
}

bool requests_step(void)
{
    static size_t next;
    uint64_t until = uptime() + REQUEST_STEP_TIME;
    for (size_t n = 0; n < MAX_REQUESTS && uptime() < until; n++) {
        struct pending *pending = &requests[next];
        next = (next + 1) % MAX_REQUESTS;
        unsigned id = pending->id;
        if (!id)
            continue;
        struct transfer *transfer = &pending->transfer;
        uint64_t ready;
        for (int reads = 0; !pending->paused && !transfer->is_done && reads < 4 &&
             uptime() < until && wait_files(&transfer->fd, 1, &ready, 0) > 0; reads++)
            transfer_read(transfer);
        if (transfer->headers_ready && !pending->told_headers) {
            pending->told_headers = true;
            struct delivery head = { pending->callback, "headers", transfer };
            script_call(deliver, &head);
        }
        if (id != pending->id)
            continue;
        if (transfer->length) {
            struct delivery chunk = { .callback = pending->callback, .kind = "chunk",
                                      .bytes = transfer->data, .length = transfer->length };
            transfer->length = 0;
            script_call(deliver, &chunk);
        }
        if (id != pending->id)
            continue;
        if (transfer->is_done)
            finish(pending, transfer->problem[0] || !pending->told_headers ? "error" : "done");
        else if (uptime() >= pending->deadline)
            finish(pending, "timeout");
    }
    for (size_t i = 0; i < MAX_REQUESTS; i++) {
        if (requests[i].id)
            return true;
    }
    return false;
}

void requests_add(js_value native)
{
    static const struct js_member members[] = {
        { "startRequest", start_request, 6 },
        { "cancelRequest", cancel_request, 1 },
        { "pauseRequest", pause_request, 2 },
        { "decodeResponse", decode_response, 1 },
    };
    JS_ADD_MEMBERS(native, members);
}

void requests_mark(void)
{
    for (size_t i = 0; i < MAX_REQUESTS; i++) {
        if (requests[i].id)
            js_mark(requests[i].callback);
    }
}

void requests_close(void)
{
    for (size_t i = 0; i < MAX_REQUESTS; i++) {
        if (requests[i].id)
            clear(&requests[i]);
    }
}
