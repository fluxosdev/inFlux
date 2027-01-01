#include "settings.h"

/*
 * A window to choose the wallpaper: the folders and pictures of a folder on the left, and on the
 * right what the selected picture looks like on the screen. Only what can be shown can be chosen.
 */

#define ROW_HEIGHT     18
#define ROW_COUNT      12
#define LIST_WIDTH     250
#define PREVIEW_WIDTH  256
#define PREVIEW_HEIGHT 192
#define PREVIEW_X      (MARGIN + LIST_WIDTH + MARGIN)
#define LIST_Y         (MARGIN + LINE_HEIGHT + 4)
#define LIST_HEIGHT    (ROW_COUNT * ROW_HEIGHT + 2)
#define BUTTON_Y       (LIST_Y + LIST_HEIGHT + MARGIN)
#define WIDTH          (PREVIEW_X + PREVIEW_WIDTH + MARGIN)
#define HEIGHT         (BUTTON_Y + BUTTON_HEIGHT + MARGIN)

struct entry {
    bool is_folder;
    char name[NAME_MAX + 1];
};

enum { USE_BUTTON, CANCEL_BUTTON, WALLPAPERS_BUTTON, HOME_BUTTON, BUTTON_COUNT };

static struct {
    struct window window;
    bool is_open;
    void (*chosen)(const char *path);
    char path[PATH_MAX]; /* of the folder */
    struct entry **entries; /* folders first, sorted by name */
    int count, room;
    int selected; /* or -1 */
    struct scrollbar bar;

    int preview_width, preview_height; /* in the proportions of the screen */
    struct picture_loader preview;
} chooser = { .preview = { .file = -1 } };

/* --- The folder ------------------------------------------------------------ */

static bool is_picture(const char *name)
{
    static const char *const endings[] = { ".png", ".jpg", ".jpeg", ".gif", ".webp", ".svg" };
    size_t length = strlen(name);
    for (size_t i = 0; i < sizeof(endings) / sizeof(endings[0]); i++) {
        size_t size = strlen(endings[i]), same = 0;
        while (length > size && same < size) {
            char c = name[length - size + same];
            if ((c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c) != endings[i][same])
                break;
            same++;
        }
        if (same == size)
            return true;
    }
    return false;
}

static void clear_entries(void)
{
    for (int i = 0; i < chooser.count; i++)
        free(chooser.entries[i]);
    chooser.count = 0;
}

static bool comes_before(const struct entry *a, const struct entry *b)
{
    return a->is_folder != b->is_folder ? a->is_folder : strcmp(a->name, b->name) < 0;
}

/* Returns false if there is not enough memory. */
static bool add_entry(const char *name, bool is_folder)
{
    if (chooser.count == chooser.room) {
        int room = chooser.room ? 2 * chooser.room : 64;
        struct entry **larger = malloc((size_t)room * sizeof(*larger));
        if (!larger)
            return false;
        if (chooser.entries)
            memcpy(larger, chooser.entries, (size_t)chooser.count * sizeof(*larger));
        free(chooser.entries);
        chooser.entries = larger;
        chooser.room = room;
    }
    struct entry *entry = malloc(sizeof(*entry));
    if (!entry)
        return false;
    entry->is_folder = is_folder;
    snprintf(entry->name, sizeof(entry->name), "%s", name);
    int index = chooser.count++;
    for (; index > 0 && comes_before(entry, chooser.entries[index - 1]); index--)
        chooser.entries[index] = chooser.entries[index - 1];
    chooser.entries[index] = entry;
    return true;
}

/* A name with a line break could not be kept in the file with the settings. */
static bool has_line_break(const char *name)
{
    while (*name && *name != '\n')
        name++;
    return *name;
}

