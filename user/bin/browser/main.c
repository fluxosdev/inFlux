#include "browser.h"

/*
 * browser [address or file]
 *
 * A web browser: the window with the page, and the way from one page to the next.
 */

#define START_PAGE "file:///usr/share/browser/start.html"
#define PROGRAM    "Web Browser"

#define STATUS_HEIGHT 22
#define ADDRESS_X     144
#define ROW_HEIGHT    18 /* in the list of a select */
#define SCROLL_STEP   48

#define MAX_HISTORY    64
#define MAX_LOADING    MAX_APPLICATION_FILES /* style sheets or pictures at the same time */
#define SHEET_TIMEOUT  12000 /* in milliseconds, for all of them. Then the page is shown without. */
#define MAX_REFRESHES  5
#define PICTURE_SCREENS 2     /* pictures are loaded if they are not further away than this */
#define READ_TIME      10     /* in milliseconds, before something else can happen */
#define PICTURE_DELAY  300    /* so many milliseconds are between changes because of pictures */
#define STACK_SIZE     0x100000

/* A page that has been visited. */
struct visit {
    char *address;
    char *form; /* what has been sent to get it, or NULL */
    size_t form_length;
    int scroll;
};

/* What becomes of the history once a page is there. */
enum arrival {
    ARRIVAL_NEW,     /* it comes after the current one */
    ARRIVAL_VISIT,   /* it is one that is in there, `target` */
    ARRIVAL_REPLACE, /* it takes the place of the current one */
};

static struct {
    struct window window;
    int width, height;
    struct toolbar toolbar;
    struct text_field address;
    bool address_active; /* keys go to the address, and not to the page */
    struct scrollbar bar;
    int scroll_x;
    char status[URL_SIZE + 64]; /* what the last thing was that happened, or empty */
    char hovered[URL_SIZE + 64]; /* where the link under the pointer goes, or empty */

    struct page *page;
    bool needs_layout;
    uint64_t layout_time;     /* when to do it because of pictures that have come, or 0 */
    uint64_t layout_duration; /* of the last one */
    int wanted_scroll;        /* where to go until all pictures are there, or -1 */
    const char *wanted_name;  /* the element to go to instead, or NULL */
    char wanted_buffer[256];
    struct node *focus;       /* the control that gets the keys, or NULL */
    struct node *pressed;     /* where the button has been pressed */
    int pointer_x, pointer_y; /* for the menu */

    struct visit visits[MAX_HISTORY];
    int visit_count, current; /* -1 if there is none */

    /* What is being loaded. */
    enum { IDLE, LOADING_PAGE, LOADING_SHEETS, LOADING_PICTURES } state;
    enum arrival arrival;
    int target;
    int refreshes;       /* how many pages in a row have sent us elsewhere */
    bool was_guessed;    /* the user has not said whether it is http or https */
    struct visit loaded; /* which becomes a part of the history */
    struct transfer transfer;
    struct page *next_page; /* which is shown when its style sheets are there */
    struct loading {
        struct transfer transfer;
        struct sheet *sheet;     /* what this is for, of `next_page` */
        struct picture *picture; /* or of `page`. Both are NULL if this is not used. */
        int width, height;       /* how large the picture will be shown */
    } files[MAX_LOADING];
    uint64_t sheets_until;
    bool wants_pictures; /* false if the user has stopped them */
    bool needs_look;     /* other pictures could be needed now */

    /* The list of a select that is open. */
    struct {
        struct node *select; /* or NULL */
        struct area area;
        int count, hovered;
        struct scrollbar bar;
    } list;
} browser;

static struct application application;

static void load(const char *address, char *form, size_t form_length, enum arrival arrival,
                 int target);

/* --- Where things are ----------------------------------------------------------- */

/* The part of the window for the page, without the frame around it. */
static struct area page_area(void)
{
    return (struct area){ 1, TOOLBAR_HEIGHT + 1, browser.width - SCROLLBAR_WIDTH - 2,
                          browser.height - TOOLBAR_HEIGHT - STATUS_HEIGHT - 2 };
}

static struct area bar_area(void)
{
    struct area area = page_area();
    return (struct area){ area.x + area.width + 1, area.y - 1, SCROLLBAR_WIDTH, area.height + 2 };
}

static struct area address_area(void)
{
    return (struct area){ ADDRESS_X, 7, browser.width - ADDRESS_X - 6, 23 };
}

static struct area status_area(void)
{
    return (struct area){ 0, browser.height - STATUS_HEIGHT, browser.width, STATUS_HEIGHT };
}

static void page_changed(void)
{
    window_area_changed(&browser.window, page_area());
    window_area_changed(&browser.window, bar_area());
}

static void set_text(char *text, size_t size, const char *value)
{
    if (strcmp(text, value) == 0)
        return;
    snprintf(text, size, "%s", value);
    window_area_changed(&browser.window, status_area());
}

static void set_status(const char *text)
{
    if (text[0]) /* it is more important than where a link goes */
        set_text(browser.hovered, sizeof(browser.hovered), "");
    set_text(browser.status, sizeof(browser.status), text);
}

/* --- Pages that the browser makes itself ------------------------------------------ */

struct output {
    char *text;
    size_t length, room;
};

static void put(struct output *output, const char *text, size_t length)
{
    if (output->length + length + 1 > output->room) {
        size_t room = (output->length + length + 1) * 2;
        char *larger = malloc(room);
        if (!larger)
            return;
        if (output->text)
            memcpy(larger, output->text, output->length);
        free(output->text);
        output->text = larger;
        output->room = room;
    }
    memcpy(output->text + output->length, text, length);
    output->length += length;
}

static void put_text(struct output *output, const char *text)
{
    put(output, text, strlen(text));
}

/* So that nothing in it is taken for a tag. */
static void put_escaped(struct output *output, const char *text, size_t length)
{
    size_t start = 0;
    for (size_t i = 0; i <= length; i++) {
        const char *code = i == length ? "" : text[i] == '<' ? "&lt;" : text[i] == '&' ? "&amp;"
                         : text[i] == '"' ? "&quot;" : NULL;
        if (!code)
            continue;
        put(output, text + start, i - start);
        put_text(output, code);
        start = i + 1;
    }
}

static void put_heading(struct output *output, const char *title)
{
    put_text(output, "<!DOCTYPE html><title>");
    put_text(output, title);
    put_text(output, "</title><style>body { font-family: sans-serif; margin: 2em }"
                     "h1 { font-size: 1.4em } code { background: #eee }</style><h1>");
    put_text(output, title);
    put_text(output, "</h1><p>");
}

static bool is_web(const char *address)
{
    return url_has_scheme(address, "http") || url_has_scheme(address, "https");
}

static struct page *message_page(const char *title, const char *message, const char *address,
                                 const char *more)
{
    struct output output = { 0 };
    put_heading(&output, title);
    put_escaped(&output, message, strlen(message));
    put_text(&output, "<p>Address: <code>");
    put_escaped(&output, address, strlen(address));
    put_text(&output, "</code>");
    put_text(&output, more);
    struct page *page = output.text ? page_open(output.text, output.length,
                                                "text/html; charset=utf-8", address) : NULL;
    free(output.text);
    return page;
}

/* The page for something that could not be loaded. */
static struct page *problem_page(const struct transfer *transfer)
{
    const char *address = transfer->address;
    struct output more = { 0 };
    if (browser.was_guessed && url_has_scheme(address, "https")) {
        put_text(&more, "<p>Maybe the server has no encryption. Then others may be able to see "
                        "what is sent: <a href=\"http");
        put_escaped(&more, address + strlen("https"), strlen(address) - strlen("https"));
        put_text(&more, "\">try it without encryption</a>");
    }
    put(&more, "", 1);
    struct page *page = message_page("The page cannot be loaded", transfer->problem, address,
                                     more.text ? more.text : "");
    free(more.text);
    return page;
}

