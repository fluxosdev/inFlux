#include <gui.h>

/*
 * The file manager: files [DIRECTORY]
 *
 * The window shows the contents of one directory as icons. Copying, moving and
 * deleting are left to cp, mv and rm, which run in the background.
 */

#define LOCATION_HEIGHT 28
#define LOCATION_X      62
#define STATUS_HEIGHT   22
#define CELL_WIDTH      96 /* for an icon and its name */
#define CELL_HEIGHT     66
#define MAX_BACK        16

enum kind {
    KIND_UNKNOWN, /* a file that has not been looked at yet */
    KIND_DIRECTORY,
    KIND_DISK, /* a directory that a disk is mounted on */
    KIND_PROGRAM,
    KIND_SCRIPT,
    KIND_AUDIO,
    KIND_TEXT, /* or anything else */
};

struct item {
    char name[NAME_MAX + 1];
    uint64_t size;
    enum kind kind;
};

struct files {
    struct window window;
    int width, height; /* of the content */
    char path[PATH_MAX];
    char back[MAX_BACK][PATH_MAX]; /* where the user came from, the last one at the end */
    int back_count;

    struct item *items; /* directories first, sorted by name */
    int count, room;
    uint64_t checksum; /* of all that, to notice changes */
    int selected;      /* or -1 */
    struct scrollbar bar; /* in rows of icons */

    struct toolbar toolbar;
    char target[PATH_MAX]; /* what the question to the user is about */
    char source[PATH_MAX]; /* the same for what is to be pasted there */
    bool source_is_cut;
    const char *working;   /* what is being done in the background, or NULL */
};

static struct files *files_window; /* the only one, or NULL when it has been closed */

/* --- Paths ----------------------------------------------------------------- */

/* Put a name after a directory. Returns false if that gets too long. */
static bool join_path(char path[PATH_MAX], const char *directory, const char *name)
{
    bool is_root = strcmp(directory, "/") == 0;
    return snprintf(path, PATH_MAX, "%s/%s", is_root ? "" : directory, name) < PATH_MAX;
}

/* Remove the last part of a path. */
static void go_to_parent(char *path)
{
    size_t end = strlen(path);
    while (end > 1 && path[end - 1] != '/')
        end--;
    path[end > 1 ? end - 1 : 1] = '\0';
}

static bool exists(const char *path)
{
    struct file_status status;
    return stat(path, &status) == 0;
}

/* --- Contents of a directory ----------------------------------------------- */

static bool ends_with(const char *name, const char *end)
{
    size_t length = strlen(name), end_length = strlen(end);
    return length > end_length && strcmp(name + length - end_length, end) == 0;
}

static bool has_wave_extension(const char *name)
{
    size_t length = strlen(name);
    if (length < 4)
        return false;
    const char *end = name + length - 4;
    return end[0] == '.' && (end[1] == 'w' || end[1] == 'W') &&
           (end[2] == 'a' || end[2] == 'A') && (end[3] == 'v' || end[3] == 'V');
}

/* Find out what a file is, by its first characters. This is only done for those that are seen. */
static void identify(const struct files *files, struct item *item)
{
    if (item->kind != KIND_UNKNOWN)
        return;
    char path[PATH_MAX], start[12] = "";
    int fd = join_path(path, files->path, item->name) ? open(path, O_RDONLY) : -ENAMETOOLONG;
    if (fd >= 0) {
        read(fd, start, sizeof(start));
        close(fd);
    }
    if (memcmp(start, "\177ELF", 4) == 0)
        item->kind = KIND_PROGRAM;
    else if (memcmp(start, "#!", 2) == 0 || ends_with(item->name, ".sh"))
        item->kind = KIND_SCRIPT;
    else if ((memcmp(start, "RIFF", 4) == 0 && memcmp(start + 8, "WAVE", 4) == 0) ||
             has_wave_extension(item->name))
        item->kind = KIND_AUDIO;
    else
        item->kind = KIND_TEXT;
}

static bool is_directory(const struct item *item)
{
    return item->kind == KIND_DIRECTORY || item->kind == KIND_DISK;
}

static bool comes_before(const struct item *a, const struct item *b)
{
    if (is_directory(a) != is_directory(b))
        return is_directory(a);
    return strcmp(a->name, b->name) < 0;
}