static int read_folder(const char *path)
{
    struct directory_entry entry;
    int fd = open(path, O_RDONLY);
    int result = fd < 0 ? fd : read_directory(fd, &entry);
    if (result >= 0) { /* or else the old one stays */
        clear_entries();
        if (strcmp(path, "/") != 0 && !add_entry("..", true))
            result = -ENOMEM;
    }
    for (; result == 1; result = read_directory(fd, &entry)) {
        bool is_folder = entry.type == INODE_DIRECTORY;
        if ((is_folder || is_picture(entry.name)) && !has_line_break(entry.name) &&
            !add_entry(entry.name, is_folder)) {
            result = -ENOMEM;
            break;
        }
    }
    if (fd >= 0)
        close(fd);
    return result;
}

/* --- Selecting ------------------------------------------------------------- */

static const struct entry *selected_entry(void)
{
    return chooser.selected >= 0 ? chooser.entries[chooser.selected] : NULL;
}

static bool join_path(char path[PATH_MAX], const char *name)
{
    return snprintf(path, PATH_MAX, "%s/%s", strcmp(chooser.path, "/") == 0 ? "" : chooser.path,
                    name) < PATH_MAX;
}

/* Something has come from the process that loads the picture. */
static void read_preview(void)
{
    if (!picture_load_read(&chooser.preview))
        return;
    watch_file(-1, NULL);
    window_changed(&chooser.window);
}

static void select_entry(int index)
{
    char path[PATH_MAX];
    int before = chooser.selected;
    index = index >= chooser.count ? chooser.count - 1 : index;
    if (index >= 0 && index < chooser.bar.position)
        scrollbar_move(&chooser.bar, index);
    else if (index >= chooser.bar.position + ROW_COUNT)
        scrollbar_move(&chooser.bar, index - ROW_COUNT + 1);
    window_changed(&chooser.window);
    if (index == before)
        return;
    chooser.selected = index;
    picture_load_stop(&chooser.preview);
    const struct entry *entry = selected_entry();
    if (entry && !entry->is_folder && join_path(path, entry->name))
        picture_load(&chooser.preview, path, chooser.preview_width, chooser.preview_height);
    watch_file(chooser.preview.file, read_preview);
}

/* Show a folder, and select what has this name. */
static int show_folder(const char *path, const char *name)
{
    int error = read_folder(path);
    if (error && error != -ENOMEM)
        return error;
    snprintf(chooser.path, sizeof(chooser.path), "%s", path);
    chooser.bar = (struct scrollbar){ .total = chooser.count, .visible = ROW_COUNT };
    chooser.selected = -1;
    int index = chooser.count - 1;
    while (index >= 0 && strcmp(chooser.entries[index]->name, name) != 0)
        index--;
    picture_load_stop(&chooser.preview);
    watch_file(-1, NULL);
    select_entry(index);
    return error;
}

static void go_to(const char *path, const char *name)
{
    char message[PATH_MAX + 64], folder[PATH_MAX];
    snprintf(folder, sizeof(folder), "%s", path); /* it can be a part of what changes */
    int error = show_folder(folder, name);
    if (!error)
        return;
    snprintf(message, sizeof(message), "%s: %s.", folder, error_text(error));
    dialog_error(&chooser.window, message);
}

/* Split a path into the folder, which stays there, and the name. */
static void split_path(char path[PATH_MAX], char name[NAME_MAX + 1])
{
    size_t end = strlen(path);
    while (end > 0 && path[end - 1] != '/')
        end--;
    snprintf(name, NAME_MAX + 1, "%s", path + end);
    path[end > 1 ? end - 1 : 1] = '\0';
}

static void go_up(void)
{
    char path[PATH_MAX], name[NAME_MAX + 1];
    if (strcmp(chooser.path, "/") == 0)
        return;
    strcpy(path, chooser.path);
    split_path(path, name);
    go_to(path, name);
}

static bool can_use(void)
{
    return chooser.preview.pixels && chooser.preview.file < 0;
}

/* Open the selected folder, or use the picture. */
static void accept(void)
{
    char path[PATH_MAX];
    const struct entry *entry = selected_entry();
    if (!entry)
        return;
    if (strcmp(entry->name, "..") == 0) {
        go_up();
    } else if (!join_path(path, entry->name)) {
        dialog_error(&chooser.window, "The path is too long.");
    } else if (entry->is_folder) {
        go_to(path, "..");
    } else if (can_use()) {
        void (*chosen)(const char *) = chooser.chosen;
        window_close(&chooser.window);
        chosen(path);
    }
}