/* The type without what can follow, such as "; charset=utf-8". */
static struct text type_of(const struct transfer *transfer)
{
    struct text type = { transfer->type, 0 };
    while (type.start[type.length] && type.start[type.length] != ';')
        type.length++;
    return text_trim(type);
}

static bool is_picture(const struct transfer *transfer)
{
    static const char png[] = "\x89PNG\r\n\x1A\n", jpeg[] = "\xFF\xD8\xFF";
    struct text type = type_of(transfer);
    if (text_is(type, "image/png") || text_is(type, "image/jpeg") || text_is(type, "image/jpg"))
        return true;
    return (type.length == 0 || text_is(type, "application/octet-stream")) &&
           ((transfer->length > 8 && memcmp(transfer->data, png, 8) == 0) ||
            (transfer->length > 3 && memcmp(transfer->data, jpeg, 3) == 0));
}

static const char *file_name(const char *address)
{
    const char *name = address;
    for (const char *c = address; *c && *c != '?' && *c != '#'; c++) {
        if (*c == '/' && c[1])
            name = c + 1;
    }
    return name;
}

/* A page with nothing but a picture. */
static struct page *picture_page(const char *address)
{
    struct output output = { 0 };
    put_text(&output, "<!DOCTYPE html><title>");
    put_escaped(&output, file_name(address), strlen(file_name(address)));
    put_text(&output, "</title><style>body { margin: 0; background: #ddd }"
                      "img { display: block; margin: 0 auto; max-width: 100% }</style>"
                      "<img alt=\"The picture cannot be shown.\" src=\"");
    put_escaped(&output, address, strlen(address));
    put_text(&output, "\">");
    struct page *page = output.text ? page_open(output.text, output.length,
                                                "text/html; charset=utf-8", address) : NULL;
    free(output.text);
    return page;
}

/* Make a page of what has been loaded. */
static struct page *make_page(struct transfer *transfer)
{
    const char *address = transfer->address, *data = transfer->data ? transfer->data : "";
    if (is_picture(transfer))
        return picture_page(address);
    if (transfer->problem[0] && transfer->length == 0)
        return problem_page(transfer);
    char message[256];
    if (transfer->length == 0 && transfer->status != 200) {
        snprintf(message, sizeof(message), "The server answers with error %u%s.",
                 transfer->status, transfer->status == 404 ? ", which means that there is no such "
                                                             "page" : "");
        return message_page("The page cannot be loaded", message, address, "");
    }

    const char *type = transfer->type;
    struct text kind = type_of(transfer);
    size_t start = transfer->length < 1024 ? transfer->length : 1024;
    bool is_binary = false;
    for (size_t i = 0; i < start; i++)
        is_binary |= !data[i];
    bool is_html = text_is(kind, "text/html") || text_is(kind, "application/xhtml+xml");
    if (kind.length == 0) /* the server does not know either */
        is_html = text_contains((struct text){ data, start }, "<html") ||
                  text_contains((struct text){ data, start }, "<!doctype html");
    if (is_html)
        return page_open(data, transfer->length, type, address);

    bool is_text = kind.length == 0 ? !is_binary
                 : (kind.length > 5 && text_is((struct text){ kind.start, 5 }, "text/")) ||
                       text_contains(kind, "json") || text_contains(kind, "javascript") ||
                       text_contains(kind, "xml");
    if (!is_text || text_contains(kind, "svg")) {
        snprintf(message, sizeof(message), "This is a file of the type %.*s, which the browser "
                 "cannot show.", (int)(kind.length < 100 ? kind.length : 100),
                 kind.length > 0 ? kind.start : "");
        return message_page("This is not a page", message, address,
                            is_web(address) ? "<p>To save it, use <code>wget</code> with this "
                                              "address in a terminal." : "");
    }
    struct output output = { 0 };
    put_text(&output, "<!DOCTYPE html><title>");
    put_escaped(&output, file_name(address), strlen(file_name(address)));
    put_text(&output, "</title><pre style=\"white-space: pre-wrap\">\n");
    put_escaped(&output, data, transfer->length);
    struct page *page = output.text ? page_open(output.text, output.length, type, address) : NULL;
    free(output.text);
    return page;
}

/* --- Showing a page ----------------------------------------------------------------- */

static void close_list(void)
{
    if (browser.list.select)
        page_changed();
    browser.list.select = NULL;
}

static void layout(void *context)
{
    (void)context;
    struct area area = page_area();
    page_layout(browser.page, area.width, area.height);
}

static void look_for_pictures(void);
static void stop_pictures(void);

static void show_message(const char *title, const char *message)
{
    struct page *page = message_page(title, message,
                                     browser.page ? browser.page->address : START_PAGE, "");
    stop_pictures();
    page_close(browser.page);
    browser.page = page;
    browser.focus = browser.pressed = NULL;
    if (page)
        with_memory(layout, NULL);
}

static void scroll_to(int x, int y)
{
    int before_x = browser.scroll_x, before_y = browser.bar.position;
    int most = browser.page ? browser.page->width - page_area().width : 0;
    browser.scroll_x = x > most ? most : x;
    if (browser.scroll_x < 0)
        browser.scroll_x = 0;
    scrollbar_move(&browser.bar, y);
    if (browser.scroll_x != before_x || browser.bar.position != before_y) {
        page_changed();
        browser.needs_look = true;
    }
}

/* The user wants to be somewhere else than where the address says. */
static void scroll_by_user(int x, int y)
{
    browser.wanted_scroll = -1;
    browser.wanted_name = NULL;
    scroll_to(x, y);
    look_for_pictures();
}

/* Do the layout, if necessary without pictures, as they can need a lot of memory. */
static bool try_layout(void)
{
    if (with_memory(layout, NULL))
        return true;
    stop_pictures();
    browser.wants_pictures = false;
    return pictures_drop(browser.page, 0) && with_memory(layout, NULL);
}

/* Do the layout if something has changed since the last time. */
static void update_layout(void)
{
    if (!browser.needs_layout)
        return;
    browser.needs_layout = false;
    browser.layout_time = 0;
    close_list();
    int position = browser.bar.position;
    struct node *anchor = browser.page && browser.page->box && position > 0
                              ? page_anchor(browser.page, position, page_area().height) : NULL;
    int distance = anchor ? anchor->box->y - position : 0;
    uint64_t start = uptime();
    if (browser.page && !try_layout()) {
        show_message("The page cannot be shown", "There is not enough memory for it.");
        anchor = NULL;
    }
    browser.layout_duration = uptime() - start;
    browser.bar.visible = page_area().height;
    browser.bar.total = browser.page ? browser.page->height : 0;
    if (anchor && anchor->box)
        position = anchor->box->y - distance;
    if (browser.wanted_scroll >= 0)
        position = browser.wanted_scroll;
    if (browser.wanted_name && browser.page) {
        int start_of_name = page_position(browser.page, browser.wanted_name);
        position = start_of_name >= 0 ? start_of_name : position;
    }
    scroll_to(browser.scroll_x, position);
    browser.needs_look = true;
    look_for_pictures();
}

static void need_layout(void)
{
    browser.needs_layout = true;
    window_changed(&browser.window);
}

static void show_title(void)
{
    char title[64], text[256];
    const char *name = browser.page && browser.page->title ? browser.page->title : "";
    if (!name[0]) {
        window_set_title(&browser.window, PROGRAM);
        return;
    }
    size_t length = strlen(name), most = sizeof(title) - sizeof(" - " PROGRAM);
    snprintf(text, sizeof(text), "%s", name);
    if (length > most) {
        length = most - 3;
        while (length > 0 && (text[length] & 0xC0) == 0x80)
            length--;
        strcpy(text + length, "...");
    }
    snprintf(title, sizeof(title), "%s - " PROGRAM, text);
    window_set_title(&browser.window, title);
}

static void show_address(void)
{
    const char *address = browser.page ? browser.page->address : "";
    field_set(&browser.address, strcmp(address, START_PAGE) == 0 ? "" : address);
    browser.address.selected = false;
}