/* Move an item down to its place in a heap, where everything comes after what is below it. */
static void sift(struct item *items, int index, int count)
{
    static struct item item;
    item = items[index];
    for (int child; (child = 2 * index + 1) < count; index = child) {
        if (child + 1 < count && comes_before(&items[child], &items[child + 1]))
            child++;
        if (!comes_before(&item, &items[child]))
            break;
        items[index] = items[child];
    }
    items[index] = item;
}

static void sort(struct item *items, int count)
{
    static struct item last;
    for (int i = count / 2 - 1; i >= 0; i--)
        sift(items, i, count);
    for (int i = count - 1; i > 0; i--) {
        last = items[i];
        items[i] = items[0];
        items[0] = last;
        sift(items, 0, i);
    }
}

static uint64_t add_to_checksum(uint64_t checksum, const void *data, size_t size)
{
    const uint8_t *bytes = data;
    for (size_t i = 0; i < size; i++)
        checksum = (checksum ^ bytes[i]) * 0x100000001B3;
    return checksum;
}

static bool add_item(struct files *files, const struct directory_entry *entry)
{
    if (files->count == files->room) {
        int room = files->room ? 2 * files->room : 64;
        struct item *items = malloc((size_t)room * sizeof(*items));
        if (!items)
            return false;
        memcpy(items, files->items, (size_t)files->count * sizeof(*items));
        free(files->items);
        files->items = items;
        files->room = room;
    }
    struct item *item = &files->items[files->count++];
    memcpy(item->name, entry->name, sizeof(item->name));
    item->size = entry->size;
    item->kind = entry->type == INODE_DIRECTORY ? KIND_DIRECTORY : KIND_UNKNOWN;
    return true;
}

/* Find the directories that disks are mounted on. */
static void mark_disks(struct files *files)
{
    static struct disk_info disk;
    char path[PATH_MAX];
    for (unsigned i = 0; disk_info(i, &disk) == 1; i++) {
        for (int j = 0; j < files->count && disk.path[0]; j++) {
            if (files->items[j].kind == KIND_DIRECTORY &&
                join_path(path, files->path, files->items[j].name) && strcmp(path, disk.path) == 0)
                files->items[j].kind = KIND_DISK;
        }
    }
}

/* Read the directory, and set the checksum. Returns 0 or an error. */
static int read_items(struct files *files)
{
    files->count = 0;
    int fd = open(files->path, O_RDONLY);
    if (fd < 0)
        return fd;
    struct directory_entry entry;
    int result;
    while ((result = read_directory(fd, &entry)) == 1) {
        if (!add_item(files, &entry))
            result = -ENOMEM;
        if (result < 0)
            break;
    }
    close(fd);
    mark_disks(files);
    sort(files->items, files->count);
    files->checksum = 0xCBF29CE484222325;
    for (int i = 0; i < files->count; i++) {
        const struct item *item = &files->items[i];
        files->checksum = add_to_checksum(files->checksum, item->name, strlen(item->name) + 1);
        files->checksum = add_to_checksum(files->checksum, &item->size, sizeof(item->size));
        files->checksum = add_to_checksum(files->checksum, &item->kind, sizeof(item->kind));
    }
    return result;
}

/* --- Places in the window -------------------------------------------------- */

/* The part with the icons. */
static struct area icons_area(const struct files *files)
{
    int y = TOOLBAR_HEIGHT + LOCATION_HEIGHT;
    return (struct area){ 0, y, files->width - SCROLLBAR_WIDTH,
                          files->height - y - STATUS_HEIGHT };
}

static struct area bar_area(const struct files *files)
{
    struct area icons = icons_area(files);
    return (struct area){ icons.width, icons.y, SCROLLBAR_WIDTH, icons.height };
}

static struct area status_area(const struct files *files)
{
    return (struct area){ 0, files->height - STATUS_HEIGHT, files->width, STATUS_HEIGHT };
}

static int columns_of(const struct files *files)
{
    int columns = (icons_area(files).width - 4) / CELL_WIDTH;
    return columns > 0 ? columns : 1;
}

static struct area item_area(const struct files *files, int index)
{
    struct area icons = icons_area(files);
    int columns = columns_of(files);
    return (struct area){ icons.x + 2 + index % columns * CELL_WIDTH,
                          icons.y + 4 + (index / columns - files->bar.position) * CELL_HEIGHT,
                          CELL_WIDTH, CELL_HEIGHT };
}

