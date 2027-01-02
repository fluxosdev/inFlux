#include "browser.h"

/*
 * browser [--trace] [address or file]
 *
 * A web browser: the window with the page, and the way from one page to the next.
 */

#define START_PAGE "file:///usr/share/browser/start.html"
#define PROGRAM    "Web Browser"

#define STATUS_HEIGHT 22
#define FIND_HEIGHT   30
#define ADDRESS_X     214
#define ROW_HEIGHT    18 /* in the list of a select */
#define SCROLL_STEP   48
#define DRAG_DISTANCE 4  /* in pixels, before the mouse selects something */
#define DRAG_INTERVAL 40 /* in milliseconds, for scrolling while it does */
#define MOVE_INTERVAL 20 /* in milliseconds, to look whether a picture has to move */

#define TOOLS          6
#define MAX_HISTORY    64
#define MAX_LOADING    MAX_APPLICATION_FILES /* style sheets, scripts or pictures at once */
#define SHEET_TIMEOUT  12000 /* in milliseconds, for all of them. Then the page is shown without. */
#define MAX_REFRESHES  5
#define PICTURE_SCREENS 2     /* pictures are loaded if they are not further away than this */
#define READ_TIME      10     /* in milliseconds, before something else can happen */
#define PICTURE_DELAY  300    /* so many milliseconds are between changes because of pictures */
#define STACK_SIZE     0x200000
#define SCRIPT_STACK   0x100000 /* the part of it that scripts can use */
#define SCRIPT_TIMEOUT 12000    /* in milliseconds, for loading one of them */
#define MAX_MOVES      20       /* of scripts to other pages until the user does something */
#define KEY_TIME       130      /* milliseconds until a key that is not repeated is released */

/* A page that has been visited. */
struct visit {
    char *address;
    char *form; /* what has been sent to get it, or NULL */
    size_t form_length;
    char *from; /* the page that has sent us there, or NULL if it was the user */
    int scroll, zoom;
    int number;      /* another one for each visit */
    int page_number; /* the same for all that are about one page, as it was loaded */
};

/* What scripts have to be told at the next opportunity. */
#define NEWS_SCROLLED 1
#define NEWS_RESIZED  2
#define NEWS_MOVED    4 /* to another place in the history, for the same page */
#define NEWS_HASH     8 /* the part of the address after the # is another one */
#define NEWS_PICTURES 16
#define NEWS_SHEETS   32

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
    int zoom;                 /* of all pages, in percent */
    int page_count, visit_number; /* the last numbers for struct visit */
    int close_count;          /* how many pages have been closed */
    char home_of_links[URL_SIZE]; /* the page with the bookmarks */
    bool is_bookmarked;           /* the page that is shown */

    /* What the user is looking for. */
    struct {
        bool is_open, is_active; /* when it is active, keys go to it */
        struct text_field field;
        int pressed; /* one of its buttons, or -1 */
    } find;

    /* The text that is selected. */
    struct {
        struct range range; /* in the text of the page */
        uint32_t hash;      /* of that text, to find out whether it still is the same */
        size_t anchor;      /* where it has been started */
        int x, y;           /* where the button has been pressed, on the page */
        int pointer_x, pointer_y; /* where the pointer is now, in the window */
        bool is_held, is_dragging;
        uint64_t scroll_time; /* when to scroll the next time */
    } selection;

    struct visit visits[MAX_HISTORY];
    int visit_count, current; /* -1 if there is none */

    /* For the scripts of the page. */
    int news;
    bool is_complete;      /* all has been loaded, and the scripts know that */
    bool was_used;         /* the user has done something with this page */
    int move_count;        /* how often scripts have gone somewhere since the user did */
    struct node *over;     /* the element under the pointer, or NULL */
    uint32_t text_before;  /* in the focus when it got there, as a hash */
    struct key held;       /* the last key. The code is 0 if it has been released. */
    uint64_t held_until;
    bool is_asking;        /* a script waits for the answer to a question */
    bool is_yes;           /* and this is it */
    char answer[NAME_MAX + 1];

    /* Where a script wants to go. That has to wait until it is done. */
    struct {
        enum { GO_NOWHERE, GO_TO, GO_BY, GO_SEND } type;
        char address[URL_SIZE];
        bool replaces;
        int steps;
        char *form;
        size_t form_length;
    } wish;

    /* What is being loaded. LOADING_REST is for what the page that is shown needs: pictures,
     * scripts, and style sheets that scripts have added. */
    enum { IDLE, LOADING_PAGE, LOADING_SHEETS, LOADING_REST } state;
    enum arrival arrival;
    int target;
    int refreshes;       /* how many pages in a row have sent us elsewhere */
    bool was_guessed;    /* the user has not said whether it is http or https */
    struct visit loaded; /* which becomes a part of the history */
    struct transfer transfer;
    struct page *next_page; /* which is shown when its style sheets are there */
    struct loading {
        struct transfer transfer;
        /* What this is for. All of them are NULL if this is not used. */
        struct sheet *sheet;     /* of `next_page` if there is one, and else of `page` */
        struct picture *picture; /* of `page`, as well as this: */
        struct script *script;
        uint64_t until;          /* for a script: when it is too late */
        int width, height;       /* how large the picture will be shown */
    } files[MAX_LOADING];
    uint64_t sheets_until;
    bool wants_rest; /* false if the user has stopped it */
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
bool browser_trace;

static void load(const char *address, char *form, size_t form_length, const char *from,
                 enum arrival arrival, int target);
static void load_rest(void);
static void move_things(void);
static void release_key(void);

/* Scripts have to be told something. */
static void add_news(int news)
{
    if (!browser.page || !browser.page->runs_scripts)
        return;
    browser.news |= news;
    application.frame = move_things;
}

/* --- Where things are ----------------------------------------------------------- */

/* The height of what is below the page for finding something. */
static int find_height(void)
{
    return browser.find.is_open ? FIND_HEIGHT : 0;
}