/* --- History ------------------------------------------------------------------------- */

static void clear_visit(struct visit *visit)
{
    free(visit->address);
    free(visit->form);
    *visit = (struct visit){ 0 };
}

static void save_scroll(void)
{
    if (browser.current >= 0 && !browser.needs_layout)
        browser.visits[browser.current].scroll = browser.bar.position;
}

/* Take the page that has been loaded into the history, along with the memory of `visit`. */
static void arrive(struct visit visit, enum arrival arrival, int target)
{
    save_scroll();
    if (arrival == ARRIVAL_VISIT && target < browser.visit_count) {
        browser.current = target;
        visit.scroll = browser.visits[target].scroll;
    } else if (arrival == ARRIVAL_NEW || browser.current < 0) {
        while (browser.visit_count > browser.current + 1)
            clear_visit(&browser.visits[--browser.visit_count]);
        if (browser.visit_count == MAX_HISTORY) {
            clear_visit(&browser.visits[0]);
            memmove(browser.visits, browser.visits + 1,
                    (MAX_HISTORY - 1) * sizeof(browser.visits[0]));
            browser.visit_count--;
        }
        browser.current = browser.visit_count++;
        browser.visits[browser.current] = (struct visit){ 0 };
    }
    clear_visit(&browser.visits[browser.current]);
    browser.visits[browser.current] = visit;
}

static char *copy_data(const char *data, size_t length)
{
    char *copy = malloc(length + 1);
    if (copy) {
        memcpy(copy, data, length);
        copy[length] = '\0';
    }
    return copy;
}

/* Go to a part of the page that is shown. */
static void go_to_name(const char *name)
{
    if (strlen(name) < sizeof(browser.wanted_buffer)) {
        strcpy(browser.wanted_buffer, name);
        url_decode(browser.wanted_buffer);
        browser.wanted_name = browser.wanted_buffer;
    }
}

/* --- Loading --------------------------------------------------------------------------- */

static void prepare_wait(void);

static void show_tools(void)
{
    window_area_changed(&browser.window,
                        (struct area){ 0, 0, browser.width, TOOLBAR_HEIGHT });
}

static bool is_used(const struct loading *file)
{
    return file->sheet || file->picture;
}

static void clear_file(struct loading *file)
{
    if (is_used(file))
        transfer_clear(&file->transfer);
    if (file->picture && file->picture->state == PICTURE_LOADING)
        file->picture->state = file->picture->pixels ? PICTURE_READY : PICTURE_NEW;
    file->sheet = NULL;
    file->picture = NULL;
}

static void clear_files(void)
{
    for (int i = 0; i < MAX_LOADING; i++)
        clear_file(&browser.files[i]);
}

/* Returns NULL if as much is being loaded as is possible. */
static struct loading *find_free(void)
{
    for (int i = 0; i < MAX_LOADING; i++) {
        if (!is_used(&browser.files[i]))
            return &browser.files[i];
    }
    return NULL;
}

/* They are loaded again if they are still needed, but not before the next look for them. */
static void stop_pictures(void)
{
    if (browser.state != LOADING_PICTURES)
        return;
    clear_files();
    browser.state = IDLE;
    browser.needs_look = true;
    set_status("");
    prepare_wait();
    show_tools();
}

/* Forget about what is being loaded. */
static void stop_loading(void)
{
    if (browser.state == LOADING_PAGE)
        transfer_clear(&browser.transfer);
    clear_files();
    page_close(browser.next_page);
    browser.next_page = NULL;
    clear_visit(&browser.loaded);
    browser.state = IDLE;
    browser.needs_look = true;
    prepare_wait();
    show_tools();
}

static void parse_sheets(void *context)
{
    css_parse_sheets(context);
}

/* The page and its style sheets are there. */
static void show_page(void)
{
    struct page *page = browser.next_page;
    browser.next_page = NULL;
    clear_files();
    browser.state = IDLE;
    prepare_wait();
    arrive(browser.loaded, browser.arrival, browser.target);
    browser.loaded = (struct visit){ 0 };
    page_close(browser.page);
    browser.page = page;
    bool is_usable = with_memory(parse_sheets, page);
    browser.wants_pictures = true;
    browser.focus = browser.pressed = NULL;
    browser.list.select = NULL;
    browser.scroll_x = 0;
    browser.bar.dragging = false;
    browser.wanted_scroll = browser.visits[browser.current].scroll;
    browser.wanted_name = NULL;
    if (!is_usable)
        show_message("The page cannot be shown", "There is not enough memory for it.");
    const char *name = url_fragment(browser.visits[browser.current].address);
    if (name && browser.wanted_scroll == 0)
        go_to_name(name);
    if (!browser.address_active || browser.address.selected) { /* nobody is typing another one */
        show_address();
        browser.address.selected = browser.address_active;
    }
    show_title();
    browser.hovered[0] = '\0';
    set_status("");
    need_layout();
}

/* Pages from the web must not find out what is on this computer, and what is encrypted must not be
 * changed by something that is not. */
static bool is_allowed(const struct page *page, const char *address)
{
    if (url_has_scheme(address, "file"))
        return url_has_scheme(page->address, "file");
    return url_has_scheme(address, "https") ||
           (url_has_scheme(address, "http") && !url_has_scheme(page->address, "https"));
}

struct loaded_sheet {
    struct sheet *sheet;
    const char *text;
    size_t length;
    const char *address; /* where it really was, which is what addresses in it are relative to */
};

static void use_sheet(void *context)
{
    const struct loaded_sheet *loaded = context;
    loaded->sheet->base = arena_copy(&browser.next_page->arena, loaded->address,
                                     strlen(loaded->address));
    page_load_sheet(browser.next_page, loaded->sheet, loaded->text, loaded->length);
}

static void load_sheet(struct sheet *sheet, const char *text, size_t length, const char *address)
{
    struct loaded_sheet loaded = { sheet, text, length, address };
    if (!with_memory(use_sheet, &loaded)) {
        sheet->text = "";
        sheet->length = 0;
    }
}

static bool is_loading(const struct sheet *sheet)
{
    for (int i = 0; i < MAX_LOADING; i++) {
        if (browser.files[i].sheet == sheet)
            return true;
    }
    return false;
}

static void finish_sheet(struct loading *file)
{
    const struct transfer *transfer = &file->transfer;
    struct text type = { transfer->type, strlen(transfer->type) };
    bool is_usable = transfer->status == 200 && !transfer->problem[0] && transfer->data &&
                     !text_contains(type, "html") &&
                     is_allowed(browser.next_page, transfer->address);
    load_sheet(file->sheet, is_usable ? transfer->data : "", is_usable ? transfer->length : 0,
               transfer->address);
    clear_file(file);
}

/* Start to load more style sheets, or show the page if there are no more. */
static void continue_sheets(void)
{
    bool is_waiting = false;
    struct sheet *next;
    for (struct sheet *sheet = browser.next_page->sheets; sheet; sheet = next) {
        next = sheet->next;
        if (sheet->text || is_loading(sheet))
            continue;
        if (!is_allowed(browser.next_page, sheet->address)) {
            load_sheet(sheet, "", 0, sheet->address);
            continue;
        }
        struct loading *file = find_free();
        if (!file)
            break;
        file->sheet = sheet;
        transfer_start(&file->transfer, sheet->address, NULL, 0);
        if (file->transfer.is_done)
            finish_sheet(file);
    }
    for (int i = 0; i < MAX_LOADING; i++)
        is_waiting |= browser.files[i].sheet != NULL;
    if (is_waiting)
        prepare_wait();
    else
        show_page();
}

/* --- Pictures ------------------------------------------------------------------------- */

/* So little that it is better to forget the pictures that are far away. */
static bool lacks_memory(void)
{
    struct system_info info;
    return system_info(&info) == 0 && info.free_memory < info.total_memory / 8 * 3;
}