/* The item at a place, or -1. */
static int item_at(const struct files *files, int x, int y)
{
    if (!area_contains(icons_area(files), x, y))
        return -1;
    for (int i = files->bar.position * columns_of(files); i < files->count; i++) {
        struct area area = item_area(files, i);
        if (area_contains(area, x, y))
            return i;
        if (area.y > y)
            break;
    }
    return -1;
}

static void update_bar(struct files *files)
{
    int columns = columns_of(files);
    files->bar.total = (files->count + columns - 1) / columns;
    files->bar.visible = (icons_area(files).height - 4) / CELL_HEIGHT;
    scrollbar_move(&files->bar, files->bar.position);
}

static void select_item(struct files *files, int index)
{
    if (index >= files->count)
        index = files->count - 1;
    files->selected = index;
    if (index >= 0) {
        int row = index / columns_of(files);
        if (row < files->bar.position)
            scrollbar_move(&files->bar, row);
        else if (row >= files->bar.position + files->bar.visible)
            scrollbar_move(&files->bar, row - files->bar.visible + 1);
    }
    window_changed(&files->window);
}

/* --- Going somewhere ------------------------------------------------------- */

static void report(struct files *files, const char *subject, int error)
{
    char message[PATH_MAX + 64];
    snprintf(message, sizeof(message), "%s: %s.", subject, error_text(error));
    dialog_error(&files->window, message);
}

static void set_title(struct files *files)
{
    char title[sizeof(files->window.title)];
    bool is_root = strcmp(files->path, "/") == 0;
    snprintf(title, sizeof(title), "Files - %s", is_root ? "/" : base_name(files->path));
    window_set_title(&files->window, title);
}

/* Read the directory again and select what has the given name, or what was selected before if that
 * is NULL. If the directory does not exist any more, go to the closest one that does. */
static void reload(struct files *files, const char *name)
{
    char selected[NAME_MAX + 1] = "";
    if (name)
        snprintf(selected, sizeof(selected), "%s", name);
    else if (files->selected >= 0)
        strcpy(selected, files->items[files->selected].name);

    int error;
    while ((error = read_items(files)) != 0 && strcmp(files->path, "/") != 0 &&
           (error == -ENOENT || error == -ENOTDIR))
        go_to_parent(files->path);
    update_bar(files);
    int index = files->count - 1;
    while (index >= 0 && strcmp(files->items[index].name, selected) != 0)
        index--;
    files->selected = index;
    if (name)
        select_item(files, index);
    set_title(files);
    window_changed(&files->window);
}

/* Show another directory. Returns false if that is not possible. */
static bool enter(struct files *files, const char *path, const char *name)
{
    int fd = open(path, O_RDONLY);
    struct directory_entry entry;
    int result = fd < 0 ? fd : read_directory(fd, &entry);
    if (fd >= 0)
        close(fd);
    if (result < 0) {
        report(files, path, result);
        return false;
    }
    snprintf(files->path, sizeof(files->path), "%s", path);
    files->bar.position = 0;
    files->selected = -1;
    reload(files, name ? name : "");
    return true;
}

static void go_to(struct files *files, const char *path, const char *name)
{
    char before[PATH_MAX];
    strcpy(before, files->path);
    if (strcmp(path, before) == 0 || !enter(files, path, name))
        return;
    if (files->back_count == MAX_BACK)
        memmove(files->back[0], files->back[1], sizeof(files->back) - sizeof(files->back[0]));
    else
        files->back_count++;
    strcpy(files->back[files->back_count - 1], before);
}

static void go_back(struct window *window)
{
    struct files *files = (struct files *)window;
    if (files->back_count == 0)
        return;
    files->back_count--;
    char path[PATH_MAX];
    strcpy(path, files->back[files->back_count]);
    enter(files, path, NULL);
}

static void go_up(struct window *window)
{
    struct files *files = (struct files *)window;
    char path[PATH_MAX], name[NAME_MAX + 1];
    strcpy(path, files->path);
    snprintf(name, sizeof(name), "%s", base_name(path));
    go_to_parent(path);
    go_to(files, path, name);
}

static void go_home(struct window *window)
{
    go_to((struct files *)window, HOME, NULL);
}

