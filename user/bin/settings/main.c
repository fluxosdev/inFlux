#include "settings.h"

/*
 * A window for the settings: settings [display | network | sound]
 *
 * There is only one such window. If it is there already, it is shown, with the page that is asked
 * for.
 */

#define BORDER      8 /* around the list and the page */
#define LIST_WIDTH  92
#define ITEM_HEIGHT 62
#define ICON_SIZE   32
#define PAGE_X      (BORDER + LIST_WIDTH + BORDER)
#define WIDTH       (PAGE_X + PAGE_WIDTH + BORDER)
#define IDENTITY    "settings"

static const struct page *const pages[] = { &display_page, &network_page, &sound_page };

#define PAGE_COUNT ((int)(sizeof(pages) / sizeof(pages[0])))

static struct {
    struct window window;
    bool is_open;
    int page;
    int page_height; /* of the highest one */
    enum { NOBODY, LIST, PAGE } user; /* who gets the pointer while a button is held down */
} settings;

/* --- For the pages --------------------------------------------------------- */

struct window *settings_window(void)
{
    return settings.is_open ? &settings.window : NULL;
}

static struct application application;

void watch_file(int file, void (*ready)(void))
{
    application.files[0] = file;
    application.file_count = file >= 0 ? 1 : 0;
    application.ready = ready;
}

static struct area page_area(void)
{
    return (struct area){ PAGE_X, BORDER, PAGE_WIDTH, settings.page_height };
}

void page_changed(void)
{
    if (settings.is_open)
        window_area_changed(&settings.window, page_area());
}

bool is_installed(void)
{
    static struct disk_info disk;
    for (unsigned i = 0; disk_info(i, &disk) == 1; i++) {
        if (strcmp(disk.path, "/") == 0)
            return true;
    }
    return false;
}

void complain_about(const char *what, int error)
{
    char message[192];
    snprintf(message, sizeof(message), "%s: %s.", what, error_text(error));
    dialog_error(settings_window(), message);
}

void draw_line(const struct font *font, int x, int y, const char *text, int width, uint32_t colour)
{
    char shown[128];
    shorten_text(font, text, width, shown, sizeof(shown));
    draw_text(font, x, y, shown, strlen(shown), colour);
}

void draw_note(int y, const char *text, int width, int lines)
{
    for (int i = 0; i < lines && *text; i++) {
        size_t length = line_length(&font_regular, text, width);
        draw_text(&font_regular, MARGIN, y + i * TEXT_HEIGHT, text, length, COLOUR_TEXT);
        text += length;
        while (*text == ' ')
            text++;
    }
}

void draw_header(int height, enum icon_name icon, bool enabled)
{
    fill(0, 0, PAGE_WIDTH, height, COLOUR_PAPER);
    draw_sunken(0, 0, PAGE_WIDTH, height);
    draw_icon(icon, ICON_LARGE, 12, 10, enabled);
}

bool buttons_pointer(struct buttons *buttons, const struct pointer *pointer)
{
    int button = -1;
    for (int i = 0; i < buttons->count && pointer->action != POINTER_LEFT; i++) {
        if (area_contains(buttons->area(i), pointer->x, pointer->y))
            button = i;
    }
    bool is_left = pointer->button == BUTTON_LEFT;
    if (pointer->action == POINTER_PRESSED && is_left)
        buttons->used = button;
    int pressed = pointer->held & BUTTON_LEFT && button == buttons->used ? button : -1;
    if (pressed != buttons->pressed)
        page_changed();
    buttons->pressed = pressed;
    if (pointer->action == POINTER_RELEASED && is_left && buttons->used >= 0) {
        int used = buttons->used;
        buttons->used = -1;
        if (used == button)
            buttons->clicked(button);
        return true;
    }
    return button >= 0 || buttons->used >= 0;
}

/* --- The list -------------------------------------------------------------- */

static struct area list_area(void)
{
    return (struct area){ BORDER, BORDER, LIST_WIDTH, settings.page_height };
}

static struct area item_area(int index)
{
    return (struct area){ BORDER + 1, BORDER + 1 + index * ITEM_HEIGHT, LIST_WIDTH - 2,
                          ITEM_HEIGHT };
}

static void show_page(int index)
{
    if (index == settings.page)
        return;
    if (pages[settings.page]->leave)
        pages[settings.page]->leave();
    settings.page = index;
    pages[index]->update();
    window_changed(&settings.window);
}

