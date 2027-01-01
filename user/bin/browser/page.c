#include "browser.h"

/* Pages as a whole: what else is in them besides what can be seen. */

static const char *copy(struct page *page, const char *text)
{
    return arena_copy(&page->arena, text, strlen(text));
}

static bool has_word(const char *text, const char *word)
{
    struct text rest = { text ? text : "", text ? strlen(text) : 0 }, part;
    while ((part = text_next(&rest, ' ')).length > 0) {
        if (text_is(part, word))
            return true;
    }
    return false;
}

/* Find the address in "0; url=http://...", if that should happen soon. */
static void read_refresh(struct page *page, const char *content)
{
    int seconds = parse_int(content, 0);
    while (*content && *content != ';' && *content != ',')
        content++;
    if (!*content || seconds > 5)
        return;
    struct text text = text_trim((struct text){ content + 1, strlen(content + 1) });
    if (text.length > 3 && text_is((struct text){ text.start, 3 }, "url")) {
        text.start += 3, text.length -= 3;
        text = text_trim(text);
        if (text.length == 0 || text.start[0] != '=')
            return;
        text.start++, text.length--;
        text = text_trim(text);
    }
    if (text.length > 1 && (text.start[0] == '"' || text.start[0] == '\'')) {
        char quote = text.start[0];
        text.start++, text.length--;
        size_t length = 0;
        while (length < text.length && text.start[length] != quote)
            length++;
        text.length = length;
    }
    char address[URL_SIZE];
    if (text.length > 0 && url_resolve(page->base, arena_copy(&page->arena, text.start,
                                                              text.length), address))
        page->refresh = copy(page, address);
}

/* The text of a <style>, which is there until the next one. */
static struct text sheet_text(const struct node *node)
{
    static struct scratch scratch;
    size_t length = 0;
    for (const struct node *text = node->first; text; text = text->next)
        length += text->length;
    scratch_need(&scratch, length + 1);
    char *all = scratch.data;
    length = 0;
    for (const struct node *text = node->first; text; text = text->next) {
        memcpy(all + length, text->text, text->length);
        length += text->length;
    }
    return (struct text){ all, length };
}

static bool same_text(const char *a, const char *b)
{
    return a && b ? strcmp(a, b) == 0 : a == b;
}

/* Take the sheets of an element from the old list, with those that it imports. Returns false if they
 * are not there, or have changed since. */
static bool keep_sheets(struct page *page, struct sheet **old, const struct node *node,
                        const char *address, struct text text)
{
    struct sheet **link = old, *last = NULL;
    while (*link && (*link)->node != node)
        link = &(*link)->next;
    for (struct sheet *sheet = *link; sheet && sheet->node == node; sheet = sheet->next)
        last = sheet; /* this is its own, as it comes after those that it needs */
    if (!last || !same_text(last->media, node_attribute(node, "media")) ||
        !same_text(last->address, address) ||
        (!address && (last->length != text.length ||
                      memcmp(last->text, text.start, text.length) != 0)))
        return false;
    struct sheet **end = &page->sheets;
    while (*end)
        end = &(*end)->next;
    *end = *link;
    *link = last->next;
    last->next = NULL;
    for (const struct sheet *sheet = *end; sheet; sheet = sheet->next) {
        page->sheet_count++;
        page->sheet_file_count += sheet->address != NULL;
    }
    return true;
}

/* `old` is the list from before, in which the sheet can be already. */
static void add_sheet(struct page *page, struct node *node, struct sheet **old)
{
    const char *type = node_attribute(node, "type"), *href = node_attribute(node, "href");
    if (type && type[0] && !text_contains((struct text){ type, strlen(type) }, "text/css"))
        return;
    if (page->sheet_count >= MAX_SHEETS ||
        (node->tag == TAG_LINK && page->sheet_file_count >= MAX_SHEET_FILES))
        return;
    char address[URL_SIZE];
    struct text text = { 0 };
    if (node->tag == TAG_LINK) {
        const char *rel = node_attribute(node, "rel");
        if (!has_word(rel, "stylesheet") || has_word(rel, "alternate") || !href || !href[0] ||
            node_attribute(node, "disabled") || !url_resolve(page->base, href, address))
            return;
    } else {
        text = sheet_text(node);
    }
    if (keep_sheets(page, old, node, node->tag == TAG_LINK ? address : NULL, text))
        return;
    struct sheet *sheet = page_add_sheet(page, NULL);
    const char *media = node_attribute(node, "media");
    sheet->node = node;
    sheet->media = media ? copy(page, media) : NULL;
    sheet->base = page->base;
    if (node->tag == TAG_LINK) {
        sheet->address = sheet->base = copy(page, address);
        page->sheet_file_count++;
        return;
    }
    sheet->text = arena_copy(&page->arena, text.start, text.length);
    sheet->length = text.length;
    css_find_imports(page, sheet);
}