static void refresh(struct window *window)
{
    reload((struct files *)window, NULL);
}

/* Get the path of what is selected. Returns false if there is nothing. */
static bool get_selected(const struct files *files, char path[PATH_MAX])
{
    return files->selected >= 0 &&
           join_path(path, files->path, files->items[files->selected].name);
}

/* Open a terminal in this directory, with a program or, if that is NULL, a shell. */
static void start_terminal(struct files *files, char *program)
{
    launch(&files->window, (char *const[]){ "terminal", "-d", files->path, program, NULL });
}

static bool is_picture(const char *name)
{
    static const char *const endings[] = { ".png", ".jpg", ".jpeg", ".gif", ".webp", ".svg" };
    size_t length = strlen(name);
    for (size_t i = 0; i < sizeof(endings) / sizeof(endings[0]); i++) {
        size_t size = strlen(endings[i]);
        if (length > size && strcmp(name + length - size, endings[i]) == 0)
            return true;
    }
    return false;
}

static bool is_for_browser(const char *name)
{
    size_t length = strlen(name);
    return (length > 5 && strcmp(name + length - 5, ".html") == 0) ||
           (length > 4 && strcmp(name + length - 4, ".htm") == 0) || is_picture(name);
}

static void open_selected(struct window *window)
{
    struct files *files = (struct files *)window;
    char path[PATH_MAX];
    if (!get_selected(files, path))
        return;
    struct item *item = &files->items[files->selected];
    identify(files, item);
    if (is_directory(item))
        go_to(files, path, NULL);
    else if (item->kind == KIND_PROGRAM)
        start_terminal(files, path);
    else if (item->kind == KIND_AUDIO)
        launch(window, (char *const[]){ "audioplayer", path, NULL });
    else
        launch(window, (char *const[]){ is_for_browser(item->name) ? "browser" : "editor",
                                        path, NULL });
}

static void open_terminal(struct window *window)
{
    start_terminal((struct files *)window, NULL);
}

static void edit_picture(struct window *window)
{
    char path[PATH_MAX];
    if (get_selected((struct files *)window, path))
        launch(window, (char *const[]){ "paint", path, NULL });
}

/* --- Changing something ---------------------------------------------------- */

static void on_finished(struct window *window, const char *errors)
{
    if (window) {
        ((struct files *)window)->working = NULL;
        reload((struct files *)window, NULL);
    }
    if (errors[0])
        dialog_error(window, errors);
}

/* Let a program do something in the background. */
static void work(struct files *files, char *const arguments[], const char *description)
{
    int error = task_start(arguments, &files->window, on_finished);
    if (error)
        report(files, arguments[0], error);
    else
        files->working = description;
    window_changed(&files->window);
}

/* Get the path for a name that the user has entered. Returns 0 or an error. */
static int new_path(const struct files *files, const char *name, char path[PATH_MAX])
{
    if (!name[0])
        return -EINVAL;
    for (const char *c = name; *c; c++) {
        if (*c == '/')
            return -EINVAL;
    }
    return join_path(path, files->path, name) ? 0 : -ENAMETOOLONG;
}

static void make_directory(struct window *window, const char *name)
{
    struct files *files = (struct files *)window;
    char path[PATH_MAX];
    int error = new_path(files, name, path);
    if (!error)
        error = mkdir(path);
    reload(files, error ? NULL : name);
    if (error)
        report(files, name, error);
}

static void ask_for_directory(struct window *window)
{
    dialog_ask(window, "New Folder", "Name of the new folder:", "New Folder", "Create",
               make_directory);
}

static void rename_target(struct window *window, const char *name)
{
    struct files *files = (struct files *)window;
    char path[PATH_MAX];
    struct file_status old, new;
    int error = new_path(files, name, path);
    if (!error)
        error = stat(files->target, &old);
    /* On FAT32 this can be the same file, if just the case is different. */
    if (!error && stat(path, &new) == 0 && new.id != old.id)
        error = -EEXIST;
    if (!error)
        error = rename(files->target, path);
    reload(files, error ? NULL : name);
    if (error)
        report(files, name, error);
}

static void ask_for_name(struct window *window)
{
    struct files *files = (struct files *)window;
    if (!get_selected(files, files->target))
        return;
    char message[NAME_MAX + 32];
    const char *name = files->items[files->selected].name;
    snprintf(message, sizeof(message), "New name for \"%s\":", name);
    dialog_ask(window, "Rename", message, name, "Rename", rename_target);
}