/* Where to get a picture. Returns false if the page must not have it. */
static bool picture_address(const char *address, char https[URL_SIZE], const char **result)
{
    const struct page *page = browser.page;
    *result = address;
    if (strncmp(address, "data:", 5) == 0 || is_allowed(page, address))
        return true;
    if (!url_has_scheme(address, "http")) /* so the page is encrypted, but the picture is not */
        return false;
    *result = https;
    return snprintf(https, URL_SIZE, "https%s", address + strlen("http")) < URL_SIZE;
}

/* The size of a picture has changed. */
static void plan_layout(void)
{
    uint64_t delay = 4 * browser.layout_duration;
    if (!browser.layout_time)
        browser.layout_time = uptime() + (delay > PICTURE_DELAY ? delay : PICTURE_DELAY);
}

/* There will be no picture, so a text is shown in its place. */
static void lose_picture(struct picture *picture)
{
    picture->state = PICTURE_FAILED;
    picture->width = picture->height = 0;
    plan_layout();
}

static void finish_picture(struct loading *file)
{
    struct transfer *transfer = &file->transfer;
    struct picture *picture = file->picture;
    const struct decoded *decoded = &transfer->picture;
    bool is_data = strncmp(picture->address, "data:", 5) == 0;
    bool is_usable = !transfer->problem[0] && transfer->data && decoded->width > 0 &&
                     transfer->length == transfer->room &&
                     (is_data || is_allowed(browser.page, transfer->address));
    if (is_usable) {
        if (picture->width == decoded->width && picture->height == decoded->height)
            page_changed();
        else
            plan_layout();
        free(picture->pixels);
        picture->pixels = (uint32_t *)(void *)transfer->data;
        transfer->data = NULL;
        picture->width = decoded->width;
        picture->height = decoded->height;
        picture->stored_width = decoded->stored_width;
        picture->stored_height = decoded->stored_height;
        picture->factor = decoded->factor;
        picture->is_opaque = decoded->is_opaque;
        /* We only get less than we have asked for if all of it would be too much. */
        picture->is_reduced_always = decoded->factor > 1 &&
                                     (file->width == 0 || decoded->stored_width < file->width ||
                                      decoded->stored_height < file->height);
        picture->state = PICTURE_READY;
        picture_remember(picture);
    } else if (picture->pixels) {
        picture->is_reduced_always = true; /* what we have has to be enough */
    } else if (!transfer->lacks_memory || !pictures_drop(browser.page, picture->distance + 1)) {
        lose_picture(picture);
    }
    clear_file(file);
    browser.needs_look = true;
}

static bool start_picture(struct loading *file, struct picture *picture)
{
    static char https[URL_SIZE];
    const char *address;
    if (!picture_address(picture->address, https, &address)) {
        lose_picture(picture);
        return false;
    }
    file->picture = picture;
    file->width = picture->used_width;
    file->height = picture->used_height;
    picture->state = PICTURE_LOADING;
    transfer_start_picture(&file->transfer, address, file->width, file->height);
    if (file->transfer.is_done) {
        finish_picture(file);
        return false;
    }
    return true;
}

/* Load pictures that are close to what can be seen, if there is nothing more important to do. */
static void look_for_pictures(void)
{
    if ((browser.state != IDLE && browser.state != LOADING_PICTURES) || !browser.needs_look ||
        browser.needs_layout || !browser.page || !browser.page->box)
        return;
    browser.needs_look = false;
    int height = page_area().height;
    pictures_look(browser.page, browser.bar.position, height);
    if (!browser.layout_time)
        pictures_reduce(browser.page);
    if (lacks_memory())
        pictures_drop(browser.page, (PICTURE_SCREENS + 1) * height);
    struct loading *file;
    struct picture *picture;
    while (browser.wants_pictures && (file = find_free()) &&
           (picture = pictures_next(browser.page, PICTURE_SCREENS * height)))
        start_picture(file, picture);

    bool is_loading_some = false;
    for (int i = 0; i < MAX_LOADING; i++)
        is_loading_some |= browser.files[i].picture != NULL;
    prepare_wait();
    if (is_loading_some != (browser.state == LOADING_PICTURES)) {
        browser.state = is_loading_some ? LOADING_PICTURES : IDLE;
        set_status(is_loading_some ? "Loading the pictures..." : "");
        show_tools();
    }
    if (!is_loading_some && !browser.layout_time) { /* nothing on the page will move any more */
        browser.wanted_scroll = -1;
        browser.wanted_name = NULL;
    }
}

/* Show the pictures that have come, but not each on its own, as that would take long. */
static void show_pictures(void)
{
    bool is_time = browser.layout_time && uptime() >= browser.layout_time;
    if (browser.state == IDLE && browser.layout_time)
        is_time = true; /* there are no more */
    if (is_time && !browser.list.select && !browser.bar.dragging) {
        browser.layout_time = 0;
        need_layout();
    }
}

/* --- What has arrived --------------------------------------------------------------------- */

/* The file of the page is there. */
static void finish_page(void)
{
    struct transfer *transfer = &browser.transfer;
    char full[URL_SIZE];
    const char *wanted = browser.loaded.address ? url_fragment(browser.loaded.address) : NULL;
    snprintf(full, sizeof(full), "%s%s%s", transfer->address,
             wanted && !url_fragment(transfer->address) ? "#" : "",
             wanted && !url_fragment(transfer->address) ? wanted : "");
    bool is_partial = transfer->problem[0] && transfer->length > 0;
    if (strcmp(transfer->address, browser.loaded.address ? browser.loaded.address : "") != 0 &&
        is_web(transfer->address)) { /* reloading it must not send a form somewhere else */
        free(browser.loaded.form);
        browser.loaded.form = NULL;
        browser.loaded.form_length = 0;
    }
    char *address = copy_data(full, strlen(full));
    struct page *page = address ? make_page(transfer) : NULL;
    if (address && !page && browser.page) { /* maybe it is enough without the one that is shown */
        save_scroll();
        page_close(browser.page);
        browser.page = NULL;
        browser.focus = browser.pressed = NULL;
        browser.list.select = NULL;
        page = make_page(transfer);
    }
    transfer_clear(transfer);
    browser.state = IDLE;
    if (!page) {
        free(address);
        stop_loading();
        if (!browser.page)
            show_message("The page cannot be shown", "There is not enough memory for it.");
        need_layout();
        set_status("There is not enough memory for this page.");
        return;
    }
    if (lacks_memory() && browser.page) /* the new page will soon need more */
        pictures_drop(browser.page, 0);
    free(browser.loaded.address);
    browser.loaded.address = address;
    snprintf(page->address, sizeof(page->address), "%s", address);

    if (page->refresh && strcmp(page->refresh, address) != 0 && is_allowed(page, page->refresh) &&
        browser.refreshes < MAX_REFRESHES) {
        char next[URL_SIZE];
        int refreshes = browser.refreshes + 1;
        snprintf(next, sizeof(next), "%s", page->refresh);
        page_close(page);
        load(next, NULL, 0, browser.arrival, browser.target);
        browser.refreshes = refreshes;
        return;
    }
    browser.next_page = page;
    browser.state = LOADING_SHEETS;
    browser.sheets_until = uptime() + SHEET_TIMEOUT;
    set_status(is_partial ? "The page is incomplete." : "Loading the styles...");
    continue_sheets();
}

/* Tell gui_run() what it has to wait for: the files that are still being loaded. */
static void prepare_wait(void)
{
    application.file_count = 0;
    if (browser.state == LOADING_PAGE)
        application.files[application.file_count++] = browser.transfer.fd;
    for (int i = 0; i < MAX_LOADING; i++) {
        if (is_used(&browser.files[i]) && browser.files[i].transfer.fd >= 0)
            application.files[application.file_count++] = browser.files[i].transfer.fd;
    }
}

static void show_progress(void)
{
    char text[128], size[24];
    if (browser.transfer.length == 0)
        return;
    format_size(size, sizeof(size), browser.transfer.length);
    snprintf(text, sizeof(text), "Loading the page: %s", size);
    set_status(text);
}