/* --- Buttons --------------------------------------------------------------- */

static struct area button_area(int button)
{
    static const int places[] = {
        [USE_BUTTON] = WIDTH - MARGIN - BUTTON_WIDTH,
        [CANCEL_BUTTON] = WIDTH - MARGIN - 2 * BUTTON_WIDTH - 8,
        [WALLPAPERS_BUTTON] = MARGIN,
        [HOME_BUTTON] = MARGIN + BUTTON_WIDTH + 8,
    };
    return (struct area){ places[button], BUTTON_Y, BUTTON_WIDTH, BUTTON_HEIGHT };
}

static void click(int button)
{
    const struct entry *entry = selected_entry();
    if (button == CANCEL_BUTTON)
        window_close(&chooser.window);
    else if (button == WALLPAPERS_BUTTON)
        go_to(WALLPAPERS, "");
    else if (button == HOME_BUTTON)
        go_to(home_directory(), "");
    else if (entry && !entry->is_folder)
        accept();
}

static struct buttons buttons = {
    .count = BUTTON_COUNT,
    .area = button_area,
    .clicked = click,
    .used = -1,
    .pressed = -1,
};

/* --- Drawing --------------------------------------------------------------- */

static struct area list_area(void)
{
    return (struct area){ MARGIN, LIST_Y, LIST_WIDTH - SCROLLBAR_WIDTH, LIST_HEIGHT };
}

static struct area bar_area(void)
{
    struct area list = list_area();
    return (struct area){ list.x + list.width, list.y, SCROLLBAR_WIDTH, list.height };
}

static void draw_list(void)
{
    struct area list = list_area(), before = drawn_area();
    scrollbar_draw(&chooser.bar, bar_area());
    fill(list.x, list.y, list.width, list.height, COLOUR_PAPER);
    draw_sunken(list.x, list.y, list.width, list.height);
    draw_only((struct area){ list.x + 1, list.y + 1, list.width - 2, list.height - 2 });
    for (int i = 0; i < ROW_COUNT && chooser.bar.position + i < chooser.count; i++) {
        int index = chooser.bar.position + i, y = list.y + 1 + i * ROW_HEIGHT;
        const struct entry *entry = chooser.entries[index];
        bool is_selected = index == chooser.selected;
        if (is_selected)
            fill(list.x + 1, y, list.width - 2, ROW_HEIGHT, COLOUR_SELECTION);
        if (entry->is_folder)
            draw_icon(ICON_OPEN, ICON_SMALL, list.x + 5, y + 1, true);
        draw_line(&font_regular, list.x + 26, y + 1, entry->name, list.width - 32,
                  is_selected ? COLOUR_SELECTED : COLOUR_TEXT);
    }
    set_drawn_area(before);
}

static void draw_preview(void)
{
    int width = chooser.preview_width, height = chooser.preview_height;
    int x = PREVIEW_X + (PREVIEW_WIDTH - width) / 2, y = LIST_Y + (PREVIEW_HEIGHT - height) / 2;
    const struct entry *entry = selected_entry();
    draw_sunken(x - 1, y - 1, width + 2, height + 2);
    if (can_use()) {
        draw_moved(x, y);
        draw_pixels(chooser.preview.pixels, width, height);
        draw_moved(-x, -y);
        return;
    }
    const char *text = !entry || entry->is_folder ? "No picture selected"
                     : chooser.preview.file >= 0  ? "Loading..."
                                                  : "This picture cannot be shown.";
    size_t length = strlen(text);
    draw_text(&font_regular, x + (width - text_width(&font_regular, text, length)) / 2,
              y + (height - TEXT_HEIGHT) / 2, text, length, COLOUR_TEXT);
}