static void delete_target(struct window *window, const char *input)
{
    (void)input;
    struct files *files = (struct files *)window;
    char *const arguments[] = { "rm", "-r", files->target, NULL };
    work(files, arguments, "Deleting...");
}

static void ask_to_delete(struct window *window)
{
    struct files *files = (struct files *)window;
    if (!get_selected(files, files->target))
        return;
    const struct item *item = &files->items[files->selected];
    char message[NAME_MAX + 64];
    snprintf(message, sizeof(message), "Delete \"%s\"%s? This cannot be undone.", item->name,
             is_directory(item) ? " and everything in it" : "");
    dialog_ask(window, "Delete", message, NULL, "Delete", delete_target);
}

/* The clipboard has the path, after a letter for what to do with that. */
#define LETTER_COPY 'c'
#define LETTER_CUT  'x'

static void take_selected(struct window *window, char letter)
{
    struct files *files = (struct files *)window;
    char text[1 + PATH_MAX] = { letter };
    if (!get_selected(files, text + 1))
        return;
    int error = clipboard_set(CLIPBOARD_FILE, text, strlen(text));
    if (error)
        report(files, base_name(text + 1), error);
}

/* Returns false if there is nothing. */
static bool get_clipboard(char path[PATH_MAX], bool *is_cut)
{
    size_t length;
    const char *text = clipboard_get(CLIPBOARD_FILE, &length);
    if (!text || length < 2 || length > PATH_MAX)
        return false;
    *is_cut = text[0] == LETTER_CUT;
    strcpy(path, text + 1);
    return true;
}

static void copy_selected(struct window *window)
{
    take_selected(window, LETTER_COPY);
}

static void cut_selected(struct window *window)
{
    take_selected(window, LETTER_CUT);
}

/* Copy or move what is in the clipboard to the target. */
static void paste_to_target(struct window *window, const char *input)
{
    (void)input;
    struct files *files = (struct files *)window;
    if (files->source_is_cut) {
        clipboard_set(CLIPBOARD_FILE, NULL, 0); /* it will not be there any more */
        char *const arguments[] = { "mv", files->source, files->target, NULL };
        work(files, arguments, "Moving...");
    } else {
        char *const arguments[] = { "cp", "-r", files->source, files->target, NULL };
        work(files, arguments, "Copying...");
    }
}

/* Find a name for a copy in the same directory: "name (2)" and so on, but before the last dot. */
static bool find_free_name(struct files *files, const char *name)
{
    size_t length = strlen(name), stem = length;
    for (size_t i = 1; i < length; i++) {
        if (name[i] == '.')
            stem = i;
    }
    for (int number = 2; number < 1000; number++) {
        char copy[NAME_MAX + 1];
        if (snprintf(copy, sizeof(copy), "%.*s (%d)%s", (int)stem, name, number, name + stem) >=
                (int)sizeof(copy) ||
            !join_path(files->target, files->path, copy))
            return false;
        if (!exists(files->target))
            return true;
    }
    return false;
}

/* Whether a directory is another one, or somewhere in there. */
static bool is_inside(const char *path, const char *directory)
{
    size_t length = strlen(directory);
    return strncmp(path, directory, length) == 0 && (path[length] == '/' || path[length] == '\0');
}

static void paste(struct window *window)
{
    struct files *files = (struct files *)window;
    if (!get_clipboard(files->source, &files->source_is_cut))
        return;
    if (is_inside(files->path, files->source)) {
        dialog_error(window, "A folder cannot be put into itself.");
        return;
    }
    const char *name = base_name(files->source);
    struct file_status source, target, directory;
    int error = stat(files->source, &source);
    if (!error)
        error = stat(files->path, &directory);
    if (!error && !join_path(files->target, files->path, name))
        error = -ENAMETOOLONG;
    if (error) {
        report(files, name, error);
        return;
    }
    if (stat(files->target, &target) != 0) {
        paste_to_target(window, NULL);
    } else if (target.id == source.id) {
        if (files->source_is_cut)
            return; /* it is there already */
        if (find_free_name(files, name))
            paste_to_target(window, NULL);
        else
            report(files, name, -ENAMETOOLONG);
    } else if (target.type != source.type ||
               (target.type == INODE_DIRECTORY && files->source_is_cut)) {
        report(files, name, -EEXIST); /* moving cannot combine folders */
    } else {
        /* cp puts things into a directory that exists, so it gets the one above. */
        bool is_folder = target.type == INODE_DIRECTORY;
        char message[NAME_MAX + 128];
        snprintf(message, sizeof(message),
                 is_folder ? "There already is a folder \"%s\". Add to it, and replace the files "
                             "that are in both?"
                           : "There already is a file \"%s\". Replace it?", name);
        if (is_folder)
            strcpy(files->target, files->path);
        dialog_ask(window, "Paste", message, NULL, is_folder ? "Add" : "Replace", paste_to_target);
    }
}