/* Something has arrived. */
static void read_files(void)
{
    uint64_t ready;
    if (browser.state == LOADING_PAGE) {
        /* If the user has just gone somewhere else, it was the last page that something came for. */
        if (wait_files(&browser.transfer.fd, 1, &ready, 0) <= 0)
            return;
        transfer_read(&browser.transfer);
        show_progress();
        if (is_picture(&browser.transfer)) /* it is loaded in the way for pictures instead */
            transfer_stop(&browser.transfer);
        if (browser.transfer.is_done)
            finish_page();
        return;
    }
    for (int i = 0; i < MAX_LOADING; i++) {
        struct loading *file = &browser.files[i];
        uint64_t until = uptime() + READ_TIME;
        while (is_used(file) && !file->transfer.is_done && uptime() <= until &&
               wait_files(&file->transfer.fd, 1, &ready, 0) > 0)
            transfer_read(&file->transfer);
        if (!is_used(file) || !file->transfer.is_done)
            continue;
        if (file->sheet)
            finish_sheet(file);
        else
            finish_picture(file);
    }
    if (browser.state == LOADING_SHEETS)
        continue_sheets();
    look_for_pictures();
    show_pictures();
}

/* Called now and then. */
static void update(void)
{
    if (browser.state == LOADING_SHEETS && uptime() > browser.sheets_until)
        show_page();
    look_for_pictures();
    show_pictures();
}

/* Get a page. This takes over the memory of `form`. */
static void load(const char *address, char *form, size_t form_length, enum arrival arrival,
                 int target)
{
    static char wanted[URL_SIZE]; /* it can be a part of what is cleared now */
    snprintf(wanted, sizeof(wanted), "%s", address);
    stop_loading();
    browser.loaded = (struct visit){ copy_data(wanted, strlen(wanted)), form, form_length, 0 };
    browser.arrival = arrival;
    browser.target = target;
    browser.refreshes = 0;
    browser.was_guessed = false;
    browser.state = LOADING_PAGE;
    transfer_start(&browser.transfer, wanted, form, form_length);
    char text[URL_SIZE + 32];
    snprintf(text, sizeof(text), "Loading %s", wanted);
    set_status(text);
    show_tools();
    if (browser.transfer.is_done)
        finish_page();
    else
        prepare_wait();
}

/* --- Going somewhere ------------------------------------------------------------------ */

/* Go to an address that is complete. */
static void navigate(const char *address, enum arrival arrival)
{
    const char *fragment = url_fragment(address);
    const char *shown = browser.page ? browser.page->address : "";
    size_t length = fragment ? (size_t)(fragment - address) - 1 : strlen(address);
    if (fragment && strncmp(address, shown, length) == 0 &&
        (!shown[length] || shown[length] == '#')) { /* it is on the same page */
        if (browser.state != LOADING_PICTURES)
            stop_loading();
        struct visit visit = { copy_data(address, strlen(address)), NULL, 0, 0 };
        arrive(visit, arrival, browser.current);
        snprintf(browser.page->address, sizeof(browser.page->address), "%s", address);
        browser.wanted_scroll = 0;
        go_to_name(fragment);
        show_address();
        show_tools();
        need_layout();
        return;
    }
    if (is_web(address) || url_has_scheme(address, "file")) {
        load(address, NULL, 0, arrival, 0);
        return;
    }
    char text[128];
    size_t scheme = 0;
    while (address[scheme] && address[scheme] != ':' && scheme < 40)
        scheme++;
    snprintf(text, sizeof(text), "The browser cannot open addresses with \"%.*s\".", (int)scheme,
             address);
    set_status(text);
}

/* Follow a link of the page. */
static void follow(const char *reference)
{
    char address[URL_SIZE];
    if (!url_resolve(reference[0] == '#' ? browser.page->address : browser.page->base, reference,
                     address))
        set_status("The address of this link is not valid.");
    else if (url_has_scheme(address, "file") && !url_has_scheme(browser.page->address, "file"))
        set_status("Pages from the web cannot open files of this computer.");
    else
        navigate(address, ARRIVAL_NEW);
}

/* The user means a server that is probably used for tests, so without encryption. */
static bool is_local(const char *host)
{
    size_t length = 0;
    bool is_number = true;
    for (; host[length] && host[length] != '/' && host[length] != '?' && host[length] != '#';
         length++) {
        if (host[length] == ':')
            return true;
        is_number &= is_digit(host[length]) || host[length] == '.';
    }
    return is_number || text_is((struct text){ host, length }, "localhost");
}

/* Go to what the user has entered, which can be incomplete. */
static void go_to_text(const char *entered)
{
    char address[URL_SIZE], whole[URL_SIZE + 16], text[NAME_MAX + PATH_MAX + 1];
    struct text trimmed = text_trim((struct text){ entered, strlen(entered) });
    if (trimmed.length == 0 || trimmed.length >= sizeof(text))
        return;
    memcpy(text, trimmed.start, trimmed.length);
    text[trimmed.length] = '\0';
    bool is_guessed = false;
    if (is_web(text) || url_has_scheme(text, "file")) {
        snprintf(whole, sizeof(whole), "%s", text);
    } else if (text[0] == '/') {
        snprintf(whole, sizeof(whole), "file://%s", text);
    } else {
        is_guessed = !is_local(text);
        snprintf(whole, sizeof(whole), "%s://%s", is_guessed ? "https" : "http", text);
    }
    if (!url_resolve(NULL, whole, address)) {
        set_status("This is not a valid address.");
        return;
    }
    browser.address_active = false;
    navigate(address, ARRIVAL_NEW);
    browser.was_guessed = is_guessed && browser.state == LOADING_PAGE;
}

static void send_again(struct window *window, const char *input)
{
    (void)window, (void)input;
    const struct visit *visit = &browser.visits[browser.target];
    if (browser.target < browser.visit_count && visit->address && visit->form)
        load(visit->address, copy_data(visit->form, visit->form_length), visit->form_length,
             ARRIVAL_VISIT, browser.target);
}

static void go_to_visit(int index)
{
    if (index < 0 || index >= browser.visit_count || !browser.visits[index].address)
        return;
    const struct visit *visit = &browser.visits[index];
    if (visit->form) { /* that could order something twice */
        stop_loading();
        browser.target = index;
        dialog_ask(&browser.window, PROGRAM, "This page is the answer to a form, which has to be "
                   "sent again to see it.", NULL, "Send", send_again);
        return;
    }
    load(visit->address, NULL, 0, ARRIVAL_VISIT, index);
}

static void go_back(struct window *window)
{
    (void)window;
    go_to_visit(browser.current - 1);
}

static void go_forward(struct window *window)
{
    (void)window;
    go_to_visit(browser.current + 1);
}

static void reload(struct window *window)
{
    (void)window;
    save_scroll();
    go_to_visit(browser.current);
}

static void stop(struct window *window)
{
    (void)window;
    if (browser.state == LOADING_SHEETS) { /* the page itself is there */
        show_page();
        return;
    }
    if (browser.state == LOADING_PICTURES)
        browser.wants_pictures = false;
    stop_loading();
    set_status("Stopped.");
}

static void go_home(struct window *window)
{
    (void)window;
    navigate(START_PAGE, ARRIVAL_NEW);
}

static bool can_go_back(const struct window *window)
{
    (void)window;
    return browser.current > 0;
}

static bool can_go_forward(const struct window *window)
{
    (void)window;
    return browser.current + 1 < browser.visit_count;
}

static bool can_reload(const struct window *window)
{
    (void)window;
    return browser.current >= 0;
}

static const struct tool tools[] = {
    { ICON_BACK, "Go back to the previous page", go_back, can_go_back, false },
    { ICON_FORWARD, "Go forward again", go_forward, can_go_forward, false },
    { ICON_RESTART, "Load this page again", reload, can_reload, true },
    { ICON_HOME, "Go to the start page", go_home, NULL, false },
};