static bool is_shown(struct node *node)
{
    return !node_above(node, TAG_TEMPLATE) &&
           (node->tag == TAG_STYLE || !node_above(node, TAG_SVG));
}

static void find_picture(struct page *page, struct node *node)
{
    const char *type = node_attribute(node, "type");
    node->picture = NULL;
    if (node->tag == TAG_IMG || (type && text_is((struct text){ type, strlen(type) }, "image")))
        picture_find(page, node);
}

/* Look for all that is not to be seen, but matters. */
static void read_elements(struct page *page)
{
    bool has_base = false;
    for (struct node *node = page->root; node; node = node_next(node, page->root)) {
        const char *href = node->name ? node_attribute(node, "href") : NULL;
        if (node->name && node->tag == TAG_BASE && href && !has_base)
            has_base = url_resolve(page->address, href, page->base);
    }
    for (struct node *node = page->root; node; node = node_next(node, page->root)) {
        if (!node->name || !is_shown(node))
            continue;
        const char *content = node_attribute(node, "content");
        if (node->tag == TAG_TITLE && !page->title)
            page->title = node_text(&page->arena, node);
        else if (node->tag == TAG_STYLE || node->tag == TAG_LINK)
            add_sheet(page, node, &(struct sheet *){ NULL });
        else if (node->tag == TAG_IMG || node->tag == TAG_INPUT)
            find_picture(page, node);
        else if (node->tag == TAG_META && content && !page->refresh &&
                 has_word(node_attribute(node, "http-equiv"), "refresh"))
            read_refresh(page, content);
    }
}

void page_find_sheets(struct page *page)
{
    page->needs_sheets = false;
    struct sheet *old = page->sheets;
    page->sheets = NULL;
    page->sheet_count = page->sheet_file_count = 0;
    for (struct node *node = page->root; node; node = node_next(node, page->root)) {
        if (node->name && (node->tag == TAG_STYLE || node->tag == TAG_LINK) && is_shown(node))
            add_sheet(page, node, &old);
    }
}

void page_use_node(struct page *page, struct node *node)
{
    if (!node->name)
        return;
    control_update(page, node);
    if (node->tag == TAG_IMG || node->tag == TAG_INPUT)
        find_picture(page, node);
}

void page_use_nodes(struct page *page, struct node *top)
{
    for (struct node *node = top; node; node = node_next(node, top))
        page_use_node(page, node);
}

void page_find_title(struct page *page)
{
    page->title = NULL;
    for (struct node *node = page->root; node && !page->title; node = node_next(node, page->root)) {
        if (node->name && node->tag == TAG_TITLE && is_shown(node))
            page->title = node_text(&page->arena, node);
    }
}

struct opening {
    struct page *page;
    const char *text, *type;
    size_t length;
};

static void open_page(void *context)
{
    struct opening *opening = context;
    html_parse(opening->page, opening->text, opening->length, opening->type);
    read_elements(opening->page);
    controls_start(opening->page);
}

struct page *page_open(const char *text, size_t length, const char *type, const char *address)
{
    struct page *page = malloc(sizeof(*page));
    if (!page)
        return NULL;
    memset(page, 0, sizeof(*page));
    snprintf(page->address, sizeof(page->address), "%s", address);
    snprintf(page->base, sizeof(page->base), "%s", address);
    page->zoom = 100;
    page->runs_scripts = scripts_are_on();
    struct opening opening = { page, text, type, length };
    if (with_memory(open_page, &opening))
        return page;
    page_close(page);
    return NULL;
}

void page_close(struct page *page)
{
    if (!page)
        return;
    pictures_free(page);
    css_forget_selectors();
    arena_clear(&page->layout);
    arena_clear(&page->rules);
    arena_clear(&page->arena);
    free(page);
}

void page_load_sheet(struct page *page, struct sheet *sheet, const char *text, size_t length)
{
    sheet->text = arena_copy(&page->arena, text, length);
    sheet->length = length;
    css_find_imports(page, sheet);
}