/* --- Tool bar and menus ---------------------------------------------------- */

static bool can_go_back(const struct window *window)
{
    return ((const struct files *)window)->back_count > 0;
}

static bool can_go_up(const struct window *window)
{
    return strcmp(((const struct files *)window)->path, "/") != 0;
}

static bool can_go_home(const struct window *window)
{
    return strcmp(((const struct files *)window)->path, HOME) != 0;
}

static bool has_selection(const struct window *window)
{
    return ((const struct files *)window)->selected >= 0;
}

static bool can_paste(const struct window *window)
{
    (void)window;
    size_t length;
    return clipboard_get(CLIPBOARD_FILE, &length);
}

static const struct tool tools[] = {
    { ICON_BACK, "Go back to the last folder", go_back, can_go_back, false },
    { ICON_UP, "Go to the folder that this one is in", go_up, can_go_up, false },
    { ICON_HOME, "Go to the folder for your files, " HOME, go_home, can_go_home, false },
    { ICON_RESTART, "Look for changes", refresh, NULL, false },
    { ICON_NEW_FOLDER, "Create a folder", ask_for_directory, NULL, true },
    { ICON_CUT, "Move the selected item to where you paste it", cut_selected, has_selection, true },
    { ICON_COPY, "Copy the selected item to where you paste it", copy_selected, has_selection,
      false },
    { ICON_PASTE, "Put what has been cut or copied into this folder", paste, can_paste, false },
    { ICON_DELETE, "Delete the selected item", ask_to_delete, has_selection, true },
};

static void open_menu(struct files *files, int x, int y)
{
    if (has_selection(&files->window)) {
        struct item *item = &files->items[files->selected];
        identify(files, item);
        bool is_audio = item->kind == KIND_AUDIO;
        const struct menu_item items[] = {
            { is_audio ? "Play" : "Open", is_audio ? ICON_SOUND : ICON_OPEN,
              open_selected, false, false },
            { "Cut", ICON_CUT, cut_selected, false, true },
            { "Copy", ICON_COPY, copy_selected, false, false },
            { "Rename", ICON_EDIT, ask_for_name, false, true },
            { "Delete", ICON_DELETE, ask_to_delete, false, false },
            { "Edit in Paint", ICON_PAINT, edit_picture, false, true },
        };
        int count = sizeof(items) / sizeof(items[0]);
        if (is_directory(item) || !is_picture(item->name))
            count--;
        window_menu(&files->window, x, y, items, count);
    } else {
        const struct menu_item items[] = {
            { "New Folder", ICON_NEW_FOLDER, ask_for_directory, false, false },
            { "Paste", ICON_PASTE, paste, !can_paste(&files->window), false },
            { "Open Terminal Here", ICON_TERMINAL, open_terminal, false, true },
        };
        window_menu(&files->window, x, y, items, 3);
    }
}

/* --- Drawing --------------------------------------------------------------- */

static void draw_location(const struct files *files)
{
    int width = files->width - LOCATION_X - 6;
    char path[PATH_MAX + 4];
    shorten_text(&font_regular, files->path, width - 12, path, sizeof(path));
    draw_text(&font_regular, 6, TOOLBAR_HEIGHT + 4, "Location:", 9, COLOUR_TEXT);
    fill(LOCATION_X, TOOLBAR_HEIGHT, width, LOCATION_HEIGHT - 6, COLOUR_PAPER);
    draw_sunken(LOCATION_X, TOOLBAR_HEIGHT, width, LOCATION_HEIGHT - 6);
    draw_text(&font_regular, LOCATION_X + 6, TOOLBAR_HEIGHT + 4, path, strlen(path), COLOUR_TEXT);
}