/* The same while something is being loaded. */
static const struct tool loading_tools[] = {
    { ICON_BACK, "Go back to the previous page", go_back, can_go_back, false },
    { ICON_FORWARD, "Go forward again", go_forward, can_go_forward, false },
    { ICON_STOP, "Stop loading", stop, NULL, true },
    { ICON_HOME, "Go to the start page", go_home, NULL, false },
};

/* --- The list of a select --------------------------------------------------------------- */

static void open_list(struct node *select)
{
    struct area page = page_area();
    int count = 0;
    while (select_option(select, count))
        count++;
    if (count == 0 || !select->box)
        return;
    browser.list.select = select;
    browser.list.count = count;
    browser.list.hovered = -1;
    int x = page.x + select->box->x - browser.scroll_x, width = select->box->width;
    int y = page.y + select->box->y - browser.bar.position, bottom = y + select->box->height;
    int below = page.y + page.height - bottom, above = y - page.y;
    int room = below > above || below >= count * ROW_HEIGHT + 4 ? below : above;
    int rows = (room - 4) / ROW_HEIGHT;
    rows = rows < 1 ? 1 : rows > count ? count : rows;
    int height = rows * ROW_HEIGHT + 4;
    browser.list.area = (struct area){ x, room == below ? bottom : y - height, width, height };
    browser.list.bar = (struct scrollbar){ .total = count, .visible = rows };
    for (int i = 0; i < count; i++) {
        if (select_option(select, i) == select->control->chosen) {
            browser.list.hovered = i;
            scrollbar_move(&browser.list.bar, i - rows / 2);
        }
    }
    page_changed();
}

static struct area list_bar_area(void)
{
    struct area area = browser.list.area;
    return (struct area){ area.x + area.width - SCROLLBAR_WIDTH - 1, area.y + 1, SCROLLBAR_WIDTH,
                          area.height - 2 };
}

static bool list_scrolls(void)
{
    return browser.list.bar.total > browser.list.bar.visible;
}

static void draw_list(void)
{
    struct area area = browser.list.area, before = drawn_area();
    fill(area.x, area.y, area.width, area.height, COLOUR_PAPER);
    draw_outline(area.x, area.y, area.width, area.height, COLOUR_OUTLINE);
    int width = area.width - 2 - (list_scrolls() ? SCROLLBAR_WIDTH : 0);
    draw_only((struct area){ area.x + 1, area.y + 1, width, area.height - 2 });
    for (int row = 0; row < browser.list.bar.visible; row++) {
        int index = browser.list.bar.position + row, y = area.y + 2 + row * ROW_HEIGHT;
        const struct node *option = select_option(browser.list.select, index);
        bool is_hovered = index == browser.list.hovered;
        char text[256];
        if (!option)
            break;
        option_text(option, text, sizeof(text));
        if (is_hovered)
            fill(area.x + 1, y, width, ROW_HEIGHT, COLOUR_SELECTION);
        draw_text(&font_regular, area.x + 6, y + 2, text, strlen(text),
                  is_hovered ? COLOUR_SELECTED
                  : node_attribute(option, "disabled") ? COLOUR_SHADE : COLOUR_TEXT);
    }
    set_drawn_area(before);
    if (list_scrolls())
        scrollbar_draw(&browser.list.bar, list_bar_area());
}

static void choose(int index)
{
    struct node *option = select_option(browser.list.select, index);
    if (!option || node_attribute(option, "disabled"))
        return;
    browser.list.select->control->chosen = option;
    close_list();
}

static void list_key(const struct key *key)
{
    int index = browser.list.hovered;
    switch (key->code) {
    case KEY_UP:     index--; break;
    case KEY_DOWN:   index++; break;
    case KEY_HOME:   index = 0; break;
    case KEY_END:    index = browser.list.count - 1; break;
    case KEY_ENTER:  choose(index); return;
    case KEY_ESCAPE: close_list(); return;
    default:         return;
    }
    if (index < 0 || index >= browser.list.count)
        return;
    browser.list.hovered = index;
    if (index < browser.list.bar.position)
        scrollbar_move(&browser.list.bar, index);
    else if (index >= browser.list.bar.position + browser.list.bar.visible)
        scrollbar_move(&browser.list.bar, index - browser.list.bar.visible + 1);
    page_changed();
}

/* Everything that the mouse does while the list is open. */
static void list_pointer(const struct pointer *pointer)
{
    struct area area = browser.list.area;
    bool is_inside = area_contains(area, pointer->x, pointer->y);
    if (list_scrolls() && pointer->action != POINTER_LEFT &&
        scrollbar_pointer(&browser.list.bar, list_bar_area(), pointer)) {
        page_changed();
        return;
    }
    if (pointer->action == POINTER_PRESSED && !is_inside) {
        close_list();
        return;
    }
    if (!is_inside || (list_scrolls() && area_contains(list_bar_area(), pointer->x, pointer->y)))
        return;
    int index = browser.list.bar.position + (pointer->y - area.y - 2) / ROW_HEIGHT;
    if (index != browser.list.hovered && index < browser.list.count) {
        browser.list.hovered = index;
        page_changed();
    }
    if (pointer->action == POINTER_PRESSED && pointer->button == BUTTON_LEFT)
        choose(index);
}

/* --- Drawing ---------------------------------------------------------------------------- */

static void draw(struct window *window, int width, int height)
{
    update_layout();
    fill(0, 0, width, TOOLBAR_HEIGHT, COLOUR_FACE);
    browser.toolbar.tools = browser.state == IDLE ? tools : loading_tools;
    toolbar_draw(&browser.toolbar, window);
    field_draw(&browser.address, address_area(), browser.address_active);

    struct area area = page_area(), before = drawn_area();
    draw_sunken(area.x - 1, area.y - 1, area.width + 2, area.height + 2);
    scrollbar_draw(&browser.bar, bar_area());
    if (browser.page && browser.page->box) {
        int x = area.x - browser.scroll_x, y = area.y - browser.bar.position;
        draw_only(area);
        draw_moved(x, y);
        page_draw(browser.page, browser.address_active ? NULL : browser.focus);
        draw_moved(-x, -y);
        set_drawn_area(before);
        if (browser.list.select) {
            draw_only(area);
            draw_list();
            set_drawn_area(before);
        }
    } else {
        fill(area.x, area.y, area.width, area.height, COLOUR_PAPER);
    }

    area = status_area();
    fill(area.x, area.y, area.width, area.height, COLOUR_FACE);
    draw_sunken(area.x + 1, area.y + 2, area.width - 2, area.height - 3);
    const char *help = toolbar_help(&browser.toolbar);
    char shown[256];
    shorten_text(&font_regular, help ? help : browser.hovered[0] ? browser.hovered : browser.status,
                 area.width - 16, shown, sizeof(shown));
    draw_text(&font_regular, area.x + 7, area.y + 4, shown, strlen(shown), COLOUR_TEXT);
    (void)height;
}

/* --- Using the page ------------------------------------------------------------------------ */

static struct node *control_above(struct node *node)
{
    while (node && !node->control)
        node = node->parent;
    return node;
}

static const char *link_above(struct node *node)
{
    for (; node; node = node->parent) {
        const char *href = node->tag == TAG_A ? node_attribute(node, "href") : NULL;
        if (href)
            return href;
    }
    return NULL;
}

struct sending {
    struct node *form, *button;
    struct submission submission;
    const char *problem;
};

static void prepare_form(void *context)
{
    struct sending *sending = context;
    sending->problem = form_submit(browser.page, sending->form, sending->button,
                                   &sending->submission);
}

static void send_form(struct node *form, struct node *button)
{
    static struct sending sending;
    sending = (struct sending){ .form = form, .button = button };
    if (!form)
        return;
    if (!with_memory(prepare_form, &sending))
        sending.problem = "There is not enough memory to send the form.";
    const char *address = sending.submission.address;
    if (!sending.problem && !is_web(address) &&
        !(url_has_scheme(address, "file") && url_has_scheme(browser.page->address, "file")))
        sending.problem = "The form cannot be sent to such an address.";
    if (sending.problem) {
        free(sending.submission.form);
        set_status(sending.problem);
        return;
    }
    load(address, sending.submission.form, sending.submission.form_length, ARRIVAL_NEW, 0);
}