/* The part of the window for the page, without the frame around it. */
static struct area page_area(void)
{
    return (struct area){ 1, TOOLBAR_HEIGHT + 1, browser.width - SCROLLBAR_WIDTH - 2,
                          browser.height - TOOLBAR_HEIGHT - STATUS_HEIGHT - find_height() - 2 };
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

static struct area find_area(void)
{
    return (struct area){ 0, browser.height - STATUS_HEIGHT - FIND_HEIGHT, browser.width,
                          FIND_HEIGHT };
}

static struct area find_field_area(void)
{
    struct area area = find_area();
    int width = browser.width - 330;
    return (struct area){ 42, area.y + 4, width > 300 ? 300 : width, 23 };
}

enum find_button { FIND_PREVIOUS, FIND_NEXT, FIND_CLOSE, FIND_BUTTONS };

static struct area find_button_area(int button)
{
    struct area field = find_field_area();
    int x = button == FIND_CLOSE ? browser.width - 64
                                 : field.x + field.width + 6 + button * 70;
    return (struct area){ x, field.y, button == FIND_CLOSE ? 58 : 66, 23 };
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
    static const char *const starts[] = { "\x89PNG\r\n\x1A\n", "\xFF\xD8\xFF", "GIF87a", "GIF89a" };
    struct text type = type_of(transfer);
    if (is_picture_type(type))
        return true;
    if (type.length > 0 && !text_is(type, "application/octet-stream"))
        return false;
    for (size_t i = 0; i < sizeof(starts) / sizeof(starts[0]); i++) {
        if (transfer->length > strlen(starts[i]) &&
            memcmp(transfer->data, starts[i], strlen(starts[i])) == 0)
            return true;
    }
    return transfer->length > 12 && memcmp(transfer->data, "RIFF", 4) == 0 &&
           memcmp(transfer->data + 8, "WEBP", 4) == 0;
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
    if (!is_text) {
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

/* Looking for something does not change the layout. */
static void layout(void *context)
{
    (void)context;
    struct area area = page_area();
    browser.page->zoom = browser.zoom;
    if (browser.page->needs_sheets) {
        page_find_sheets(browser.page);
        css_parse_sheets(browser.page);
    }
    page_layout(browser.page, area.width, area.height + find_height());
}

static void get_content(void *context)
{
    *(struct content **)context = content_get(browser.page);
}

/* The text of the page, or NULL if there is none. */
static struct content *need_content(void)
{
    struct content *content = NULL;
    if (!browser.page || browser.needs_layout || !with_memory(get_content, &content))
        return NULL;
    return content;
}

static void find_matches(void *context)
{
    (void)context;
    content_find(browser.page, browser.find.is_open ? browser.find.field.text : "");
}

static bool has_selection(void)
{
    return browser.selection.range.end > browser.selection.range.start;
}

static void select_range(struct content *content, struct range range)
{
    browser.selection.range = range;
    browser.selection.hash = content ? content->hash : 0;
    if (content)
        content->selection = range;
    page_changed();
}

static void stop_dragging(void)
{
    browser.selection.is_held = browser.selection.is_dragging = false;
}

static void select_nothing(void)
{
    stop_dragging();
    if (has_selection())
        select_range(browser.page ? browser.page->content : NULL, (struct range){ 0 });
}

/* After a layout: show again what has been found and selected, if it is still there. */
static void restore_marks(int current)
{
    bool is_finding = browser.find.is_open && browser.find.field.length > 0;
    if (!is_finding && !has_selection())
        return;
    struct content *content = need_content();
    if (!content || content->hash != browser.selection.hash) {
        select_nothing();
        stop_dragging();
    } else {
        content->selection = browser.selection.range;
    }
    if (content && is_finding && with_memory(find_matches, NULL))
        content->current = current < content->match_count ? current : -1;
}

static void stop_pictures(void);
static void clear_files(void);
static void prepare_wait(void);

/* Nothing may use the page or its elements after this. */
static void close_page(void)
{
    scripts_close();
    page_close(browser.page);
    browser.page = NULL;
    browser.focus = browser.pressed = browser.over = browser.list.select = NULL;
    browser.held.code = 0;
    browser.news = 0;
    browser.close_count++;
}

static void show_message(const char *title, const char *message)
{
    char address[URL_SIZE];
    snprintf(address, sizeof(address), "%s", browser.page ? browser.page->address : START_PAGE);
    if (browser.state == LOADING_REST) { /* all of that is for the page that is closed now */
        clear_files();
        browser.needs_look = true;
        prepare_wait();
    }
    select_nothing();
    close_page(); /* before the message is made, as there may be no memory for both */
    browser.page = message_page(title, message, address, "");
    if (browser.page) {
        browser.page->needs_sheets = true;
        with_memory(layout, NULL);
    }
    browser_title_changed();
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
        add_news(NEWS_SCROLLED);
    }
}

/* Show the open list of a select next to it, also after that has moved. */
static void place_list(void)
{
    struct node *select = browser.list.select;
    if (!select)
        return;
    struct area page = page_area();
    int count = 0;
    while (select_option(select, count))
        count++;
    int x = select->box ? page.x + select->box->x - browser.scroll_x : 0;
    int y = select->box ? page.y + select->box->y - browser.bar.position : 0;
    int width = select->box ? select->box->width : 0;
    int bottom = select->box ? y + select->box->height : 0;
    if (count == 0 || !select->box || bottom <= page.y || y >= page.y + page.height) {
        close_list();
        return;
    }
    int below = page.y + page.height - bottom, above = y - page.y;
    int room = below > above || below >= count * ROW_HEIGHT + 4 ? below : above;
    int rows = (room - 4) / ROW_HEIGHT;
    rows = rows < 1 ? 1 : rows > count ? count : rows;
    int height = rows * ROW_HEIGHT + 4;
    browser.list.area = (struct area){ x, room == below ? bottom : y - height, width, height };
    page_changed();
    if (count == browser.list.count && rows == browser.list.bar.visible)
        return; /* only the place is another one */
    browser.list.count = count;
    browser.list.hovered = -1;
    browser.list.bar = (struct scrollbar){ .total = count, .visible = rows };
    for (int i = 0; i < count; i++) {
        if (select_option(select, i) == select->control->chosen) {
            browser.list.hovered = i;
            scrollbar_move(&browser.list.bar, i - rows / 2);
        }
    }
}

/* The user wants to be somewhere else than where the address says. */
static void scroll_by_user(int x, int y)
{
    browser.wanted_scroll = -1;
    browser.wanted_name = NULL;
    scroll_to(x, y);
    load_rest();
}

/* Do the layout, if necessary without pictures, as they can need a lot of memory. */
static bool try_layout(void)
{
    if (with_memory(layout, NULL))
        return true;
    stop_pictures();
    browser.wants_rest = false;
    return pictures_drop(browser.page, 0) && with_memory(layout, NULL);
}

/* Do the layout if something has changed since the last time. */
static void update_layout(void)
{
    if (!browser.needs_layout || browser.is_asking)
        return;
    browser.needs_layout = false;
    browser.layout_time = 0;
    int position = browser.bar.position;
    struct node *anchor = browser.page && browser.page->box && position > 0
                              ? page_anchor(browser.page, position, page_area().height) : NULL;
    int distance = anchor ? anchor->box->y - position : 0;
    int match = browser.page && browser.page->content ? browser.page->content->current : -1;
    uint64_t start = uptime();
    if (browser.page && !try_layout()) {
        if (scripts_are_running()) { /* the page cannot be closed now, but maybe it works so */
            browser.needs_layout = true;
            memory_leave();
        }
        show_message("The page cannot be shown", "There is not enough memory for it.");
        anchor = NULL;
    }
    browser.layout_duration = uptime() - start;
    restore_marks(match);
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
    place_list();
    browser.needs_look = true;
    load_rest();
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

static void show_tools(void)
{
    window_area_changed(&browser.window,
                        (struct area){ 0, 0, browser.width, TOOLBAR_HEIGHT });
}

/* Find out whether the page is one of the bookmarks. */
static void look_for_bookmark(void)
{
    bool is_bookmarked = browser.page && bookmarks_have(browser.page->address);
    if (is_bookmarked != browser.is_bookmarked)
        show_tools();
    browser.is_bookmarked = is_bookmarked;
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
    free(visit->from);
    *visit = (struct visit){ 0 };
}

static void save_scroll(void)
{
    if (browser.current >= 0 && !browser.needs_layout)
        browser.visits[browser.current].scroll = browser.bar.position;
    if (browser.current >= 0)
        browser.visits[browser.current].zoom = browser.zoom;
}

/* Take the page that has been loaded into the history, along with the memory of `visit`. */
static void arrive(struct visit visit, enum arrival arrival, int target)
{
    save_scroll();
    visit.page_number = browser.page_count;
    visit.number = ++browser.visit_number;
    if (arrival == ARRIVAL_VISIT && target < browser.visit_count) {
        browser.current = target;
        int zoom = browser.visits[target].zoom;
        visit.number = browser.visits[target].number;
        visit.scroll = browser.visits[target].scroll;
        if (zoom > 0 && zoom != browser.zoom) /* this is about right */
            visit.scroll = (int)((int64_t)visit.scroll * browser.zoom / zoom);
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

static bool is_used(const struct loading *file)
{
    return file->sheet || file->picture || file->script;
}

static void clear_file(struct loading *file)
{
    if (is_used(file))
        transfer_clear(&file->transfer);
    if (file->picture && file->picture->state == PICTURE_LOADING)
        file->picture->state = file->picture->pixels ? PICTURE_READY : PICTURE_NEW;
    if (file->script)
        script_not_loaded(file->script);
    file->sheet = NULL;
    file->picture = NULL;
    file->script = NULL;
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
    if (browser.state != LOADING_REST)
        return;
    for (int i = 0; i < MAX_LOADING; i++) {
        if (browser.files[i].picture)
            clear_file(&browser.files[i]);
    }
    browser.needs_look = true;
    prepare_wait();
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
    browser.page_count++;
    arrive(browser.loaded, browser.arrival, browser.target);
    browser.loaded = (struct visit){ 0 };
    select_nothing();
    close_page();
    browser.page = page;
    look_for_bookmark();
    page->zoom = browser.zoom; /* scripts can ask for these before there is a layout */
    page->view_width = page_area().width;
    page->view_height = page_area().height + find_height();
    values_zoom(page->zoom);
    for (struct sheet *sheet = page->sheets; sheet; sheet = sheet->next)
        sheet->text = sheet->text ? sheet->text : ""; /* it has not come in time */
    bool is_usable = with_memory(parse_sheets, page);
    browser.wants_rest = true;
    browser.was_used = browser.is_complete = false;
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
    if (is_usable) {
        scripts_open(browser.page);
        application.frame = move_things;
        load_rest();
    }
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

/* The page that style sheets are loaded for. */
static struct page *sheet_page(void)
{
    return browser.next_page ? browser.next_page : browser.page;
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
    loaded->sheet->base = arena_copy(&sheet_page()->arena, loaded->address,
                                     strlen(loaded->address));
    page_load_sheet(sheet_page(), loaded->sheet, loaded->text, loaded->length);
}

static void load_sheet(struct sheet *sheet, const char *text, size_t length, const char *address)
{
    struct loaded_sheet loaded = { sheet, text, length, address };
    if (!with_memory(use_sheet, &loaded)) {
        sheet->text = "";
        sheet->length = 0;
    }
    if (!browser.next_page) { /* a script has added it to the page that is shown */
        sheet->is_new = true;
        browser.page->needs_sheets = true;
        add_news(NEWS_SHEETS);
        need_layout();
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
                     is_allowed(sheet_page(), transfer->address);
    load_sheet(file->sheet, is_usable ? transfer->data : "", is_usable ? transfer->length : 0,
               transfer->address);
    clear_file(file);
}

/* Start to load those style sheets that are not there yet. Returns whether we have to wait. */
static bool start_sheets(struct page *page)
{
    struct sheet *next;
    for (struct sheet *sheet = page->sheets; sheet; sheet = next) {
        next = sheet->next;
        if (sheet->text || is_loading(sheet))
            continue;
        if (!is_allowed(page, sheet->address)) {
            load_sheet(sheet, "", 0, sheet->address);
            continue;
        }
        struct loading *file = find_free();
        if (!file)
            break;
        file->sheet = sheet;
        transfer_start_sheet(&file->transfer, sheet->address, page->address);
        if (file->transfer.is_done)
            finish_sheet(file);
    }
    for (int i = 0; i < MAX_LOADING; i++) {
        if (browser.files[i].sheet)
            return true;
    }
    return false;
}

/* Start to load more style sheets, or show the page if there are no more. */
static void continue_sheets(void)
{
    if (start_sheets(browser.next_page))
        prepare_wait();
    else
        show_page();
}

/* --- Scripts in files of their own ------------------------------------------------------ */

static void finish_script(struct loading *file)
{
    struct transfer *transfer = &file->transfer;
    struct script *script = file->script;
    struct text type = { transfer->type, strlen(transfer->type) };
    bool is_usable = transfer->is_done && transfer->status == 200 && !transfer->problem[0] &&
                     !text_contains(type, "html") && is_allowed(browser.page, transfer->address);
    if (browser_trace && !is_usable) {
        char address[256];
        trace_address(transfer->address, address, sizeof(address));
        const char *reason = !transfer->is_done ? "timed out" :
                             transfer->problem[0] ? "transfer failed" :
                             transfer->status != 200 ? "unexpected status" :
                             text_contains(type, "html") ? "response is HTML" : "blocked address";
        fdprintf(STDERR, "browser trace: script rejected url=%s reason=%s\n", address, reason);
    }
    char *data = NULL;
    size_t length = transfer->length;
    if (is_usable) {
        /* Give the runner the download buffer. A successful empty script still has source. */
        data = transfer->data ? transfer->data : malloc(1);
        transfer->data = NULL;
    }
    file->script = NULL;
    transfer_clear(transfer);
    script_loaded(script, data, length);
}

static void start_scripts(void)
{
    struct loading *file;
    struct script *script;
    while (browser.wants_rest && (file = find_free()) && (script = scripts_next())) {
        const char *address = script_address(script);
        if (!is_allowed(browser.page, address)) {
            if (browser_trace) {
                char shown[256];
                trace_address(address, shown, sizeof(shown));
                fdprintf(STDERR, "browser trace: script blocked url=%s\n", shown);
            }
            script_loaded(script, NULL, 0);
            continue;
        }
        file->script = script;
        file->until = uptime() + SCRIPT_TIMEOUT;
        transfer_start_script(&file->transfer, address, browser.page->address);
        if (file->transfer.is_done)
            finish_script(file);
    }
}

/* Do not wait for a server that does not answer. */
static void stop_late_scripts(void)
{
    for (int i = 0; i < MAX_LOADING; i++) {
        if (browser.files[i].script && uptime() > browser.files[i].until)
            finish_script(&browser.files[i]);
    }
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
    add_news(NEWS_PICTURES);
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
        picture_take(picture, decoded, transfer->data);
        transfer->data = NULL;
        if (picture->changes)
            application.frame = move_things;
        /* We only get less than we have asked for if all of it would be too much. */
        bool is_less = decoded->stored_width < file->width || decoded->stored_height < file->height;
        picture->is_reduced_always = decoded->is_drawing ? is_less
                                   : decoded->factor > 1 && (file->width == 0 || is_less);
        picture->state = PICTURE_READY;
        picture_remember(picture);
        add_news(NEWS_PICTURES);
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
    transfer_start_picture(&file->transfer, address, file->width, file->height,
                           browser.page->address);
    if (file->transfer.is_done) {
        finish_picture(file);
        return false;
    }
    return true;
}

/* Load pictures that are close to what can be seen. */
static void start_pictures(void)
{
    browser.needs_look = false;
    int height = page_area().height;
    pictures_look(browser.page, browser.bar.position, height);
    application.frame = move_things; /* if nothing moves, this ends at once */
    if (!browser.layout_time)
        pictures_reduce(browser.page);
    if (lacks_memory())
        pictures_drop(browser.page, (PICTURE_SCREENS + 1) * height);
    struct loading *file;
    struct picture *picture;
    while (browser.wants_rest && (file = find_free()) &&
           (picture = pictures_next(browser.page, PICTURE_SCREENS * height)))
        start_picture(file, picture);
}

/* Load what the page that is shown still needs, if there is nothing more important to do. */
static void load_rest(void)
{
    if ((browser.state != IDLE && browser.state != LOADING_REST) || !browser.page)
        return;
    start_scripts();
    if (browser.page->runs_scripts)
        start_sheets(browser.page);
    bool has_layout = !browser.needs_layout && browser.page->box;
    if (has_layout && browser.needs_look)
        start_pictures();

    bool is_loading_some = false, has_scripts = false;
    for (int i = 0; i < MAX_LOADING; i++) {
        is_loading_some |= is_used(&browser.files[i]);
        has_scripts |= browser.files[i].script != NULL;
    }
    prepare_wait();
    if (is_loading_some != (browser.state == LOADING_REST)) {
        browser.state = is_loading_some ? LOADING_REST : IDLE;
        if (is_loading_some)
            set_status(has_scripts ? "Loading the scripts..." : "Loading the pictures...");
        else if (strncmp(browser.status, "Loading", 7) == 0)
            set_status("");
        show_tools();
    }
    if (has_layout && !is_loading_some && !browser.layout_time && !scripts_are_missing()) {
        browser.wanted_scroll = -1; /* nothing on the page will move any more */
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
        select_nothing();
        close_page();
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
        load(next, NULL, 0, address, browser.arrival, browser.target);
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
        else if (file->script)
            finish_script(file);
        else
            finish_picture(file);
    }
    if (browser.state == LOADING_SHEETS)
        continue_sheets();
    load_rest();
    show_pictures();
}

/* Called now and then. */
static void update(void)
{
    if (browser.state == LOADING_SHEETS && uptime() > browser.sheets_until)
        show_page();
    stop_late_scripts();
    load_rest();
    show_pictures();
    if (bookmarks_changed())
        look_for_bookmark();
}

/* Get a page. This takes over the memory of `form`. `from` is the address of the page with the link
 * or form, or NULL if the user wants to go there. */
static void load(const char *address, char *form, size_t form_length, const char *from,
                 enum arrival arrival, int target)
{
    static char wanted[URL_SIZE], page[URL_SIZE]; /* they can be a part of what is cleared now */
    snprintf(wanted, sizeof(wanted), "%s", address);
    snprintf(page, sizeof(page), "%s", from ? from : "");
    stop_loading();
    if (strcmp(wanted, browser.home_of_links) == 0)
        bookmarks_create();
    browser.loaded = (struct visit){ .address = copy_data(wanted, strlen(wanted)), .form = form,
                                     .form_length = form_length,
                                     .from = from ? copy_data(page, strlen(page)) : NULL };
    browser.arrival = arrival;
    browser.target = target;
    browser.refreshes = 0;
    browser.was_guessed = false;
    browser.state = LOADING_PAGE;
    transfer_start(&browser.transfer, wanted, form, form_length, from ? page : NULL);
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

/* Whether two addresses are the same up to the #. */
static bool is_same_file(const char *a, const char *b)
{
    while (*a && *a != '#' && *a == *b)
        a++, b++;
    return (!*a || *a == '#') && (!*b || *b == '#');
}

/* Whether an address is that of a part of the page that is shown. */
static bool is_within_page(const char *address)
{
    return url_fragment(address) && browser.page && is_same_file(address, browser.page->address);
}

/* The page stays, but it has another address. */
static void change_address(const char *address)
{
    struct page *page = browser.page;
    if (strcmp(page->base, page->address) == 0)
        snprintf(page->base, sizeof(page->base), "%s", address);
    snprintf(page->address, sizeof(page->address), "%s", address);
    if (!browser.address_active)
        show_address();
    look_for_bookmark();
    show_tools();
}

static void go_within_page(const char *address, enum arrival arrival)
{
    struct visit visit = { .address = copy_data(address, strlen(address)) };
    if (strcmp(address, browser.page->address) != 0)
        add_news(NEWS_HASH);
    arrive(visit, arrival, browser.current);
    change_address(address);
    browser.wanted_scroll = 0;
    go_to_name(url_fragment(address));
    need_layout();
}

/* Go to an address that is complete. `from` is as for load(). */
static void navigate(const char *address, const char *from, enum arrival arrival)
{
    if (is_within_page(address)) {
        if (browser.state != LOADING_REST)
            stop_loading();
        go_within_page(address, arrival);
        return;
    }
    if (is_web(address) || url_has_scheme(address, "file")) {
        load(address, NULL, 0, from, arrival, 0);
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
    if (url_has_scheme(reference, "javascript")) {
        script_run_address(reference);
        return;
    }
    if (!url_resolve(reference[0] == '#' ? browser.page->address : browser.page->base, reference,
                     address))
        set_status("The address of this link is not valid.");
    else if (url_has_scheme(address, "file") && !url_has_scheme(browser.page->address, "file"))
        set_status("Pages from the web cannot open files of this computer.");
    else if (scripts_are_running())
        browser_go(address, false);
    else
        navigate(address, browser.page->address, ARRIVAL_NEW);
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
    navigate(address, NULL, ARRIVAL_NEW);
    browser.was_guessed = is_guessed && browser.state == LOADING_PAGE;
}

static void send_again(struct window *window, const char *input)
{
    (void)window, (void)input;
    const struct visit *visit = &browser.visits[browser.target];
    if (browser.target < browser.visit_count && visit->address && visit->form)
        load(visit->address, copy_data(visit->form, visit->form_length), visit->form_length,
             visit->from, ARRIVAL_VISIT, browser.target);
}

/* Go to another visit of the page that is shown. */
static void go_to_same_page(int index)
{
    const struct visit *visit = &browser.visits[index];
    bool has_other_hash = strcmp(visit->address, browser.page->address) != 0 &&
                          is_same_file(visit->address, browser.page->address);
    if (browser.state != LOADING_REST)
        stop_loading();
    save_scroll();
    browser.current = index;
    browser.wanted_scroll = visit->scroll;
    browser.wanted_name = NULL;
    change_address(visit->address);
    add_news(NEWS_MOVED | (has_other_hash ? NEWS_HASH : 0));
    need_layout();
}

static void go_to_visit(int index)
{
    if (index < 0 || index >= browser.visit_count || !browser.visits[index].address)
        return;
    const struct visit *visit = &browser.visits[index];
    if (index != browser.current && browser.page && browser.page->runs_scripts &&
        visit->page_number == browser.visits[browser.current].page_number) {
        go_to_same_page(index);
        return;
    }
    if (visit->form) { /* that could order something twice */
        stop_loading();
        browser.target = index;
        dialog_ask(&browser.window, PROGRAM, "This page is the answer to a form, which has to be "
                   "sent again to see it.", NULL, "Send", send_again);
        return;
    }
    load(visit->address, NULL, 0, NULL, ARRIVAL_VISIT, index);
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
    if (browser.state == LOADING_REST)
        browser.wants_rest = false;
    stop_loading();
    if (!browser.wants_rest)
        scripts_load_no_more();
    set_status("Stopped.");
}

static void go_home(struct window *window)
{
    (void)window;
    navigate(START_PAGE, NULL, ARRIVAL_NEW);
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

/* --- Bookmarks ------------------------------------------------------------------------- */

static void open_bookmarks(struct window *window)
{
    (void)window;
    navigate(browser.home_of_links, NULL, ARRIVAL_NEW);
}

/* The file has been changed, or that did not work. */
static void bookmark_done(const char *message, int error)
{
    if (error) {
        char text[256];
        snprintf(text, sizeof(text), "The bookmarks cannot be changed: %s", error_text(error));
        set_status(text);
        return;
    }
    look_for_bookmark();
    if (browser.page && strcmp(browser.page->address, browser.home_of_links) == 0)
        reload(&browser.window);
    set_status(message);
}

static void remove_bookmark(const char *address)
{
    bookmark_done("The bookmark has been removed.", bookmarks_remove(address));
}

/* Add the page, or remove it if it is there. */
static void change_bookmark(struct window *window)
{
    (void)window;
    if (!browser.page)
        return;
    char address[URL_SIZE]; /* the page can be closed */
    snprintf(address, sizeof(address), "%s", browser.page->address);
    look_for_bookmark();
    if (browser.is_bookmarked) {
        remove_bookmark(address);
        return;
    }
    const char *title = browser.page->title;
    bookmark_done("The page has been added to the bookmarks.",
                  bookmarks_add(address, title && title[0] ? title : address));
}

static bool has_page(const struct window *window)
{
    (void)window;
    return browser.page;
}

/* What the buttons do depends on what is going on. */
static const struct tool *current_tools(void)
{
    static struct tool tools[] = {
        { ICON_BACK, "Go back to the previous page", go_back, can_go_back, false },
        { ICON_FORWARD, "Go forward again", go_forward, can_go_forward, false },
        { 0 },
        { ICON_HOME, "Go to the start page", go_home, NULL, false },
        { 0 },
        { ICON_BOOKMARKS, "Show the bookmarks", open_bookmarks, NULL, false },
    };
    _Static_assert(sizeof(tools) / sizeof(tools[0]) == TOOLS, "the number of buttons");
    tools[2] = browser.state == IDLE
                   ? (struct tool){ ICON_RESTART, "Load this page again", reload, can_reload, true }
                   : (struct tool){ ICON_STOP, "Stop loading", stop, NULL, true };
    tools[4] = browser.is_bookmarked
                   ? (struct tool){ ICON_BOOKMARK, "Remove this page from the bookmarks",
                                    change_bookmark, has_page, true }
                   : (struct tool){ ICON_NO_BOOKMARK, "Add this page to the bookmarks",
                                    change_bookmark, has_page, true };
    return tools;
}

/* --- Finding something --------------------------------------------------------------------- */

static void find_changed(void)
{
    window_area_changed(&browser.window, find_area());
    page_changed();
}

/* The room for the page is larger or smaller than before. */
static void open_find(bool is_open)
{
    browser.find.is_open = browser.find.is_active = is_open;
    browser.find.pressed = -1;
    browser.bar.visible = page_area().height;
    scroll_to(browser.scroll_x, browser.bar.position);
    window_changed(&browser.window);
}

/* Scroll so that something is in the middle, unless it can be seen already. */
static void show_area(struct area area)
{
    struct area page = page_area();
    int x = browser.scroll_x, y = browser.bar.position;
    if (area.y < y || area.y + area.height > y + page.height)
        y = area.y - (page.height - area.height) / 2;
    if (area.x < x || area.x + area.width + 20 > x + page.width)
        x = area.x < page.width - 100 ? 0 : area.x - page.width / 2;
    scroll_by_user(x, y);
}

static void show_match(struct content *content, int index)
{
    content->current = index;
    find_changed();
    if (index >= 0)
        show_area(content_area(content, content->matches[index].start));
}

/* Look for what is in the field now, from the place on where the user is. */
static void find_again(void)
{
    struct content *content = need_content();
    if (!content)
        return;
    int before = content->current;
    size_t start = before >= 0 ? content->matches[before].start
                               : content_position(content, browser.scroll_x,
                                                  browser.bar.position);
    if (!with_memory(find_matches, NULL)) {
        content->match_count = 0;
        content->current = -1;
        set_status("There is not enough memory to look for that.");
    }
    int index = content->match_count > 0 ? 0 : -1;
    for (int i = 0; i < content->match_count; i++) {
        if (content->matches[i].start >= start) {
            index = i;
            break;
        }
    }
    show_match(content, index);
}

static void find_step(int step)
{
    struct content *content = need_content();
    if (!content)
        return;
    if (content->match_count == 0 || content->current < 0) {
        find_again();
        return;
    }
    show_match(content, (content->current + step + content->match_count) % content->match_count);
}

static void start_find(struct window *window)
{
    (void)window;
    struct content *content = need_content();
    struct range range = browser.selection.range;
    browser.address_active = false;
    if (!browser.find.is_open)
        open_find(true);
    browser.find.is_active = true;
    browser.find.field.selected = true;
    /* If some words are selected, those are probably meant. */
    if (content && has_selection() && range.end - range.start < 100) {
        char text[100];
        size_t length = range.end - range.start;
        for (size_t i = 0; i < length; i++) {
            char c = content->text[range.start + i];
            text[i] = is_blank(c) ? ' ' : c;
        }
        text[length] = '\0';
        field_set(&browser.find.field, text);
    }
    find_again();
    show_tools();
}

static void close_find(void)
{
    open_find(false);
    if (browser.page && browser.page->content) {
        browser.page->content->match_count = 0;
        browser.page->content->current = -1;
    }
    browser.needs_look = true;
}

static void draw_find(void)
{
    static const char *const names[] = { "Previous", "Next", "Close" };
    struct area area = find_area(), before = drawn_area();
    const struct content *content = browser.page ? browser.page->content : NULL;
    bool is_empty = browser.find.field.length == 0;
    int count = content && !is_empty ? content->match_count : 0;
    fill(area.x, area.y, area.width, area.height, COLOUR_FACE);
    draw_text(&font_regular, 8, area.y + 8, "Find:", 5, COLOUR_TEXT);
    field_draw(&browser.find.field, find_field_area(), browser.find.is_active);
    for (int i = 0; i < FIND_BUTTONS; i++)
        button_draw(find_button_area(i), names[i], false, browser.find.pressed == i,
                    i == FIND_CLOSE || count > 0);
    char text[48] = "";
    if (count > 0 && content->current >= 0)
        snprintf(text, sizeof(text), "%d of %d", content->current + 1, count);
    else if (!is_empty)
        snprintf(text, sizeof(text), "Not found");
    struct area next = find_button_area(FIND_NEXT), close = find_button_area(FIND_CLOSE);
    int x = next.x + next.width + 8;
    draw_only((struct area){ x, area.y, close.x - x - 4, area.height });
    draw_text(&font_regular, x, area.y + 8, text, strlen(text), COLOUR_TEXT);
    set_drawn_area(before);
}

static int find_button_at(int x, int y)
{
    for (int i = 0; i < FIND_BUTTONS; i++) {
        if (area_contains(find_button_area(i), x, y))
            return i;
    }
    return -1;
}

static void use_find_button(int button)
{
    if (button == FIND_CLOSE)
        close_find();
    else
        find_step(button == FIND_NEXT ? 1 : -1);
}

/* Returns whether it was for this part of the window. */
static bool find_pointer(const struct pointer *pointer)
{
    if (!browser.find.is_open ||
        (browser.find.pressed < 0 && !area_contains(find_area(), pointer->x, pointer->y)))
        return false;
    int button = find_button_at(pointer->x, pointer->y);
    bool is_left = pointer->button == BUTTON_LEFT;
    if (pointer->action == POINTER_PRESSED && is_left) {
        browser.find.pressed = button;
        if (area_contains(find_field_area(), pointer->x, pointer->y)) {
            browser.find.is_active = true;
            browser.address_active = false;
            field_pointer(&browser.find.field, find_field_area(), pointer);
            show_tools();
        }
        find_changed();
    } else if (pointer->action == POINTER_RELEASED && is_left && browser.find.pressed >= 0) {
        int pressed = browser.find.pressed;
        browser.find.pressed = -1;
        find_changed();
        if (pressed == button)
            use_find_button(button);
    }
    set_text(browser.hovered, sizeof(browser.hovered), "");
    return true;
}

/* --- The size of everything ------------------------------------------------------------------ */

static const int zooms[] = { 50, 67, 80, 90, 100, 110, 125, 150, 175, 200, 250, 300 };

#define ZOOMS ((int)(sizeof(zooms) / sizeof(zooms[0])))

static void set_zoom(int zoom)
{
    char text[64];
    snprintf(text, sizeof(text), "Everything on the page is shown in %d %% of its size.", zoom);
    set_status(text);
    if (zoom == browser.zoom)
        return;
    save_scroll();
    browser.zoom = zoom;
    need_layout();
}

static void zoom_in(struct window *window)
{
    (void)window;
    int i = 0;
    while (i < ZOOMS - 1 && zooms[i] <= browser.zoom)
        i++;
    set_zoom(zooms[i]);
}

static void zoom_out(struct window *window)
{
    (void)window;
    int i = ZOOMS - 1;
    while (i > 0 && zooms[i] >= browser.zoom)
        i--;
    set_zoom(zooms[i]);
}

static void zoom_normal(struct window *window)
{
    (void)window;
    set_zoom(100);
}

/* The user has changed a control. */
static void tell_change(struct node *control)
{
    event_simple("input", control, EVENT_GOES_UP);
    event_simple("change", control, EVENT_GOES_UP);
}

/* --- The list of a select --------------------------------------------------------------- */

static void open_list(struct node *select)
{
    browser.list.select = select;
    browser.list.count = -1;
    place_list();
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
    struct node *select = browser.list.select;
    bool is_other = select->control->chosen != option;
    select->control->chosen = option;
    select->control->is_changed = true;
    close_list();
    if (is_other)
        tell_change(select);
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
    browser.toolbar.tools = current_tools();
    toolbar_draw(&browser.toolbar, window);
    field_draw(&browser.address, address_area(), browser.address_active);

    struct area area = page_area(), before = drawn_area();
    draw_sunken(area.x - 1, area.y - 1, area.width + 2, area.height + 2);
    scrollbar_draw(&browser.bar, bar_area());
    if (browser.page && browser.page->box) {
        int x = area.x - browser.scroll_x, y = area.y - browser.bar.position;
        draw_only(area);
        draw_moved(x, y);
        page_draw(browser.page, browser.address_active || browser.find.is_active ? NULL
                                                                                 : browser.focus);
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

    if (browser.find.is_open)
        draw_find();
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

struct naming {
    struct arena *arena;
    const struct node *node;
    const char *name;
};

static void find_name(void *context)
{
    struct naming *naming = context;
    naming->name = node_text(naming->arena, naming->node);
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

/* Remember where a script wants to go. Only the last one counts. */
static void make_wish(int wish, const char *address)
{
    free(browser.wish.form);
    browser.wish.form = NULL;
    browser.wish.type = (unsigned)wish;
    snprintf(browser.wish.address, sizeof(browser.wish.address), "%s", address);
    application.frame = move_things;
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
    if (scripts_are_running()) {
        make_wish(GO_SEND, address);
        browser.wish.form = sending.submission.form;
        browser.wish.form_length = sending.submission.form_length;
        return;
    }
    load(address, sending.submission.form, sending.submission.form_length, browser.page->address,
         ARRIVAL_NEW, 0);
}

/* The same if no script has anything against it. */
static void submit(struct node *form, struct node *button)
{
    if (form && event_simple("submit", form, EVENT_GOES_UP | EVENT_CAN_BE_PREVENTED))
        send_form(form, button);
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
            submit(form, node);
            return;
        }
    }
    submit(form, NULL);
}

/* To find out whether the user has changed the text in a control. */
static uint32_t text_hash(const struct node *node)
{
    const struct control *control = node->control;
    const char *text = control->field ? control->field->text : control->text;
    size_t length = control->field ? (size_t)control->field->length : (size_t)control->length;
    uint32_t hash = 2166136261u;
    for (size_t i = 0; text && i < length; i++)
        hash = (hash ^ (uint8_t)text[i]) * 16777619u;
    return hash;
}

/* Tell it if the text is another one than when the user has gone there. */
static void tell_text_change(struct node *node)
{
    uint32_t hash = text_hash(node);
    if (hash == browser.text_before)
        return;
    browser.text_before = hash;
    event_simple("change", node, EVENT_GOES_UP);
}

static void set_focus(struct node *node)
{
    struct node *before = browser.focus;
    if (node != before || browser.address_active || browser.find.is_active)
        window_changed(&browser.window);
    browser.focus = node;
    browser.address_active = browser.find.is_active = false;
    if (node == before)
        return;
    if (before) {
        tell_text_change(before);
        event_simple("blur", before, 0);
        event_simple("focusout", before, EVENT_GOES_UP);
    }
    if (node && browser.focus == node) { /* and no script has changed that */
        browser.text_before = text_hash(node);
        event_simple("focus", node, 0);
        event_simple("focusin", node, EVENT_GOES_UP);
    }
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
    if (!node->box && control_takes_text(node))
        return;
    static const struct box none;
    const struct box *box = node->box ? node->box : &none;
    struct area page = page_area();
    struct area area = { page.x - browser.scroll_x + box->x,
                         page.y - browser.bar.position + box->y, box->width, box->height };
    if (!control_click(browser.page, node, area, pointer))
        return;
    if (control_takes_text(node))
        page_changed();
    else
        need_layout(); /* the style of something can depend on it */
}

static void toggle_details(struct node *details)
{
    bool is_open = node_attribute(details, "open");
    node_set_attribute(browser.page, details, "open", is_open ? NULL : "");
    need_layout();
    event_simple("toggle", details, 0);
}

/* The element that something is in. Scripts are only told about these. */
static struct node *element_of(struct node *node)
{
    while (node && !node->name)
        node = node->parent;
    return node ? node : browser.page ? browser.page->body : NULL;
}

/* Tell scripts about the mouse. Returns false if they do not want what usually follows. */
static bool tell_pointer(const char *type, struct node *node, const struct pointer *pointer)
{
    struct area area = page_area();
    return event_pointer(type, element_of(node), EVENT_GOES_UP | EVENT_CAN_BE_PREVENTED, pointer,
                         pointer->x - area.x + browser.scroll_x,
                         pointer->y - area.y + browser.bar.position, NULL);
}

static void click(struct node *node, const struct pointer *pointer);

/* What a click does if no script prevents that. */
static void use(struct node *node, const struct pointer *pointer)
{
    const char *href = link_above(node);
    struct node *control = control_above(node), *label = node_above(node, TAG_LABEL);
    struct node *summary = node_above(node, TAG_SUMMARY);
    if (control && control->control->type == CONTROL_BUTTON) {
        struct node *form = control_form(browser.page, control);
        if (sends_form(control)) {
            submit(form, control);
        } else if (has_type(control, "reset") && form &&
                   event_simple("reset", form, EVENT_GOES_UP | EVENT_CAN_BE_PREVENTED)) {
            controls_reset(browser.page, form);
            page_changed();
        }
    } else if (control) {
        return; /* this has been done when the button went down, or before the scripts were told */
    } else if (href) {
        follow(href);
    } else if (label && control_of_label(browser.page, label)) {
        struct node *target = control_of_label(browser.page, label);
        if (control_takes_text(target))
            set_focus(target);
        else if (target->control->type == CONTROL_SELECT)
            use_control(target, pointer);
        click(target, pointer);
    } else if (summary && summary->parent && summary->parent->tag == TAG_DETAILS) {
        toggle_details(summary->parent);
    }
}

/* The one of several radio buttons that is chosen now, or NULL. */
static struct node *chosen_radio(struct node *radio)
{
    const char *name = node_attribute(radio, "name");
    struct node *form = control_form(browser.page, radio), *top = browser.page->root;
    for (struct node *node = top; node && name; node = node_next(node, top)) {
        const char *other = node->control && node->control->type == CONTROL_RADIO &&
                                    node->control->is_checked
                                ? node_attribute(node, "name") : NULL;
        if (other && strcmp(other, name) == 0 && control_form(browser.page, node) == form)
            return node;
    }
    return radio->control->is_checked ? radio : NULL;
}

/* A button of the mouse has been pressed and released at the same thing. */
static void click(struct node *node, const struct pointer *pointer)
{
    struct node *control = control_above(node);
    if (control && control->control->is_disabled)
        return;
    bool is_radio = control && control->control->type == CONTROL_RADIO;
    bool has_mark = is_radio || (control && control->control->type == CONTROL_CHECK_BOX);
    bool was_checked = has_mark && control->control->is_checked;
    struct node *chosen = is_radio ? chosen_radio(control) : NULL;
    if (has_mark) /* the scripts already see it, but can undo it */
        use_control(control, pointer);
    if (!tell_pointer("click", node, pointer)) {
        if (has_mark) {
            control->control->is_checked = was_checked;
            if (chosen)
                control_choose(browser.page, chosen);
            page_changed();
        }
        return;
    }
    if (has_mark && control->control->is_checked != was_checked)
        tell_change(control);
    use(node, pointer);
}

/* Whether a click on it does something. */
static bool is_clickable(struct node *node)
{
    return link_above(node) || control_above(node) || node_above(node, TAG_LABEL) ||
           node_above(node, TAG_SUMMARY);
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

/* --- Selecting text ---------------------------------------------------------------------- */

/* The position in the text that is under the pointer, or closest to it. */
static size_t text_position(const struct content *content, int x, int y)
{
    struct area area = page_area();
    return content_position(content, x - area.x + browser.scroll_x,
                            y - area.y + browser.bar.position);
}

/* Select everything from where the button has been pressed to where the pointer is now. */
static void drag(void)
{
    struct content *content = need_content();
    if (!content)
        return;
    size_t anchor = browser.selection.anchor;
    size_t at = text_position(content, browser.selection.pointer_x, browser.selection.pointer_y);
    struct range range = { at < anchor ? at : anchor, at < anchor ? anchor : at };
    if (range.start != browser.selection.range.start || range.end != browser.selection.range.end)
        select_range(content, range);
}

/* Called many times a second while text is being selected. */
static void drag_further(void)
{
    if (uptime() < browser.selection.scroll_time)
        return;
    browser.selection.scroll_time = uptime() + DRAG_INTERVAL;
    struct area area = page_area();
    int y = browser.selection.pointer_y, distance = 0;
    if (y < area.y)
        distance = y - area.y;
    else if (y >= area.y + area.height)
        distance = y - (area.y + area.height) + 1;
    if (distance == 0)
        return;
    int before = browser.bar.position;
    scroll_by_user(browser.scroll_x, before + distance);
    if (browser.bar.position != before)
        drag();
}

static void picture_moved(struct area area)
{
    struct area page = page_area();
    area.x += page.x - browser.scroll_x;
    area.y += page.y - browser.bar.position;
    window_area_changed(&browser.window, area_intersect(area, page));
}

/* --- Scripts ------------------------------------------------------------------------------- */

static void tell_news(void)
{
    int news = browser.news;
    browser.news = 0;
    if (news & NEWS_MOVED)
        event_simple("popstate", NULL, 0);
    if (news & NEWS_HASH)
        event_simple("hashchange", NULL, 0);
    if (news & NEWS_RESIZED)
        event_simple("resize", NULL, 0);
    if (news & NEWS_SCROLLED)
        event_simple("scroll", NULL, EVENT_FOR_DOCUMENT | EVENT_GOES_UP);
    for (struct sheet *sheet = news & NEWS_SHEETS ? browser.page->sheets : NULL; sheet;
         sheet = sheet->next) {
        if (!sheet->is_new)
            continue;
        sheet->is_new = false;
        event_simple("load", (struct node *)sheet->node, 0);
    }
    for (int i = 0; news & NEWS_PICTURES && i < PICTURE_LISTS; i++) {
        for (struct picture *picture = browser.page->pictures[i]; picture;
             picture = picture->next) {
            if (picture->is_known ||
                (picture->state != PICTURE_READY && picture->state != PICTURE_FAILED))
                continue;
            picture->is_known = true;
            picture->is_wanted = false;
            event_picture(picture);
        }
    }
}

/* Go where a script wants to be. */
static void fulfil_wish(void)
{
    enum arrival arrival = browser.wish.replaces ? ARRIVAL_REPLACE : ARRIVAL_NEW;
    int type = browser.wish.type;
    char *form = browser.wish.form;
    browser.wish.type = GO_NOWHERE;
    browser.wish.form = NULL;
    if (type == GO_NOWHERE || !browser.page)
        return;
    if (!browser.was_used && ++browser.move_count > MAX_MOVES) {
        free(form);
        set_status("The page always wants to go somewhere else, so this has been stopped.");
        return;
    }
    if (!browser.is_complete && !browser.was_used)
        arrival = ARRIVAL_REPLACE; /* or else the user could not go back from there */
    if (type == GO_BY)
        go_to_visit(browser.current + browser.wish.steps);
    else if (type == GO_SEND)
        load(browser.wish.address, form, browser.wish.form_length, browser.page->address, arrival,
             0);
    else if (url_has_scheme(browser.wish.address, "file") &&
             !url_has_scheme(browser.page->address, "file"))
        set_status("Pages from the web cannot open files of this computer.");
    else
        navigate(browser.wish.address, browser.page->address, arrival);
}

/* Returns whether there is something left to do. */
static bool run_scripts(void)
{
    fulfil_wish();
    if (!browser.page)
        return false;
    bool is_busy = scripts_step();
    if (browser.news)
        tell_news();
    if (browser.held.code && uptime() >= browser.held_until)
        release_key();
    load_rest();
    bool is_all = browser.state == IDLE && !scripts_are_missing() && !browser.needs_layout &&
                  !browser.layout_time && !browser.needs_look;
    if (is_all && !browser.is_complete) {
        browser.is_complete = true;
        scripts_all_loaded();
        is_busy = true;
    }
    return is_busy || !browser.is_complete || browser.news || browser.held.code ||
           browser.wish.type != GO_NOWHERE;
}

/* Called many times a second while there are pictures that move, scripts that wait for something, or
 * text is being selected. */
static void move_things(void)
{
    bool is_busy = run_scripts();
    if (browser.selection.is_dragging)
        drag_further();
    bool has_some = browser.page && browser.page->box && !browser.needs_layout &&
                    pictures_move(browser.page, uptime(), picture_moved);
    /* If none can be seen now, start_pictures() finds out when that changes. */
    if (!has_some && !browser.selection.is_dragging && !browser.needs_layout && !is_busy)
        application.frame = NULL;
}

/* --- What scripts can do with the window --- */

void browser_wake_scripts(void)
{
    application.frame = move_things;
}

void browser_changed(void)
{
    need_layout();
}

void browser_redraw(void)
{
    page_changed();
}

void browser_layout(void)
{
    update_layout();
}

void browser_title_changed(void)
{
    show_title();
}

void browser_forget(const struct node *top)
{
    struct node **const places[] = { &browser.focus, &browser.pressed, &browser.over,
                                     &browser.list.select };
    for (size_t i = 0; i < sizeof(places) / sizeof(places[0]); i++) {
        const struct node *node = *places[i];
        while (node && node != top)
            node = node->parent;
        if (node)
            *places[i] = NULL;
    }
}

void browser_position(int *x, int *y)
{
    *x = browser.scroll_x;
    *y = browser.bar.position;
}

void browser_scroll(int x, int y)
{
    update_layout();
    browser.wanted_scroll = -1;
    browser.wanted_name = NULL;
    scroll_to(x, y);
    place_list();
}

void browser_go(const char *address, bool replaces)
{
    if (is_within_page(address)) {
        go_within_page(address, replaces ? ARRIVAL_REPLACE : ARRIVAL_NEW);
        return;
    }
    make_wish(GO_TO, address);
    browser.wish.replaces = replaces;
}

void browser_go_by(int steps)
{
    make_wish(GO_BY, "");
    browser.wish.steps = steps;
}

int browser_history_length(void)
{
    return browser.visit_count;
}

int browser_entry(void)
{
    return browser.visits[browser.current].number;
}

void browser_set_address(const char *address, bool replaces)
{
    struct visit visit = { .address = copy_data(address, strlen(address)),
                           .scroll = browser.bar.position };
    arrive(visit, replaces ? ARRIVAL_REPLACE : ARRIVAL_NEW, browser.current);
    change_address(address);
}

struct node *browser_focus(void)
{
    return browser.focus;
}

void browser_set_focus(struct node *node)
{
    bool was_elsewhere = browser.address_active || browser.find.is_active;
    bool was_address = browser.address_active;
    set_focus(node);
    if (was_elsewhere) { /* the user is typing there */
        browser.address_active = was_address;
        browser.find.is_active = !was_address;
    }
}

void browser_click(struct node *node)
{
    struct pointer pointer = { .action = POINTER_RELEASED, .button = BUTTON_LEFT };
    update_layout();
    if (node->box) {
        pointer.x = page_area().x - browser.scroll_x + node->box->x + node->box->width / 2;
        pointer.y = page_area().y - browser.bar.position + node->box->y + node->box->height / 2;
    }
    click(node, &pointer);
}

void browser_send(struct node *form, struct node *button)
{
    send_form(form, button);
}

static void take_answer(struct window *window, const char *input)
{
    (void)window;
    browser.is_yes = true;
    snprintf(browser.answer, sizeof(browser.answer), "%s", input);
}

bool browser_ask(enum question question, const char *message, const char *input,
                 char answer[NAME_MAX + 1])
{
    static const char title[] = "The Page Says";
    update_layout(); /* as long as we wait, there will be none */
    browser.is_yes = question == QUESTION_ALERT;
    browser.is_asking = true;
    if (question == QUESTION_ALERT)
        dialog_tell(&browser.window, title, message);
    else
        dialog_ask(&browser.window, title, message, question == QUESTION_PROMPT ? input : NULL,
                   "OK", take_answer);
    gui_wait_for_dialog(&browser.window);
    browser.is_asking = false;
    if (question == QUESTION_PROMPT)
        strcpy(answer, browser.answer);
    return browser.is_yes;
}

void browser_tell(const char *text)
{
    set_status(text);
}

void browser_want_pictures(void)
{
    browser.needs_look = true;
    add_news(NEWS_PICTURES);
}

/* --- Dragging ------------------------------------------------------------------------------ */

static void start_dragging(void)
{
    struct content *content = need_content();
    browser.selection.is_held = false;
    browser.pressed = NULL; /* so this is no click */
    if (!content)
        return;
    browser.selection.is_dragging = true;
    browser.selection.anchor = content_position(content, browser.selection.x, browser.selection.y);
    browser.selection.scroll_time = 0;
    application.frame = move_things;
}

static void hold(const struct pointer *pointer)
{
    struct area area = page_area();
    browser.selection.is_held = true;
    browser.selection.x = pointer->x - area.x + browser.scroll_x;
    browser.selection.y = pointer->y - area.y + browser.bar.position;
}

/* Returns whether the mouse is used to select something. */
static bool drag_pointer(const struct pointer *pointer)
{
    browser.selection.pointer_x = pointer->x;
    browser.selection.pointer_y = pointer->y;
    if (browser.selection.is_held && pointer->action == POINTER_MOVED) {
        struct area area = page_area();
        int x = pointer->x - area.x + browser.scroll_x - browser.selection.x;
        int y = pointer->y - area.y + browser.bar.position - browser.selection.y;
        if (x * x + y * y >= DRAG_DISTANCE * DRAG_DISTANCE)
            start_dragging();
    }
    if (pointer->action == POINTER_RELEASED && pointer->button == BUTTON_LEFT) {
        bool was_dragging = browser.selection.is_dragging;
        stop_dragging();
        return was_dragging;
    }
    if (browser.selection.is_dragging && pointer->action == POINTER_MOVED)
        drag();
    return browser.selection.is_dragging && pointer->action != POINTER_WHEEL;
}

static void select_word(int x, int y)
{
    struct content *content = need_content();
    if (content)
        select_range(content, content_word(content, text_position(content, x, y)));
}

static void select_all(struct window *window)
{
    (void)window;
    struct content *content = need_content();
    if (content)
        select_range(content, (struct range){ 0, content->length });
}

static void copy_text(struct window *window, const char *text, size_t length)
{
    int error = clipboard_set(CLIPBOARD_TEXT, text, length);
    if (error)
        dialog_error(window, error_text(error));
}

static void copy_selection(struct window *window)
{
    const struct content *content = need_content();
    struct range range = browser.selection.range;
    if (content && has_selection() && range.end <= content->length)
        copy_text(window, content->text + range.start, range.end - range.start);
}

/* --- Menus ------------------------------------------------------------------------------------- */

/* Get the address of the link that the menu is for. Returns false if there is none. */
static bool menu_link(char address[URL_SIZE])
{
    const char *href = link_above(node_at(browser.pointer_x, browser.pointer_y));
    return href && url_resolve(href[0] == '#' ? browser.page->address : browser.page->base, href,
                               address);
}

static void copy_link(struct window *window)
{
    char address[URL_SIZE];
    if (menu_link(address))
        copy_text(window, address, strlen(address));
}

static void copy_address(struct window *window)
{
    if (browser.page)
        copy_text(window, browser.page->address, strlen(browser.page->address));
}

static void open_link(struct window *window)
{
    char address[URL_SIZE];
    if (menu_link(address) && is_allowed(browser.page, address))
        launch(window, (char *const[]){ "browser", address, NULL });
}

static void add_link(struct window *window)
{
    (void)window;
    char address[URL_SIZE];
    struct node *link = node_above(node_at(browser.pointer_x, browser.pointer_y), TAG_A);
    if (!link || !menu_link(address))
        return;
    struct arena arena = { 0 };
    struct naming naming = { &arena, link, NULL };
    bool has_name = with_memory(find_name, &naming) && naming.name && naming.name[0];
    bookmark_done("The link has been added to the bookmarks.",
                  bookmarks_add(address, has_name ? naming.name : address));
    arena_clear(&arena);
}

static void remove_link(struct window *window)
{
    (void)window;
    char address[URL_SIZE];
    if (menu_link(address))
        remove_bookmark(address);
}

static void delete_cookies(struct window *window, const char *input)
{
    (void)window, (void)input;
    cookies_clear();
    set_status("All cookies have been deleted.");
}

static void ask_for_cookies(struct window *window)
{
    char text[160];
    int count = cookies_count();
    snprintf(text, sizeof(text), "Delete %d cookie%s? You will not be logged in any more on any "
             "page.", count, count == 1 ? "" : "s");
    dialog_ask(window, PROGRAM, text, NULL, "Delete", delete_cookies);
}

static void switch_scripts(struct window *window)
{
    scripts_switch(!scripts_are_on());
    if (can_reload(window))
        reload(window);
    set_status(scripts_are_on() ? "Pages can use JavaScript again."
                                : "Pages cannot use JavaScript any more in this window.");
}

static void open_menu(int x, int y)
{
    char address[URL_SIZE];
    browser.pointer_x = x;
    browser.pointer_y = y;
    if (link_above(node_at(x, y))) {
        bool is_valid = menu_link(address), is_there = is_valid && bookmarks_have(address);
        const struct menu_item items[] = {
            { "Open in New Window", ICON_BROWSER, open_link, !is_valid, false },
            { "Copy Link Address", ICON_COPY, copy_link, !is_valid, false },
            { is_there ? "Remove Bookmark" : "Bookmark This Link",
              is_there ? ICON_DELETE : ICON_BOOKMARK, is_there ? remove_link : add_link, !is_valid,
              false },
            { "Copy Selected Text", ICON_COPY, copy_selection, !has_selection(), true },
        };
        window_menu(&browser.window, x, y, items, sizeof(items) / sizeof(items[0]));
        return;
    }
    const struct menu_item items[] = {
        { "Back", ICON_BACK, go_back, !can_go_back(NULL), false },
        { "Forward", ICON_FORWARD, go_forward, !can_go_forward(NULL), false },
        { "Reload", ICON_RESTART, reload, !can_reload(NULL), false },
        { "Copy", ICON_COPY, copy_selection, !has_selection(), true },
        { "Select All", ICON_COUNT, select_all, !browser.page, false },
        { "Find...", ICON_FIND, start_find, !browser.page, false },
        { "Larger", ICON_COUNT, zoom_in, browser.zoom == zooms[ZOOMS - 1], true },
        { "Smaller", ICON_COUNT, zoom_out, browser.zoom == zooms[0], false },
        { "Normal Size", ICON_COUNT, zoom_normal, browser.zoom == 100, false },
        { browser.is_bookmarked ? "Remove Bookmark" : "Bookmark This Page",
          browser.is_bookmarked ? ICON_DELETE : ICON_BOOKMARK, change_bookmark, !browser.page,
          true },
        { "Copy Page Address", ICON_COPY, copy_address, !browser.page, false },
        { scripts_are_on() ? "Turn JavaScript Off" : "Turn JavaScript On", ICON_COUNT,
          switch_scripts, false, true },
        { "Delete Cookies...", ICON_COUNT, ask_for_cookies, cookies_count() == 0, false },
    };
    _Static_assert(sizeof(items) / sizeof(items[0]) <= MAX_MENU_ITEMS, "the size of the menu");
    window_menu(&browser.window, x, y, items, sizeof(items) / sizeof(items[0]));
}

/* --- Input --------------------------------------------------------------------------------- */

/* Copy or insert something in a field. Returns whether the key was for that. */
static bool edit_key(const struct key *key)
{
    struct node *focus = browser.address_active || browser.find.is_active ? NULL : browser.focus;
    struct text_field *field = browser.address_active ? &browser.address
                             : browser.find.is_active ? &browser.find.field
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
    browser.find.is_active = false;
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

static void find_key(const struct key *key)
{
    switch (key->code) {
    case KEY_ENTER:
    case KEY_DOWN:
        find_step(1);
        return;
    case KEY_UP:
        find_step(-1);
        return;
    case KEY_PAGE_UP:
    case KEY_PAGE_DOWN:
        scroll_key(key);
        return;
    case KEY_ESCAPE:
        close_find();
        return;
    }
    char before[NAME_MAX + 1];
    strcpy(before, browser.find.field.text);
    if (!edit_key(key))
        field_key(&browser.find.field, key);
    if (strcmp(before, browser.find.field.text) != 0)
        find_again();
    find_changed();
}

/* Nobody tells us when a key is released, so that is supposed to be soon after it was pressed. */
static void release_key(void)
{
    struct key key = browser.held;
    browser.held.code = 0;
    if (browser.page)
        event_key("keyup", browser.focus ? browser.focus : browser.page->body, &key);
}

/* Tell the scripts about a key. Returns false if they do not want what usually follows. */
static bool tell_key(const struct key *key)
{
    struct node *node = browser.focus ? browser.focus : browser.page->body;
    if (browser.held.code && browser.held.code != key->code)
        release_key();
    browser.held = (struct key){ .code = key->code, .shift = key->shift, .ctrl = key->ctrl };
    browser.held_until = uptime() + KEY_TIME;
    browser.was_used = true;
    browser.move_count = 0;
    application.frame = move_things;
    bool goes_on = event_key("keydown", node, key);
    bool is_character = key->code == KEY_ENTER || (key->code >= ' ' && key->code < 0x7F);
    if (goes_on && is_character)
        goes_on = event_key("keypress", browser.focus ? browser.focus : browser.page->body, key);
    update_layout();
    return goes_on;
}

/* A key for the control that has the focus. */
static void focus_key(const struct key *key)
{
    struct node *focus = browser.focus;
    uint32_t before = text_hash(focus);
    if (key->code == KEY_ENTER && focus->control->field) {
        tell_text_change(focus);
        if (browser.focus == focus)
            send_from(focus);
        return;
    }
    if (edit_key(key) || control_key(focus, key))
        page_changed();
    if (text_hash(focus) != before)
        event_simple("input", focus, EVENT_GOES_UP);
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
    update_layout();
    if (key->code == CTRL('F')) {
        start_find(window);
        return;
    }
    if (key->code == CTRL('D')) {
        change_bookmark(window);
        return;
    }
    if (key->code == CTRL('B')) {
        open_bookmarks(window);
        return;
    }
    if (browser.address_active) {
        address_key(key);
        return;
    }
    if (browser.find.is_active) {
        find_key(key);
        return;
    }
    if (browser.page && browser.page->runs_scripts && !tell_key(key))
        return;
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
        else if (browser.find.is_open)
            close_find();
        select_nothing();
        set_focus(NULL);
        return;
    }
    if (browser.focus) {
        focus_key(key);
        return;
    }
    switch (key->code) {
    case KEY_BACKSPACE: go_back(window); break;
    case CTRL('A'):     select_all(window); break;
    case CTRL('C'):     copy_selection(window); break;
    case '+':           zoom_in(window); break; /* these are the same with Ctrl */
    case '-':           zoom_out(window); break;
    case '0':           zoom_normal(window); break;
    default:            scroll_key(key);
    }
}

/* Returns whether it was for the scroll bar. */
static bool scroll_pointer(const struct pointer *pointer)
{
    if (pointer->action == POINTER_WHEEL) {
        struct node *node = node_at(pointer->x, pointer->y);
        if (node && !tell_pointer("wheel", node, pointer))
            return true;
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

static bool is_inside(const struct node *node, const struct node *top)
{
    while (node && node != top)
        node = node->parent;
    return node;
}

/* The pointer has gone from one element to another one. Each can also be NULL. */
static void tell_change_of_place(struct node *from, struct node *to, const struct pointer *pointer)
{
    struct area area = page_area();
    int x = pointer->x - area.x + browser.scroll_x, y = pointer->y - area.y + browser.bar.position;
    if (from) {
        event_pointer("pointerout", from, EVENT_GOES_UP, pointer, x, y, to);
        event_pointer("mouseout", from, EVENT_GOES_UP, pointer, x, y, to);
        for (struct node *node = from; node && !is_inside(to, node); node = node->parent)
            event_pointer("mouseleave", node, 0, pointer, x, y, to);
    }
    if (to) {
        event_pointer("pointerover", to, EVENT_GOES_UP, pointer, x, y, from);
        event_pointer("mouseover", to, EVENT_GOES_UP, pointer, x, y, from);
        for (struct node *node = to; node && !is_inside(from, node); node = node->parent)
            event_pointer("mouseenter", node, 0, pointer, x, y, from);
    }
}

static void follow_mouse(const struct pointer *pointer)
{
    struct node *node = pointer->action == POINTER_LEFT ? NULL : node_at(pointer->x, pointer->y);
    bool is_on_page = node || (browser.page && !browser.needs_layout &&
                               pointer->action != POINTER_LEFT &&
                               area_contains(page_area(), pointer->x, pointer->y));
    struct node *before = browser.over;
    if (!events_follow_mouse())
        return;
    node = is_on_page ? element_of(node) : NULL;
    browser.over = node;
    if (node != before)
        tell_change_of_place(before, node, pointer);
    if (node && pointer->action == POINTER_MOVED) {
        tell_pointer("pointermove", node, pointer);
        tell_pointer("mousemove", node, pointer);
    }
}

/* A button went down on the page. */
static void press(struct node *node, const struct pointer *pointer)
{
    bool is_left = pointer->button == BUTTON_LEFT;
    struct node *control = control_above(node);
    browser.pressed = is_left ? node : NULL;
    browser.was_used = true;
    browser.move_count = 0;
    int close_count = browser.close_count;
    bool goes_on = tell_pointer("pointerdown", node, pointer);
    goes_on &= tell_pointer("mousedown", node, pointer);
    update_layout();
    if (browser.close_count != close_count) /* there was not enough memory for the layout */
        return;
    if (pointer->button == BUTTON_RIGHT && tell_pointer("contextmenu", node, pointer)) {
        update_layout();
        open_menu(pointer->x, pointer->y);
    }
    if (!is_left || !goes_on)
        return;
    bool is_select = control && control->control->type == CONTROL_SELECT;
    if (control && (is_select || control_takes_text(control))) {
        if (is_select)
            browser.pressed = NULL;
        use_control(control, pointer);
        return;
    }
    set_focus(NULL);
    select_nothing();
    if (pointer->twice && !is_clickable(node))
        select_word(pointer->x, pointer->y);
    else
        hold(pointer);
}

static void release(struct node *node, const struct pointer *pointer)
{
    struct node *pressed = browser.pressed;
    int close_count = browser.close_count;
    browser.pressed = NULL;
    if (node && !browser.is_asking) {
        tell_pointer("pointerup", node, pointer);
        tell_pointer("mouseup", node, pointer);
    }
    if (!pressed || pressed != node || pointer->button != BUTTON_LEFT)
        return;
    click(node, pointer);
    if (pointer->twice && browser.close_count == close_count)
        tell_pointer("dblclick", node, pointer);
}

static void handle_pointer(struct window *window, const struct pointer *pointer)
{
    update_layout();
    if (browser.is_asking) { /* the button goes up, but must not do anything while a script waits */
        browser.toolbar.used = -1;
        browser.pressed = NULL;
    }
    if (browser.list.select && !browser.bar.dragging) {
        list_pointer(pointer);
        return;
    }
    if (drag_pointer(pointer))
        return;
    if (!browser.bar.dragging &&
        toolbar_pointer(&browser.toolbar, window, pointer, status_area())) {
        set_text(browser.hovered, sizeof(browser.hovered), "");
        return;
    }
    if (pointer->action == POINTER_LEFT) {
        follow_mouse(pointer);
        set_text(browser.hovered, sizeof(browser.hovered), "");
        return;
    }
    if (scroll_pointer(pointer) || find_pointer(pointer))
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
        follow_mouse(pointer);
        return;
    }
    struct node *node = node_at(pointer->x, pointer->y);
    if (pointer->action == POINTER_RELEASED)
        release(node, pointer);
    else if (area_contains(page_area(), pointer->x, pointer->y))
        press(node, pointer);
}

/* --- The window ------------------------------------------------------------------------------ */

static void resized(struct window *window, int width, int height)
{
    (void)window;
    bool is_same_page = width == browser.width && height == browser.height;
    browser.width = width;
    browser.height = height;
    if (!is_same_page) {
        need_layout();
        add_news(NEWS_RESIZED);
    }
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
    .min_width = 480, /* so that there is room for what is found */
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
        navigate(address, NULL, ARRIVAL_NEW);
}

static const char *argument;

static void run(void)
{
    application.update = update;
    application.frame_interval = MOVE_INTERVAL;
    application.ready = read_files;
    browser.current = browser.wanted_scroll = -1;
    browser.width = 760;
    browser.height = 560;
    browser.zoom = 100;
    browser.find.pressed = -1;
    bookmarks_address(browser.home_of_links);
    bookmarks_changed();
    toolbar_init(&browser.toolbar, current_tools(), TOOLS);
    window_open(&browser.window, &type, browser.width, browser.height, PROGRAM, NULL);
    if (argument)
        open_argument(argument);
    else
        navigate(START_PAGE, NULL, ARRIVAL_NEW);
    gui_run(&application);
}

/* Pages can have many elements in each other, for which the usual stack is too small. */
__attribute__((noinline)) static void run_with_stack(char *stack)
{
    char *top = stack + STACK_SIZE;
    scripts_set_stack(top - SCRIPT_STACK, top);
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
    int first = 1;
    if (argc > first && strcmp(argv[first], "--trace") == 0) {
        browser_trace = true;
        first++;
    }
    if (argc > first + 1 || (argc > first && argv[first][0] == '-')) {
        fdprintf(STDERR, "usage: browser [--trace] [address or file]\n");
        return 2;
    }
    argument = argc > first ? argv[first] : NULL;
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