static void draw_item(struct files *files, int index)
{
    static const enum icon_name icons[] = {
        [KIND_UNKNOWN] = ICON_TEXT,
        [KIND_DIRECTORY] = ICON_FOLDER,
        [KIND_DISK] = ICON_DISK,
        [KIND_PROGRAM] = ICON_PROGRAM,
        [KIND_SCRIPT] = ICON_SCRIPT,
        [KIND_AUDIO] = ICON_SOUND,
        [KIND_TEXT] = ICON_TEXT,
    };
    struct item *item = &files->items[index];
    struct area area = item_area(files, index);
    char name[NAME_MAX + 4];
    identify(files, item);
    draw_icon(icons[item->kind], ICON_LARGE, area.x + (CELL_WIDTH - 32) / 2, area.y + 6, true);
    shorten_text(&font_regular, item->name, CELL_WIDTH - 8, name, sizeof(name));
    int width = text_width(&font_regular, name, strlen(name));
    int x = area.x + (CELL_WIDTH - width) / 2, y = area.y + 42;
    bool selected = index == files->selected;
    if (selected)
        fill(x - 3, y - 1, width + 6, TEXT_HEIGHT + 2, COLOUR_SELECTION);
    draw_text(&font_regular, x, y, name, strlen(name), selected ? COLOUR_SELECTED : COLOUR_TEXT);
}

static void draw_status(const struct files *files)
{
    struct area area = status_area(files);
    char text[NAME_MAX + 64];
    const char *help = toolbar_help(&files->toolbar);
    if (help) {
        snprintf(text, sizeof(text), "%s", help);
    } else if (files->working) {
        snprintf(text, sizeof(text), "%s", files->working);
    } else if (files->selected >= 0) {
        const struct item *item = &files->items[files->selected];
        if (is_directory(item))
            snprintf(text, sizeof(text), "%s", item->name);
        else
            snprintf(text, sizeof(text), "%s, %lu byte%s", item->name, item->size,
                     item->size == 1 ? "" : "s");
    } else {
        snprintf(text, sizeof(text), "%d item%s", files->count, files->count == 1 ? "" : "s");
    }
    char shown[sizeof(text)];
    shorten_text(&font_regular, text, area.width - 16, shown, sizeof(shown));
    draw_sunken(area.x + 1, area.y + 2, area.width - 2, area.height - 3);
    draw_text(&font_regular, area.x + 7, area.y + 4, shown, strlen(shown), COLOUR_TEXT);
}

static void draw(struct window *window, int width, int height)
{
    struct files *files = (struct files *)window;
    fill(0, 0, width, height, COLOUR_FACE);
    toolbar_draw(&files->toolbar, window);
    draw_location(files);
    draw_status(files);
    scrollbar_draw(&files->bar, bar_area(files));

    struct area icons = icons_area(files);
    fill(icons.x, icons.y, icons.width, icons.height, COLOUR_PAPER);
    draw_sunken(icons.x, icons.y, icons.width, icons.height);
    draw_only((struct area){ icons.x + 1, icons.y + 1, icons.width - 2, icons.height - 2 });
    for (int i = files->bar.position * columns_of(files); i < files->count; i++) {
        struct area area = item_area(files, i);
        if (area.y >= icons.y + icons.height)
            break;
        if (area_intersect(area, drawn_area()).width > 0)
            draw_item(files, i);
    }
}

/* --- Input ----------------------------------------------------------------- */

static void handle_key(struct window *window, const struct key *key)
{
    struct files *files = (struct files *)window;
    int columns = columns_of(files), selected = files->selected;
    switch (key->code) {
    case KEY_ENTER:     open_selected(window); break;
    case KEY_BACKSPACE: go_up(window); break;
    case KEY_DELETE:    ask_to_delete(window); break;
    case CTRL('C'):     copy_selected(window); break;
    case CTRL('X'):     cut_selected(window); break;
    case CTRL('V'):     paste(window); break;
    case KEY_ESCAPE:    select_item(files, -1); break;
    case KEY_HOME:      select_item(files, 0); break;
    case KEY_END:       select_item(files, files->count - 1); break;
    case KEY_LEFT:      select_item(files, selected > 0 ? selected - 1 : 0); break;
    case KEY_RIGHT:     select_item(files, selected + 1); break;
    case KEY_UP:        select_item(files, selected >= columns ? selected - columns : 0); break;
    case KEY_DOWN:      select_item(files, selected < 0 ? 0 : selected + columns); break;
    case KEY_PAGE_UP:
    case KEY_PAGE_DOWN: {
        int page = files->bar.visible;
        scrollbar_move(&files->bar,
                       files->bar.position + (key->code == KEY_PAGE_UP ? -page : page));
        window_changed(window);
        break;
    }
    }
}