static bool has_type(const struct node *node, const char *type)
{
    const char *value = node_attribute(node, "type");
    return value && text_is((struct text){ value, strlen(value) }, type);
}

static bool sends_form(const struct node *node)
{
    return node->control && node->control->type == CONTROL_BUTTON && !node->control->is_disabled &&
           (node->tag == TAG_BUTTON ? !has_type(node, "button") && !has_type(node, "reset")
                                    : has_type(node, "submit") || has_type(node, "image"));
}

/* The Enter key works like the first button of the form. */
static void send_from(struct node *field)
{
    struct node *form = control_form(browser.page, field);
    for (struct node *node = browser.page->root; node; node = node_next(node, browser.page->root)) {
        if (node->control && sends_form(node) && control_form(browser.page, node) == form) {
            send_form(form, node);
            return;
        }
    }
    send_form(form, NULL);
}

static void set_focus(struct node *node)
{
    if (node != browser.focus || browser.address_active)
        window_changed(&browser.window);
    browser.focus = node;
    browser.address_active = false;
}

/* Scroll so that a control can be seen. */
static void show_node(const struct node *node)
{
    if (!node || !node->box)
        return;
    const struct box *box = node->box;
    int y = browser.bar.position;
    if (box->y < y)
        y = box->y - 20;
    else if (box->y + box->height > y + browser.bar.visible)
        y = box->y + box->height + 20 - browser.bar.visible;
    scroll_by_user(browser.scroll_x, y);
}

static void use_control(struct node *node, const struct pointer *pointer)
{
    if (node->control->is_disabled)
        return;
    if (node->control->type == CONTROL_SELECT) {
        set_focus(NULL);
        open_list(node);
        return;
    }
    if (control_takes_text(node))
        set_focus(node);
    if (!node->box)
        return;
    struct area page = page_area();
    struct area area = { page.x - browser.scroll_x + node->box->x,
                         page.y - browser.bar.position + node->box->y, node->box->width,
                         node->box->height };
    if (control_click(browser.page, node, area, pointer))
        page_changed();
}

static void toggle_details(struct node *details)
{
    const char *name = "open";
    for (struct attribute **link = &details->attributes; *link; link = &(*link)->next) {
        if (strcmp((*link)->name->text, name) == 0) {
            *link = (*link)->next;
            need_layout();
            return;
        }
    }
    node_set_attribute(browser.page, details, name, "");
    need_layout();
}

/* A button of the mouse has been pressed and released at the same thing. */
static void click(struct node *node, const struct pointer *pointer)
{
    const char *href = link_above(node);
    struct node *control = control_above(node), *label = node_above(node, TAG_LABEL);
    struct node *summary = node_above(node, TAG_SUMMARY);
    if (control && control->control->type == CONTROL_BUTTON) {
        if (sends_form(control))
            send_form(control_form(browser.page, control), control);
        else if (has_type(control, "reset") && !control->control->is_disabled) {
            controls_reset(browser.page, control_form(browser.page, control));
            page_changed();
        }
    } else if (href) {
        follow(href);
    } else if (!control && label && control_of_label(browser.page, label)) {
        struct node *target = control_of_label(browser.page, label);
        if (target->control->type != CONTROL_BUTTON && !control_takes_text(target))
            use_control(target, pointer);
        else if (control_takes_text(target))
            set_focus(target);
    } else if (summary && summary->parent && summary->parent->tag == TAG_DETAILS) {
        toggle_details(summary->parent);
    }
}

static struct node *node_at(int x, int y)
{
    struct area area = page_area();
    if (!browser.page || !browser.page->box || browser.needs_layout || !area_contains(area, x, y))
        return NULL;
    return page_find(browser.page, x - area.x + browser.scroll_x,
                     y - area.y + browser.bar.position);
}

static void hover(int x, int y)
{
    const char *href = link_above(node_at(x, y));
    char address[URL_SIZE];
    bool is_valid = href && url_resolve(href[0] == '#' ? browser.page->address
                                                       : browser.page->base, href, address);
    set_text(browser.hovered, sizeof(browser.hovered), is_valid ? address : "");
}

static void copy_link(struct window *window)
{
    struct node *node = node_at(browser.pointer_x, browser.pointer_y);
    char address[URL_SIZE];
    const char *href = link_above(node);
    if (!href)
        snprintf(address, sizeof(address), "%s", browser.page ? browser.page->address : "");
    else if (!url_resolve(href[0] == '#' ? browser.page->address : browser.page->base, href,
                          address))
        return;
    int error = clipboard_set(CLIPBOARD_TEXT, address, strlen(address));
    if (error)
        dialog_error(window, error_text(error));
}

static void open_link(struct window *window)
{
    char address[URL_SIZE];
    const char *href = link_above(node_at(browser.pointer_x, browser.pointer_y));
    if (href && url_resolve(href[0] == '#' ? browser.page->address : browser.page->base, href,
                            address) && is_allowed(browser.page, address))
        launch(window, (char *const[]){ "browser", address, NULL });
}

static void open_menu(int x, int y)
{
    bool is_link = link_above(node_at(x, y));
    browser.pointer_x = x;
    browser.pointer_y = y;
    const struct menu_item link_items[] = {
        { "Open in New Window", ICON_BROWSER, open_link, false, false },
        { "Copy Link Address", ICON_COPY, copy_link, false, false },
    };
    const struct menu_item page_items[] = {
        { "Back", ICON_BACK, go_back, !can_go_back(NULL), false },
        { "Forward", ICON_FORWARD, go_forward, !can_go_forward(NULL), false },
        { "Reload", ICON_RESTART, reload, !can_reload(NULL), false },
        { "Copy Page Address", ICON_COPY, copy_link, !browser.page, true },
    };
    window_menu(&browser.window, x, y, is_link ? link_items : page_items, is_link ? 2 : 4);
}

/* --- Input --------------------------------------------------------------------------------- */

/* Copy or insert something in a field. Returns whether the key was for that. */
static bool edit_key(const struct key *key)
{
    struct node *focus = browser.address_active ? NULL : browser.focus;
    struct text_field *field = browser.address_active ? &browser.address
                             : focus ? focus->control->field : NULL;
    bool is_secret = focus && focus->control->type == CONTROL_PASSWORD;
    if (key->code == CTRL('V')) {
        size_t length;
        const char *text = clipboard_get(CLIPBOARD_TEXT, &length);
        if (!text)
            return true;
        if (focus) {
            control_insert(focus, text, length);
            return true;
        }
        while (length > 0 && is_blank(*text))
            text++, length--;
        size_t line = 0;
        while (line < length && text[line] != '\n')
            line++;
        field_insert(field, text, line);
        return true;
    }
    if (key->code != CTRL('C') && key->code != CTRL('X'))
        return false;
    if (!field || is_secret || field->length == 0)
        return true;
    if (clipboard_set(CLIPBOARD_TEXT, field->text, (size_t)field->length) == 0 &&
        key->code == CTRL('X')) {
        field->selected = true;
        field_key(field, &(struct key){ .code = KEY_DELETE });
    }
    return true;
}

static void edit_address(void)
{
    if (!browser.address_active)
        browser.address.selected = true;
    browser.address_active = true;
    window_changed(&browser.window);
}

static void address_key(const struct key *key)
{
    if (key->code == KEY_ENTER) {
        struct text_field shown;
        field_set(&shown, browser.page ? browser.page->address : "");
        if (shown.length == NAME_MAX && strcmp(shown.text, browser.address.text) == 0)
            reload(&browser.window); /* there is more of it than fits into the field */
        else
            go_to_text(browser.address.text);
    } else if (key->code == KEY_ESCAPE) {
        browser.address_active = false;
        show_address();
    } else if (!edit_key(key)) {
        field_key(&browser.address, key);
    }
    show_tools();
}