static void draw_list(void)
{
    struct area list = list_area();
    fill(list.x, list.y, list.width, list.height, COLOUR_PAPER);
    draw_sunken(list.x, list.y, list.width, list.height);
    for (int i = 0; i < PAGE_COUNT; i++) {
        struct area area = item_area(i);
        const char *title = pages[i]->title;
        size_t length = strlen(title);
        bool is_shown = i == settings.page;
        if (is_shown)
            fill(area.x, area.y, area.width, area.height, COLOUR_SELECTION);
        draw_icon(pages[i]->icon, ICON_LARGE, area.x + (area.width - ICON_SIZE) / 2, area.y + 7,
                  true);
        draw_text(&font_regular, area.x + (area.width - text_width(&font_regular, title, length)) / 2,
                  area.y + ICON_SIZE + 11, title, length, is_shown ? COLOUR_SELECTED : COLOUR_TEXT);
    }
}

static void use_list(const struct pointer *pointer)
{
    if (pointer->action != POINTER_PRESSED || pointer->button != BUTTON_LEFT)
        return;
    for (int i = 0; i < PAGE_COUNT; i++) {
        if (area_contains(item_area(i), pointer->x, pointer->y))
            show_page(i);
    }
}

/* --- The window ------------------------------------------------------------ */

static void draw(struct window *window, int width, int height)
{
    (void)window;
    fill(0, 0, width, height, COLOUR_FACE);
    draw_list();
    draw_only(page_area());
    draw_moved(PAGE_X, BORDER);
    pages[settings.page]->draw();
}

static void handle_key(struct window *window, const struct key *key)
{
    (void)window;
    if (key->code == KEY_PAGE_DOWN)
        show_page((settings.page + 1) % PAGE_COUNT);
    else if (key->code == KEY_PAGE_UP)
        show_page((settings.page + PAGE_COUNT - 1) % PAGE_COUNT);
    else
        pages[settings.page]->key(key);
}

static void handle_pointer(struct window *window, const struct pointer *pointer)
{
    (void)window;
    bool is_in_list = area_contains(list_area(), pointer->x, pointer->y);
    if (settings.user == NOBODY && pointer->action == POINTER_PRESSED)
        settings.user = is_in_list ? LIST : PAGE;
    if (settings.user == LIST || (settings.user == NOBODY && is_in_list)) {
        use_list(pointer);
    } else {
        struct pointer relative = *pointer;
        relative.x -= PAGE_X;
        relative.y -= BORDER;
        pages[settings.page]->pointer(&relative);
    }
    if (pointer->held == 0)
        settings.user = NOBODY;
}

static void handle_request(struct window *window, int part)
{
    (void)window;
    if (part < PAGE_COUNT)
        show_page(part);
}

static void closed(struct window *window)
{
    (void)window;
    settings.is_open = false;
    if (pages[settings.page]->leave)
        pages[settings.page]->leave();
}

static const struct window_type type = {
    .draw = draw,
    .key = handle_key,
    .pointer = handle_pointer,
    .asked = handle_request,
    .closed = closed,
};

static void update(void)
{
    if (settings.is_open)
        pages[settings.page]->update();
}

static int find_page(const char *name)
{
    int page = 0;
    while (page < PAGE_COUNT && strcmp(pages[page]->name, name) != 0)
        page++;
    return page;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--finish-trial") == 0) { /* this is for the desktop */
        gui_start("settings");
        finish_trial();
        gui_run(&(struct application){ 0 });
        return 0;
    }
    int page = argc > 1 ? find_page(argv[1]) : 0;
    if (argc > 2 || page == PAGE_COUNT) {
        fdprintf(STDERR, "usage: settings [display | network | sound]\n");
        return 2;
    }
    gui_start("settings");
    if (show_window_part(IDENTITY, argc > 1 ? page : -1))
        return 0;
    settings.page = page;
    for (int i = 0; i < PAGE_COUNT; i++) {
        pages[i]->start();
        if (pages[i]->height() > settings.page_height)
            settings.page_height = pages[i]->height();
    }
    settings.is_open = true;
    window_open(&settings.window, &type, WIDTH, settings.page_height + 2 * BORDER, "Settings",
                NULL);
    window_set_identity(&settings.window, IDENTITY);
    application.update = update;
    gui_run(&application);
    return 0;
}