static void handle_pointer(struct window *window, const struct pointer *pointer)
{
    struct files *files = (struct files *)window;
    if (!files->bar.dragging &&
        toolbar_pointer(&files->toolbar, window, pointer, status_area(files)))
        return;
    if (pointer->action == POINTER_LEFT)
        return;
    int before = files->bar.position;
    if (scrollbar_pointer(&files->bar, bar_area(files), pointer)) {
        if (files->bar.position != before)
            window_changed(window);
        return;
    }
    if (pointer->action != POINTER_PRESSED ||
        !area_contains(icons_area(files), pointer->x, pointer->y))
        return;
    int index = item_at(files, pointer->x, pointer->y);
    bool again = index >= 0 && index == files->selected;
    files->selected = index;
    window_changed(window);
    if (pointer->button == BUTTON_RIGHT)
        open_menu(files, pointer->x, pointer->y);
    else if (pointer->button == BUTTON_LEFT && pointer->twice && again)
        open_selected(window);
}

/* --- Windows --------------------------------------------------------------- */

static void resized(struct window *window, int width, int height)
{
    struct files *files = (struct files *)window;
    files->width = width;
    files->height = height;
    update_bar(files);
}

static void closed(struct window *window)
{
    struct files *files = (struct files *)window;
    files_window = NULL;
    free(files->items);
    free(files);
}

static const struct window_type type = {
    .draw = draw,
    .key = handle_key,
    .pointer = handle_pointer,
    .resized = resized,
    .closed = closed,
    .min_width = 2 * CELL_WIDTH + 4 + SCROLLBAR_WIDTH + 124, /* the tool bar has to fit */
    .min_height = TOOLBAR_HEIGHT + LOCATION_HEIGHT + CELL_HEIGHT + 8 + STATUS_HEIGHT,
};

static void open_window(const char *path)
{
    struct files *files = malloc(sizeof(*files));
    if (!files) {
        dialog_error(NULL, "There is not enough memory for the window.");
        return;
    }
    memset(files, 0, sizeof(*files));
    files_window = files;
    snprintf(files->path, sizeof(files->path), "%s", path);
    files->selected = -1;
    toolbar_init(&files->toolbar, tools, sizeof(tools) / sizeof(tools[0]));
    files->width = 6 * CELL_WIDTH + 4 + SCROLLBAR_WIDTH;
    files->height = TOOLBAR_HEIGHT + LOCATION_HEIGHT + 4 * CELL_HEIGHT + 8 + STATUS_HEIGHT;
    window_open(&files->window, &type, files->width, files->height, "Files", NULL);
    reload(files, NULL);
}

/* Look for changes made by others. */
static void look_at_directory(void)
{
    static struct files current; /* just to read the directory without touching the window */
    struct files *files = files_window;
    if (!files)
        return;
    strcpy(current.path, files->path);
    current.items = NULL;
    current.count = current.room = 0;
    int error = read_items(&current);
    free(current.items);
    if (error || current.checksum != files->checksum)
        reload(files, NULL);
}

int main(int argc, char **argv)
{
    char path[PATH_MAX];
    if (argc > 2) {
        fdprintf(STDERR, "usage: files [DIRECTORY]\n");
        return 2;
    }
    if (argc == 2) {
        int error = chdir(argv[1]);
        if (!error)
            error = getcwd(path, sizeof(path));
        if (error < 0) {
            complain("files", argv[1], error);
            return 1;
        }
    } else {
        strcpy(path, home_directory());
    }
    chdir("/"); /* so that the disk can be unmounted */
    gui_start("files");
    open_window(path);
    gui_run(&(struct application){ .update = look_at_directory });
    return 0;
}