static void scroll_key(const struct key *key)
{
    int x = browser.scroll_x, y = browser.bar.position, page = browser.bar.visible - 30;
    switch (key->code) {
    case KEY_UP:        y -= SCROLL_STEP; break;
    case KEY_DOWN:      y += SCROLL_STEP; break;
    case KEY_LEFT:      x -= SCROLL_STEP; break;
    case KEY_RIGHT:     x += SCROLL_STEP; break;
    case KEY_PAGE_UP:   y -= page; break;
    case ' ':
    case KEY_PAGE_DOWN: y += page; break;
    case KEY_HOME:      y = 0; break;
    case KEY_END:       y = browser.bar.total; break;
    }
    scroll_by_user(x, y);
}

static void handle_key(struct window *window, const struct key *key)
{
    if (browser.list.select) {
        list_key(key);
        return;
    }
    if (key->code == CTRL('L')) {
        edit_address();
        return;
    }
    if (key->code == CTRL('R')) {
        reload(window);
        return;
    }
    if (browser.address_active) {
        address_key(key);
        return;
    }
    if (key->code == '\t') {
        struct node *next = browser.page && browser.page->box
                                ? control_next(browser.page, browser.focus) : NULL;
        set_focus(next);
        show_node(next);
        return;
    }
    if (key->code == KEY_ESCAPE) {
        if (browser.state != IDLE)
            stop(window);
        set_focus(NULL);
        return;
    }
    if (browser.focus) {
        if (key->code == KEY_ENTER && browser.focus->control->field)
            send_from(browser.focus);
        else if (edit_key(key) || control_key(browser.focus, key))
            page_changed();
        return;
    }
    if (key->code == KEY_BACKSPACE)
        go_back(window);
    else
        scroll_key(key);
}

/* Returns whether it was for the scroll bar. */
static bool scroll_pointer(const struct pointer *pointer)
{
    if (pointer->action == POINTER_WHEEL) {
        scroll_by_user(browser.scroll_x, browser.bar.position + SCROLL_STEP * pointer->wheel);
        hover(pointer->x, pointer->y);
        return true;
    }
    int before = browser.bar.position;
    bool was_dragging = browser.bar.dragging;
    if (!scrollbar_pointer(&browser.bar, bar_area(), pointer))
        return false;
    int distance = browser.bar.position - before;
    if (!was_dragging && !browser.bar.dragging && (distance == 1 || distance == -1))
        scrollbar_move(&browser.bar, before + distance * SCROLL_STEP); /* one of the arrows */
    if (browser.bar.position != before) {
        page_changed();
        browser.needs_look = true;
        scroll_by_user(browser.scroll_x, browser.bar.position);
    }
    return true;
}

static void handle_pointer(struct window *window, const struct pointer *pointer)
{
    update_layout();
    if (browser.list.select && !browser.bar.dragging) {
        list_pointer(pointer);
        return;
    }
    if (!browser.bar.dragging &&
        toolbar_pointer(&browser.toolbar, window, pointer, status_area())) {
        set_text(browser.hovered, sizeof(browser.hovered), "");
        return;
    }
    if (pointer->action == POINTER_LEFT) {
        set_text(browser.hovered, sizeof(browser.hovered), "");
        return;
    }
    if (scroll_pointer(pointer))
        return;
    bool is_left = pointer->button == BUTTON_LEFT;
    if (pointer->action == POINTER_PRESSED &&
        area_contains(address_area(), pointer->x, pointer->y)) {
        if (browser.address_active && is_left)
            field_pointer(&browser.address, address_area(), pointer);
        edit_address();
        return;
    }
    if (pointer->action == POINTER_MOVED) {
        hover(pointer->x, pointer->y);
        return;
    }
    struct node *node = node_at(pointer->x, pointer->y);
    if (pointer->action == POINTER_PRESSED) {
        struct node *control = control_above(node);
        browser.pressed = is_left ? node : NULL;
        if (!area_contains(page_area(), pointer->x, pointer->y))
            return;
        if (pointer->button == BUTTON_RIGHT) {
            open_menu(pointer->x, pointer->y);
        } else if (is_left && control && control->control->type != CONTROL_BUTTON) {
            browser.pressed = NULL;
            if (!control_takes_text(control))
                set_focus(NULL);
            use_control(control, pointer);
        } else if (is_left) {
            set_focus(NULL);
        }
    } else if (pointer->action == POINTER_RELEASED && is_left) {
        struct node *pressed = browser.pressed;
        browser.pressed = NULL;
        if (pressed && pressed == node)
            click(node, pointer);
    }
}

/* --- The window ------------------------------------------------------------------------------ */

static void resized(struct window *window, int width, int height)
{
    (void)window;
    bool is_same_page = width == browser.width && height == browser.height;
    browser.width = width;
    browser.height = height;
    if (!is_same_page)
        need_layout();
}

static void closed(struct window *window)
{
    (void)window;
    stop_loading();
}

static const struct window_type type = {
    .draw = draw,
    .key = handle_key,
    .pointer = handle_pointer,
    .resized = resized,
    .closed = closed,
    .min_width = 340,
    .min_height = 200,
};

/* Find out what the argument is: a file, or else an address. */
static void open_argument(const char *argument)
{
    struct file_status status;
    char path[2 * PATH_MAX];
    if (stat(argument, &status) != 0) {
        go_to_text(argument);
        return;
    }
    int length = argument[0] == '/' ? 0 : getcwd(path, PATH_MAX);
    snprintf(path + (length > 0 ? length : 0), PATH_MAX, "%s%s", length > 0 ? "/" : "", argument);

    /* Characters with a meaning in addresses are encoded here, and others by url_resolve(). */
    char whole[URL_SIZE] = "file://", address[URL_SIZE];
    size_t used = strlen(whole);
    for (const char *c = path; *c && used + 4 < sizeof(whole); c++) {
        if (*c == '%' || *c == '?' || *c == '#')
            used += (size_t)snprintf(whole + used, sizeof(whole) - used, "%%%02X", (unsigned)*c);
        else
            whole[used++] = *c;
    }
    whole[used] = '\0';
    if (url_resolve(NULL, whole, address))
        navigate(address, ARRIVAL_NEW);
}

static const char *argument;

static void run(void)
{
    application.update = update;
    application.ready = read_files;
    browser.current = browser.wanted_scroll = -1;
    browser.width = 760;
    browser.height = 560;
    toolbar_init(&browser.toolbar, tools, sizeof(tools) / sizeof(tools[0]));
    window_open(&browser.window, &type, browser.width, browser.height, PROGRAM, NULL);
    if (argument)
        open_argument(argument);
    else
        navigate(START_PAGE, ARRIVAL_NEW);
    gui_run(&application);
}

/* Pages can have many elements in each other, for which the usual stack is too small. */
__attribute__((noinline)) static void run_with_stack(char *stack)
{
    char *top = stack + STACK_SIZE;
    __asm__ volatile("mov %%rsp, %%rbx\n\t"
                     "mov %0, %%rsp\n\t"
                     "call *%1\n\t"
                     "mov %%rbx, %%rsp"
                     : "+D"(top)
                     : "S"(run)
                     : "rax", "rbx", "rcx", "rdx", "r8", "r9", "r10", "r11", "r12", "r13", "r14",
                       "r15", "memory", "cc");
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--fetch") == 0)
        return fetch();
    if (argc > 2 || (argc == 2 && argv[1][0] == '-')) {
        fdprintf(STDERR, "usage: browser [address or file]\n");
        return 2;
    }
    argument = argv[1];
    gui_start("browser");
    fonts_start();
    char *stack = malloc(STACK_SIZE);
    if (!stack) {
        complain("browser", "stack", -ENOMEM);
        return 1;
    }
    run_with_stack(stack);
    return 0;
}