static void draw(struct window *window, int width, int height)
{
    static const char *const names[] = { "Use", "Cancel", "Wallpapers", "Home" };
    (void)window;
    fill(0, 0, width, height, COLOUR_FACE);
    draw_line(&font_regular, MARGIN, MARGIN, chooser.path, WIDTH - 2 * MARGIN, COLOUR_TEXT);
    draw_list();
    draw_preview();
    for (int i = 0; i < BUTTON_COUNT; i++) {
        bool is_enabled = i != USE_BUTTON || can_use();
        button_draw(button_area(i), names[i], i == USE_BUTTON, is_enabled && buttons.pressed == i,
                    is_enabled);
    }
}

/* --- Input ----------------------------------------------------------------- */

static void handle_key(struct window *window, const struct key *key)
{
    int selected = chooser.selected;
    switch (key->code) {
    case KEY_ENTER:     accept(); break;
    case KEY_ESCAPE:    window_close(window); break;
    case KEY_BACKSPACE: go_up(); break;
    case KEY_UP:        select_entry(selected > 0 ? selected - 1 : 0); break;
    case KEY_DOWN:      select_entry(selected + 1); break;
    case KEY_HOME:      select_entry(0); break;
    case KEY_END:       select_entry(chooser.count - 1); break;
    case KEY_PAGE_UP:   select_entry(selected > ROW_COUNT ? selected - ROW_COUNT : 0); break;
    case KEY_PAGE_DOWN: select_entry(selected + ROW_COUNT); break;
    }
}

static void handle_pointer(struct window *window, const struct pointer *pointer)
{
    if (!chooser.bar.dragging) {
        int pressed = buttons.pressed;
        bool is_used = buttons_pointer(&buttons, pointer);
        if (!chooser.is_open) /* by one of them */
            return;
        if (buttons.pressed != pressed)
            window_changed(window);
        if (is_used)
            return;
    }
    int before = chooser.bar.position;
    if (scrollbar_pointer(&chooser.bar, bar_area(), pointer)) {
        if (chooser.bar.position != before)
            window_changed(window);
        return;
    }
    struct area list = list_area();
    if (pointer->action != POINTER_PRESSED || pointer->button != BUTTON_LEFT ||
        !area_contains(list, pointer->x, pointer->y))
        return;
    int row = chooser.bar.position + (pointer->y - list.y - 1) / ROW_HEIGHT;
    bool again = row == chooser.selected;
    if (row >= chooser.count)
        return;
    select_entry(row);
    if (pointer->twice && again)
        accept();
}

/* --- The window ------------------------------------------------------------ */

static void closed(struct window *window)
{
    (void)window;
    chooser.is_open = false;
    watch_file(-1, NULL);
    picture_load_stop(&chooser.preview);
    clear_entries();
}

static const struct window_type type = {
    .draw = draw,
    .key = handle_key,
    .pointer = handle_pointer,
    .closed = closed,
};

void choose_wallpaper(const char *path, struct display_mode mode, void (*chosen)(const char *path))
{
    char folder[PATH_MAX], name[NAME_MAX + 1];
    if (chooser.is_open)
        return;
    chooser.chosen = chosen;
    chooser.is_open = true;
    chooser.preview_width = PREVIEW_WIDTH;
    chooser.preview_height = PREVIEW_HEIGHT;
    if (mode.width * PREVIEW_HEIGHT > mode.height * PREVIEW_WIDTH)
        chooser.preview_height = mode.height * PREVIEW_WIDTH / mode.width;
    else if (is_mode(mode))
        chooser.preview_width = mode.width * PREVIEW_HEIGHT / mode.height;
    if (chooser.preview_width < 1 || chooser.preview_height < 1)
        chooser.preview_width = chooser.preview_height = PREVIEW_HEIGHT;
    buttons.used = buttons.pressed = -1;
    window_open(&chooser.window, &type, WIDTH, HEIGHT, "Choose a Wallpaper", settings_window());

    /* The disk with it may not be there now. */
    snprintf(folder, sizeof(folder), "%s", path);
    split_path(folder, name);
    if (show_folder(folder, name) && show_folder(WALLPAPERS, ""))
        go_to("/", "");
}
