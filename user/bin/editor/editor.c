#include <gui.h>

#include "document.h"

#include "drivers/font.h"

/*
 * The text editor: editor [FILE]
 *
 * It has one file, or a new text without one, and each file gets a process of its own. Lines that
 * are too long for the window continue on the next row. The text itself is the business of
 * document.c.
 *
 * Other programs can change the file in the meantime. Then it is read again, unless there are
 * unsaved changes, which are more important. In that case the user gets to know, and is asked
 * before the file is replaced.
 */

#define COLUMNS 80
#define ROWS    25

#define EDGE          4 /* around the text */
#define STATUS_HEIGHT 22
#define EXTRA_WIDTH   (2 * EDGE + SCROLLBAR_WIDTH)
#define EXTRA_HEIGHT  (TOOLBAR_HEIGHT + 2 * EDGE + STATUS_HEIGHT)

#define NO_COLUMN (-1)

/* The panel to find and replace, which is between the text and the status. */
#define PANEL_HEIGHT       (4 * FONT_HEIGHT)
#define PANEL_ROW          30
#define PANEL_LABELS       92 /* the width of what is in front of the fields */
#define PANEL_BUTTON_WIDTH 84
#define PANEL_ITEM_HEIGHT  24

enum panel_button { BUTTON_NEXT, BUTTON_CLOSE, BUTTON_REPLACE, BUTTON_REPLACE_ALL, NO_BUTTON };

/* What gets the keys. */
enum focus { FOCUS_TEXT, FOCUS_WANTED, FOCUS_REPLACEMENT };

/* Enough of the contents of a file to know whether they are the same. */
struct contents {
    uint64_t length, checksum;
};

/* What has become of the file since it was read or saved here. */
enum file_state { FILE_SAME, FILE_CHANGED, FILE_GONE };

struct editor {
    struct window window;
    struct editor *next;
    int width, height; /* of the content */
    struct document document;
    char path[PATH_MAX]; /* empty for a new text */
    bool ends_with_return; /* lines end with "\r\n", as on Windows */

    size_t cursor, anchor; /* what is between them is selected */
    int column;            /* to which Up and Down go if the row is long enough, or NO_COLUMN */
    bool selecting;        /* with the mouse */
    struct scrollbar bar;  /* in rows */
    struct toolbar toolbar;

    char target[PATH_MAX]; /* what the question to the user is about */
    bool close_when_saved;

    struct contents known;        /* the file when it was read or saved */
    struct file_status looked_at; /* the file when we last had a look at the contents */
    enum file_state state;
    enum file_state found_state; /* the result of the last look, which may only be temporary */
    struct contents found;

    bool has_panel;
    enum focus focus;
    struct text_field wanted, replacement;
    enum panel_button used, pressed; /* where the mouse button went down, and if it is there */
    char notice[128]; /* what has just happened, for the status */

    /* What the desktop has been told. */
    bool known_as_modified;
    uint64_t known_file; /* its id, or 0 */
};

/* There only are two for the moment in which a file takes the place of an unused window. */
static struct editor *editors;

/* --- Places ---------------------------------------------------------------- */

static struct area text_area(const struct editor *editor)
{
    return (struct area){ 0, TOOLBAR_HEIGHT, editor->width - SCROLLBAR_WIDTH,
                          editor->height - TOOLBAR_HEIGHT - STATUS_HEIGHT -
                              (editor->has_panel ? PANEL_HEIGHT : 0) };
}

static struct area bar_area(const struct editor *editor)
{
    struct area text = text_area(editor);
    return (struct area){ text.width, text.y, SCROLLBAR_WIDTH, text.height };
}

static struct area status_area(const struct editor *editor)
{
    return (struct area){ 0, editor->height - STATUS_HEIGHT, editor->width, STATUS_HEIGHT };
}

/* A row of the panel, from `left` on, or from the right edge if that is negative. */
static struct area panel_item(const struct editor *editor, int row, int left, int width)
{
    return (struct area){ left < 0 ? editor->width + left : left,
                          editor->height - STATUS_HEIGHT - PANEL_HEIGHT + 6 + row * PANEL_ROW,
                          width, PANEL_ITEM_HEIGHT };
}

static struct area field_area(const struct editor *editor, enum focus field)
{
    return panel_item(editor, field == FOCUS_REPLACEMENT, PANEL_LABELS,
                      editor->width - PANEL_LABELS - 2 * PANEL_BUTTON_WIDTH - 22);
}

static struct area panel_button_area(const struct editor *editor, enum panel_button button)
{
    bool is_last = button == BUTTON_CLOSE || button == BUTTON_REPLACE_ALL;
    return panel_item(editor, button >= BUTTON_REPLACE,
                      is_last ? -PANEL_BUTTON_WIDTH - 8 : -2 * PANEL_BUTTON_WIDTH - 14,
                      PANEL_BUTTON_WIDTH);
}

/* The position in the text that is the closest one to a place in the window. */
static size_t position_at(const struct editor *editor, int x, int y)
{
    struct area text = text_area(editor);
    int row = editor->bar.position;
    y -= text.y + EDGE;
    row += y < 0 ? -1 : y / FONT_HEIGHT < editor->bar.visible ? y / FONT_HEIGHT
                                                              : editor->bar.visible;
    if (row < 0)
        return 0;
    if (row >= editor->document.row_count)
        return editor->document.length;
    x -= EDGE - FONT_WIDTH / 2;
    return document_at(&editor->document, row, x < 0 ? 0 : x / FONT_WIDTH);
}

/* --- What is shown --------------------------------------------------------- */

static const char *name_of(const struct editor *editor)
{
    return editor->path[0] ? base_name(editor->path) : "Untitled";
}

/* Whether something would be lost with the window. */
static bool is_modified(const struct editor *editor)
{
    return document_is_modified(&editor->document) || editor->state == FILE_GONE;
}

/* The text, the selection or the file has changed. */
static void update(struct editor *editor)
{
    char title[sizeof(editor->window.title)];
    snprintf(title, sizeof(title), "%s%s", is_modified(editor) ? "*" : "", name_of(editor));
    window_set_title(&editor->window, title);
    if (is_modified(editor) != editor->known_as_modified) {
        editor->known_as_modified = is_modified(editor);
        window_set_modified(&editor->window, editor->known_as_modified);
    }
    editor->bar.total = editor->document.row_count;
    scrollbar_move(&editor->bar, editor->bar.position);
    window_changed(&editor->window);
}

static void show_cursor(struct editor *editor)
{
    int row = document_row(&editor->document, editor->cursor);
    editor->bar.total = editor->document.row_count;
    if (row < editor->bar.position)
        scrollbar_move(&editor->bar, row);
    else if (row >= editor->bar.position + editor->bar.visible)
        scrollbar_move(&editor->bar, row - editor->bar.visible + 1);
    update(editor);
}

static void select_text(struct editor *editor, size_t anchor, size_t cursor)
{
    editor->anchor = anchor;
    editor->cursor = cursor;
    editor->column = NO_COLUMN;
    show_cursor(editor);
}

static size_t selection_start(const struct editor *editor)
{
    return editor->cursor < editor->anchor ? editor->cursor : editor->anchor;
}

static size_t selection_end(const struct editor *editor)
{
    return editor->cursor < editor->anchor ? editor->anchor : editor->cursor;
}

static void report(struct editor *editor, const char *subject, const char *what, int error)
{
    char name[128], message[256];
    shorten_text(&font_regular, subject, 280, name, sizeof(name));
    snprintf(message, sizeof(message), "%s %s: %s.", name, what, error_text(error));
    dialog_error(&editor->window, message);
}

/* --- Editing --------------------------------------------------------------- */

static void complain_about_size(struct editor *editor, int error)
{
    dialog_error(&editor->window, error == -EFBIG ? "The text would get larger than 4 MiB."
                                                  : "There is not enough memory for that.");
}

/* Put a text in the place of another one, and the cursor after it. */
static void replace(struct editor *editor, size_t start, size_t end, const char *text,
                    size_t length, enum change_kind kind)
{
    int error = document_replace(&editor->document, start, end - start, text, length, kind);
    if (error)
        complain_about_size(editor, error);
    else
        select_text(editor, start + length, start + length);
}

static void insert(struct editor *editor, const char *text, size_t length, enum change_kind kind)
{
    replace(editor, selection_start(editor), selection_end(editor), text, length, kind);
}

/* Delete what is selected, or else what is between the cursor and another position. */
static void erase(struct editor *editor, size_t other)
{
    if (editor->cursor != editor->anchor)
        insert(editor, NULL, 0, CHANGE_OTHER);
    else if (other < editor->cursor)
        replace(editor, other, editor->cursor, NULL, 0, CHANGE_ERASED);
    else
        replace(editor, editor->cursor, other, NULL, 0, CHANGE_ERASED);
}

static void finish_undo(struct editor *editor, int result, size_t start, size_t end)
{
    if (result < 0)
        complain_about_size(editor, result);
    else if (result == 1)
        select_text(editor, start, end);
}

static void undo(struct window *window)
{
    struct editor *editor = (struct editor *)window;
    size_t start = 0, end = 0;
    int result = document_undo(&editor->document, &start, &end);
    finish_undo(editor, result, start, end);
}

static void redo(struct window *window)
{
    struct editor *editor = (struct editor *)window;
    size_t start = 0, end = 0;
    int result = document_redo(&editor->document, &start, &end);
    finish_undo(editor, result, end, end);
}

static void select_all(struct window *window)
{
    struct editor *editor = (struct editor *)window;
    int position = editor->bar.position; /* there is no need to go to the end */
    select_text(editor, 0, editor->document.length);
    scrollbar_move(&editor->bar, position);
}

/* Returns false if there is nothing to copy, or that does not work. */
static bool copy_selection(struct editor *editor)
{
    size_t start = selection_start(editor), length = selection_end(editor) - start;
    if (length == 0)
        return false;
    int error = clipboard_set(CLIPBOARD_TEXT, editor->document.text + start, length);
    if (error)
        report(editor, "The text", "cannot be copied", error);
    return !error;
}

static void copy(struct window *window)
{
    copy_selection((struct editor *)window);
}

static void cut(struct window *window)
{
    struct editor *editor = (struct editor *)window;
    if (copy_selection(editor))
        insert(editor, NULL, 0, CHANGE_OTHER);
}

static void paste(struct window *window)
{
    size_t length;
    const char *text = clipboard_get(CLIPBOARD_TEXT, &length);
    if (text)
        insert((struct editor *)window, text, length, CHANGE_OTHER);
}

/* --- Moving the cursor ----------------------------------------------------- */

enum class {
    CLASS_BLANK,
    CLASS_LINE_END,
    CLASS_WORD,
    CLASS_OTHER,
};

static enum class class_at(const struct editor *editor, size_t at)
{
    char c = editor->document.text[at];
    if (c == '\n' || c == '\r')
        return CLASS_LINE_END;
    if (c == ' ' || c == '\t')
        return CLASS_BLANK;
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
        c & 0x80)
        return CLASS_WORD;
    return CLASS_OTHER;
}

/* The start of the next word, or the end of the line before it. */
static size_t next_word(const struct editor *editor, size_t at)
{
    size_t length = editor->document.length;
    if (at == length)
        return at;
    enum class class = class_at(editor, at);
    if (class == CLASS_LINE_END)
        return document_next(&editor->document, at);
    while (at < length && class_at(editor, at) == class)
        at++;
    while (at < length && class_at(editor, at) == CLASS_BLANK)
        at++;
    return at;
}

/* The start of this word, or of the one before it. */
static size_t previous_word(const struct editor *editor, size_t at)
{
    if (at > 0 && class_at(editor, at - 1) == CLASS_LINE_END)
        return document_previous(&editor->document, at);
    while (at > 0 && class_at(editor, at - 1) == CLASS_BLANK)
        at--;
    if (at == 0 || class_at(editor, at - 1) == CLASS_LINE_END)
        return at;
    enum class class = class_at(editor, at - 1);
    while (at > 0 && class_at(editor, at - 1) == class)
        at--;
    return at;
}

static void select_word(struct editor *editor, size_t at)
{
    size_t start = at, end = at, length = editor->document.length;
    if (at < length && class_at(editor, at) != CLASS_LINE_END) {
        enum class class = class_at(editor, at);
        while (start > 0 && class_at(editor, start - 1) == class)
            start--;
        while (end < length && class_at(editor, end) == class)
            end++;
    }
    select_text(editor, start, end);
}

static void move_to(struct editor *editor, size_t position, bool select)
{
    select_text(editor, select ? editor->anchor : position, position);
}

/* Go up or down, and stay in the same column as far as possible. */
static void move_rows(struct editor *editor, int count, bool select)
{
    const struct document *document = &editor->document;
    int row = document_row(document, editor->cursor) + count;
    int column = editor->column;
    if (column == NO_COLUMN)
        column = document_column(document, editor->cursor);
    if (row < 0)
        move_to(editor, 0, select);
    else if (row >= document->row_count)
        move_to(editor, document->length, select);
    else
        move_to(editor, document_at(document, row, column), select);
    editor->column = column;
}

static void move_page(struct editor *editor, int direction, bool select)
{
    int count = direction * (editor->bar.visible - 1);
    scrollbar_move(&editor->bar, editor->bar.position + count);
    move_rows(editor, count, select);
}

/* --- Finding and replacing ------------------------------------------------- */

static void fit_rows(struct editor *editor)
{
    editor->bar.visible = (text_area(editor).height - 2 * EDGE) / FONT_HEIGHT;
    scrollbar_move(&editor->bar, editor->bar.position);
}

static void clear_notice(struct editor *editor)
{
    if (!editor->notice[0])
        return;
    editor->notice[0] = '\0';
    window_area_changed(&editor->window, status_area(editor));
}

/* Say something about a text that has been searched for. */
static void set_notice(struct editor *editor, const char *format, const char *text)
{
    char shown[96];
    shorten_text(&font_regular, text, 160, shown, sizeof(shown));
    snprintf(editor->notice, sizeof(editor->notice), format, shown);
    window_changed(&editor->window);
}

static void find_next(struct window *window)
{
    struct editor *editor = (struct editor *)window;
    const char *wanted = editor->wanted.text;
    size_t from = selection_end(editor), found;
    if (editor->wanted.length == 0)
        return;
    if (!document_find(&editor->document, wanted, from, &found)) {
        set_notice(editor, "\"%s\" was not found.", wanted);
        return;
    }
    select_text(editor, found, found + strlen(wanted));
    if (found < from)
        set_notice(editor, "\"%s\" was found from the start on.", wanted);
}

/* Replace what has been found, and find the next one. */
static void replace_next(struct editor *editor)
{
    size_t start = selection_start(editor), length = selection_end(editor) - start;
    if (editor->wanted.length == 0)
        return;
    if (length == (size_t)editor->wanted.length &&
        document_matches(&editor->document, start, editor->wanted.text)) {
        size_t inserted = (size_t)editor->replacement.length;
        int error = document_replace(&editor->document, start, length, editor->replacement.text,
                                     inserted, CHANGE_OTHER);
        if (error) {
            complain_about_size(editor, error);
            return;
        }
        select_text(editor, start + inserted, start + inserted);
    }
    find_next(&editor->window);
}

static void replace_all(struct editor *editor)
{
    size_t position = editor->cursor;
    if (editor->wanted.length == 0)
        return;
    int count = document_replace_all(&editor->document, editor->wanted.text,
                                     editor->replacement.text, &position);
    if (count < 0) {
        complain_about_size(editor, count);
    } else if (count == 0) {
        set_notice(editor, "\"%s\" was not found.", editor->wanted.text);
    } else {
        select_text(editor, position, position);
        snprintf(editor->notice, sizeof(editor->notice), "Replaced %d time%s.", count,
                 count == 1 ? "" : "s");
    }
}

/* Show the panel. What is selected may be what the user wants to look for. */
static void open_panel(struct window *window)
{
    struct editor *editor = (struct editor *)window;
    char text[NAME_MAX + 1];
    size_t start = selection_start(editor), length = selection_end(editor) - start;
    bool is_usable = length > 0 && length < sizeof(text);
    for (size_t i = 0; is_usable && i < length; i++)
        is_usable = (uint8_t)editor->document.text[start + i] >= ' ';
    if (is_usable) {
        memcpy(text, editor->document.text + start, length);
        text[length] = '\0';
        field_set(&editor->wanted, text);
    }
    editor->wanted.selected = true;
    editor->focus = FOCUS_WANTED;
    if (!editor->has_panel) {
        editor->has_panel = true;
        fit_rows(editor);
        show_cursor(editor);
    }
    window_changed(window);
}

static void close_panel(struct editor *editor)
{
    editor->has_panel = false;
    editor->focus = FOCUS_TEXT;
    fit_rows(editor);
    window_changed(&editor->window);
}

static void use_panel_button(struct editor *editor, enum panel_button button)
{
    if (button == BUTTON_NEXT)
        find_next(&editor->window);
    else if (button == BUTTON_CLOSE)
        close_panel(editor);
    else if (button == BUTTON_REPLACE)
        replace_next(editor);
    else if (button == BUTTON_REPLACE_ALL)
        replace_all(editor);
}

/* Handle a key while one of the fields has the focus. Returns false if it is for the text. */
static bool panel_key(struct editor *editor, const struct key *key)
{
    bool is_first = editor->focus == FOCUS_WANTED;
    struct text_field *field = is_first ? &editor->wanted : &editor->replacement;
    size_t length = 0, available;
    const char *text;
    switch (key->code) {
    case KEY_ENTER:
        use_panel_button(editor, is_first ? BUTTON_NEXT : BUTTON_REPLACE);
        return true;
    case KEY_ESCAPE:
        close_panel(editor);
        return true;
    case '\t':
        editor->focus = is_first ? FOCUS_REPLACEMENT : FOCUS_WANTED;
        field = is_first ? &editor->replacement : &editor->wanted;
        field->selected = true;
        break;
    case CTRL('V'): /* only the first line fits in there */
        text = clipboard_get(CLIPBOARD_TEXT, &available);
        while (length < available && (uint8_t)text[length] >= ' ')
            length++;
        if (length > 0)
            field_insert(field, text, length);
        break;
    case CTRL('F'):
    case CTRL('G'):
    case CTRL('N'):
    case CTRL('O'):
    case CTRL('R'):
    case CTRL('S'):
    case CTRL('Y'):
    case CTRL('Z'):
        return false;
    default:
        field_key(field, key);
    }
    window_changed(&editor->window);
    return true;
}

/* Handle the pointer. Returns whether it was meant for the panel. */
static bool panel_pointer(struct editor *editor, const struct pointer *pointer)
{
    enum panel_button button = NO_BUTTON;
    for (enum panel_button i = BUTTON_NEXT; i < NO_BUTTON; i++) {
        if (area_contains(panel_button_area(editor, i), pointer->x, pointer->y))
            button = i;
    }
    bool is_left = pointer->button == BUTTON_LEFT;
    if (pointer->action == POINTER_PRESSED && is_left) {
        editor->used = button;
        for (enum focus i = FOCUS_WANTED; i <= FOCUS_REPLACEMENT; i++) {
            struct area area = field_area(editor, i);
            if (!area_contains(area, pointer->x, pointer->y))
                continue;
            editor->focus = i;
            field_pointer(i == FOCUS_WANTED ? &editor->wanted : &editor->replacement, area,
                          pointer);
            window_changed(&editor->window);
        }
    }
    enum panel_button pressed =
        pointer->held & BUTTON_LEFT && button == editor->used ? button : NO_BUTTON;
    if (pressed != editor->pressed)
        window_changed(&editor->window);
    editor->pressed = pressed;
    enum panel_button used = editor->used;
    if (pointer->action == POINTER_RELEASED && is_left) {
        editor->used = NO_BUTTON;
        if (used != NO_BUTTON && used == button)
            use_panel_button(editor, button);
    }
    int top = editor->height - STATUS_HEIGHT - PANEL_HEIGHT;
    return used != NO_BUTTON || (pointer->action == POINTER_PRESSED && pointer->y >= top);
}

/* --- Files ----------------------------------------------------------------- */

#define NO_CONTENTS ((struct contents){ 0, 0xCBF29CE484222325 })

static void add_contents(struct contents *contents, const char *text, size_t length)
{
    for (size_t i = 0; i < length; i++)
        contents->checksum = (contents->checksum ^ (uint8_t)text[i]) * 0x100000001B3;
    contents->length += length;
}

static bool is_same(struct contents a, struct contents b)
{
    return a.length == b.length && a.checksum == b.checksum;
}

/* Get the contents of a file, no matter how large it is. Returns 0 or an error. */
static int look_at_file(const char *path, struct contents *contents)
{
    static char buffer[64 * 1024];
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return fd;
    *contents = NO_CONTENTS;
    int64_t count;
    while ((count = read(fd, buffer, sizeof(buffer))) > 0) {
        add_contents(contents, buffer, (size_t)count);
        if (contents->length > DOCUMENT_MAX_SIZE)
            break; /* this cannot be ours */
    }
    close(fd);
    return count < 0 ? (int)count : 0;
}

/* Read a whole text file. Returns NULL and why, if that is not possible. The status is from before
 * that, so any later change can be noticed. */
static char *read_file(const char *path, size_t *length, struct file_status *result,
                       const char **problem)
{
    struct file_status status;
    int error = stat(path, &status);
    int fd = error ? error : open(path, O_RDONLY);
    *problem = error_text(fd);
    if (fd < 0)
        return NULL;
    char *text = NULL;
    if (status.type != INODE_FILE)
        *problem = "this is not a file";
    else if (status.size > DOCUMENT_MAX_SIZE)
        *problem = "the file is larger than 4 MiB";
    else if (!(text = malloc(status.size + 1)))
        *problem = error_text(ENOMEM);

    *length = 0;
    int64_t count = 1;
    while (text && *length < status.size &&
           (count = read(fd, text + *length, status.size - *length)) > 0)
        *length += (size_t)count;
    close(fd);
    bool is_text = true;
    for (size_t i = 0; text && i < *length; i++)
        is_text &= text[i] != '\0';
    if (count < 0)
        *problem = error_text((int)count);
    else if (!is_text)
        *problem = "this is not a text file";
    if (text && (count < 0 || !is_text)) {
        free(text);
        return NULL;
    }
    *result = status;
    return text;
}

/* Find a name in the same directory that is not used yet. */
static int find_free_path(const char *path, char result[PATH_MAX])
{
    int directory = (int)(base_name(path) - path);
    for (int number = 1; number < 1000; number++) {
        struct file_status status;
        if (snprintf(result, PATH_MAX, "%.*s.saving-%d", directory, path, number) >= PATH_MAX)
            return -ENAMETOOLONG;
        int error = stat(result, &status);
        if (error)
            return error == -ENOENT ? 0 : error;
    }
    return -EEXIST;
}

/* Write a file. The text goes to a new one at first, which then takes the place of the old one, so
 * that this is still there if the disk is full or fails. */
static int write_file(const char *path, const char *text, size_t length)
{
    char new_path[PATH_MAX];
    int error = find_free_path(path, new_path);
    if (error)
        return error;
    int fd = open(new_path, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0)
        return fd;
    error = write_all(fd, text, length);
    int close_error = close(fd);
    if (!error)
        error = close_error;
    if (!error)
        error = rename(new_path, path);
    if (error)
        remove(new_path);
    return error;
}

/* Say which file this is, whatever its path, so that nobody opens it a second time. */
static void get_identity(uint64_t file, char identity[IDENTITY_SIZE])
{
    snprintf(identity, IDENTITY_SIZE, "editor %lu", file);
}

static void update_identity(struct editor *editor)
{
    struct file_status status;
    uint64_t file = editor->path[0] && stat(editor->path, &status) == 0 ? status.id : 0;
    if (file == editor->known_file)
        return;
    char identity[IDENTITY_SIZE] = "";
    if (file)
        get_identity(file, identity);
    window_set_identity(&editor->window, identity);
    editor->known_file = file;
}

/* Bring the editor to the top that has a file already. Returns whether there is one. */
static bool show_editor(const char *path)
{
    struct file_status status;
    char identity[IDENTITY_SIZE];
    if (stat(path, &status) != 0)
        return false;
    get_identity(status.id, identity);
    return show_window(identity);
}

/* Save the text to the target. */
static void save_to_target(struct window *window, const char *input)
{
    (void)input;
    struct editor *editor = (struct editor *)window;
    int error = write_file(editor->target, editor->document.text, editor->document.length);
    if (error) {
        report(editor, base_name(editor->target), "cannot be saved", error);
        return;
    }
    strcpy(editor->path, editor->target);
    document_saved(&editor->document);
    editor->known = NO_CONTENTS;
    add_contents(&editor->known, editor->document.text, editor->document.length);
    editor->looked_at = (struct file_status){ 0 };
    editor->state = editor->found_state = FILE_SAME;
    update_identity(editor);
    if (editor->close_when_saved)
        window_close(window);
    else
        update(editor);
}

/* Whether the file has other contents than what was read or saved here. This is not only known from
 * the last look, as it may have happened since. */
static bool has_other_contents(const struct editor *editor)
{
    struct file_status status;
    struct contents contents;
    if (stat(editor->path, &status) != 0 || status.type != INODE_FILE)
        return false;
    if (status.id == editor->looked_at.id && status.version == editor->looked_at.version)
        return editor->state == FILE_CHANGED;
    return look_at_file(editor->path, &contents) == 0 && !is_same(contents, editor->known);
}

/* Save to the target, which is the file that is open. */
static void save_to_same_file(struct editor *editor)
{
    if (!has_other_contents(editor)) {
        save_to_target(&editor->window, NULL);
        return;
    }
    char name[128], message[256];
    shorten_text(&font_regular, name_of(editor), 280, name, sizeof(name));
    snprintf(message, sizeof(message), "Another program has changed \"%s\" in the meantime. "
             "Replace it with your text?", name);
    dialog_ask(&editor->window, "Save", message, NULL, "Replace", save_to_target);
}

/* Get the path that the user means, which can start at the directory of the file, or for a new text,
 * at the home directory. Returns 0 or an error. */
static int find_path(const struct editor *editor, const char *input, char path[PATH_MAX])
{
    int directory = editor->path[0] ? (int)(base_name(editor->path) - editor->path) : 0;
    const char *home = home_directory();
    int length = 0;
    if (input[0] == '/')
        snprintf(path, PATH_MAX, "%s", input); /* what can be typed is shorter */
    else if (directory)
        length = snprintf(path, PATH_MAX, "%.*s%s", directory, editor->path, input);
    else
        length = snprintf(path, PATH_MAX, "%s%s%s", home, home[1] ? "/" : "", input);
    return length >= PATH_MAX ? -ENAMETOOLONG : 0;
}

static void save_as(struct window *window, const char *input)
{
    struct editor *editor = (struct editor *)window;
    struct file_status target, current;
    int error = find_path(editor, input, editor->target);
    if (!error && editor->target[strlen(editor->target) - 1] == '/')
        error = -EISDIR;
    bool exists = !error && stat(editor->target, &target) == 0;
    bool is_same_file = exists && editor->path[0] && stat(editor->path, &current) == 0 &&
                        current.id == target.id;
    if (exists && target.type != INODE_FILE)
        error = target.type == INODE_DIRECTORY ? -EISDIR : -EINVAL;
    if (error) {
        report(editor, input, "cannot be saved", error);
    } else if (is_same_file) {
        save_to_same_file(editor);
    } else if (exists) {
        char name[128], message[256];
        shorten_text(&font_regular, base_name(editor->target), 280, name, sizeof(name));
        snprintf(message, sizeof(message), "There already is a file \"%s\". Replace it?", name);
        dialog_ask(window, "Save As", message, NULL, "Replace", save_to_target);
    } else {
        save_to_target(window, NULL);
    }
}

static void ask_for_path(struct editor *editor)
{
    /* A path can be too long for the field, but the name alone means the same file. */
    char suggested[PATH_MAX];
    find_path(editor, "untitled.txt", suggested); /* for a new text */
    const char *path = editor->path[0] ? editor->path : suggested;
    dialog_ask(&editor->window, "Save As", "Path of the file to save:",
               strlen(path) > NAME_MAX ? base_name(path) : path, "Save", save_as);
}

static void start_saving(struct editor *editor, bool close_when_saved)
{
    editor->close_when_saved = close_when_saved;
    if (editor->path[0]) {
        strcpy(editor->target, editor->path);
        save_to_same_file(editor);
    } else {
        ask_for_path(editor);
    }
}

static void save(struct window *window)
{
    start_saving((struct editor *)window, false);
}

static void save_elsewhere(struct window *window)
{
    struct editor *editor = (struct editor *)window;
    editor->close_when_saved = false;
    ask_for_path(editor);
}

static void complain_about_file(struct window *owner, const char *path, const char *problem)
{
    char name[128], message[256];
    shorten_text(&font_regular, path ? base_name(path) : "A new text", 280, name, sizeof(name));
    snprintf(message, sizeof(message), "%s cannot be opened: %s.", name, problem);
    dialog_error(owner, message);
}

static void open_new(struct window *window)
{
    char *const arguments[] = { "editor", NULL };
    launch(window, arguments);
}

static bool open_window(struct window *owner, const char *path);

static void open_path(struct window *window, const char *input)
{
    struct editor *editor = (struct editor *)window;
    char path[PATH_MAX];
    int error = find_path(editor, input, path);
    if (error) {
        report(editor, input, "cannot be opened", error);
        return;
    }
    /* An empty window is not needed any more. */
    bool is_unused = !editor->path[0] && editor->document.length == 0 &&
                     !document_is_modified(&editor->document);
    if (is_unused) {
        if (show_editor(path) || open_window(window, path))
            window_close(window);
        return;
    }
    size_t length;
    struct file_status status;
    const char *problem;
    char *text = read_file(path, &length, &status, &problem);
    if (!text) { /* the user gets to know here instead of there */
        complain_about_file(window, path, problem);
        return;
    }
    free(text);
    char *const arguments[] = { "editor", path, NULL };
    launch(window, arguments);
}

static void ask_what_to_open(struct window *window)
{
    const struct editor *editor = (const struct editor *)window;
    char directory[NAME_MAX + 1] = "/";
    int length = (int)(base_name(editor->path) - editor->path);
    if (length > 0 && length <= NAME_MAX)
        snprintf(directory, sizeof(directory), "%.*s", length, editor->path);
    dialog_ask(window, "Open", "Path of the file to open:", directory, "Open", open_path);
}

/* --- Changes by others ----------------------------------------------------- */

static void use_line_ends(struct editor *editor)
{
    const struct document *document = &editor->document;
    size_t at = 0;
    while (at < document->length && document->text[at] != '\n')
        at++;
    editor->ends_with_return = at > 0 && at < document->length && document->text[at - 1] == '\r';
}

/* Where a position is after something else has been put in the place of a part of the text. */
static size_t position_after(const struct document *document, size_t position, size_t at,
                             size_t removed, size_t inserted)
{
    if (position >= at + removed)
        position = position - removed + inserted;
    else if (position > at)
        position = at;
    /* Not in the middle of a character. */
    return position < document->length
               ? document_previous(document, document_next(document, position))
               : position;
}

/* Put what is in the file in the place of the text, as a change that can be undone. Returns false
 * and why, if that is not possible. */
static bool read_again(struct editor *editor, const char **problem)
{
    struct document *document = &editor->document;
    struct file_status status;
    size_t length;
    char *text = read_file(editor->path, &length, &status, problem);
    if (!text)
        return false;

    /* Only replace what is different, so that everything else stays where it is. */
    size_t start = 0, end = 0;
    size_t shorter = length < document->length ? length : document->length;
    while (start < shorter && text[start] == document->text[start])
        start++;
    while (end < shorter - start &&
           text[length - end - 1] == document->text[document->length - end - 1])
        end++;
    size_t removed = document->length - start - end, inserted = length - start - end;
    size_t first = document_row_start(document, editor->bar.position);
    int error = document_replace(document, start, removed, text + start, inserted, CHANGE_OTHER);
    if (error) {
        *problem = error_text(error);
        free(text);
        return false;
    }
    document_saved(document);
    editor->known = NO_CONTENTS;
    add_contents(&editor->known, text, length);
    free(text);
    editor->looked_at = status;
    editor->state = editor->found_state = FILE_SAME;
    use_line_ends(editor);

    editor->cursor = position_after(document, editor->cursor, start, removed, inserted);
    editor->anchor = position_after(document, editor->anchor, start, removed, inserted);
    editor->column = NO_COLUMN;
    first = position_after(document, first, start, removed, inserted);
    editor->bar.total = document->row_count;
    scrollbar_move(&editor->bar, document_row(document, first));
    update(editor);
    return true;
}

static void read_file_again(struct window *window)
{
    struct editor *editor = (struct editor *)window;
    const char *problem;
    if (!editor->path[0])
        return;
    bool was_modified = is_modified(editor);
    if (read_again(editor, &problem)) {
        strcpy(editor->notice, was_modified
                                   ? "The file was read again. Ctrl-Z brings your text back."
                                   : "The file was read again.");
        return;
    }
    char name[128], message[256];
    shorten_text(&font_regular, name_of(editor), 280, name, sizeof(name));
    snprintf(message, sizeof(message), "%s cannot be read again: %s.", name, problem);
    dialog_error(window, message);
}

/* Find out whether the file is still what it was. */
static void look_for_changes(struct editor *editor)
{
    struct file_status status = { 0 };
    struct contents contents = NO_CONTENTS;
    enum file_state state = FILE_SAME;
    int error = stat(editor->path, &status);
    if (error == -ENOENT || error == -ENOTDIR || (!error && status.type != INODE_FILE)) {
        state = FILE_GONE;
        status = (struct file_status){ 0 };
    } else if (error || (status.id == editor->looked_at.id &&
                         status.version == editor->looked_at.version) ||
               look_at_file(editor->path, &contents) != 0) {
        return;
    } else if (!is_same(contents, editor->known)) {
        state = FILE_CHANGED;
    }

    /* Another program may just be writing it, so wait until it has been like this twice. */
    bool is_final = state == FILE_SAME ||
                    (state == editor->found_state && is_same(contents, editor->found));
    editor->found_state = state;
    editor->found = contents;
    if (!is_final)
        return;
    editor->looked_at = status;
    const char *problem;
    if (state == FILE_CHANGED && !document_is_modified(&editor->document) &&
        read_again(editor, &problem)) {
        strcpy(editor->notice, "Another program has changed the file, so it was read again.");
    } else if (state != editor->state) {
        editor->state = state;
        editor->notice[0] = '\0'; /* this is more important */
        update(editor);
    }
}

static void look_at_files(void)
{
    for (struct editor *editor = editors; editor; editor = editor->next) {
        update_identity(editor);
        if (editor->path[0] && !editor->selecting)
            look_for_changes(editor);
    }
}

/* --- Tool bar and menu ----------------------------------------------------- */

static bool can_undo(const struct window *window)
{
    return ((const struct editor *)window)->document.done;
}

static bool can_redo(const struct window *window)
{
    return ((const struct editor *)window)->document.undone;
}

static bool has_selection(const struct window *window)
{
    const struct editor *editor = (const struct editor *)window;
    return editor->cursor != editor->anchor;
}

static bool can_paste(const struct window *window)
{
    (void)window;
    size_t length;
    return clipboard_get(CLIPBOARD_TEXT, &length);
}

static bool has_file(const struct window *window)
{
    return ((const struct editor *)window)->path[0];
}

static const struct tool tools[] = {
    { ICON_NEW, "Start a new text in another window (Ctrl-N)", open_new, NULL, false },
    { ICON_OPEN, "Open a file (Ctrl-O)", ask_what_to_open, NULL, false },
    { ICON_SAVE, "Save the text (Ctrl-S)", save, NULL, false },
    { ICON_SAVE_AS, "Save the text to another file", save_elsewhere, NULL, false },
    { ICON_UNDO, "Undo the last change (Ctrl-Z)", undo, can_undo, true },
    { ICON_REDO, "Do again what has been undone (Ctrl-Y)", redo, can_redo, false },
    { ICON_CUT, "Move the selected text to where you paste it (Ctrl-X)", cut, has_selection, true },
    { ICON_COPY, "Copy the selected text to where you paste it (Ctrl-C)", copy, has_selection,
      false },
    { ICON_PASTE, "Insert what has been cut or copied (Ctrl-V)", paste, can_paste, false },
    { ICON_FIND, "Find and replace a text (Ctrl-F), or find the next one (Ctrl-G)", open_panel,
      NULL, true },
};

static void open_menu(struct editor *editor, int x, int y)
{
    const struct window *window = &editor->window;
    const struct menu_item items[] = {
        { "Undo", ICON_COUNT, undo, !can_undo(window), false },
        { "Redo", ICON_COUNT, redo, !can_redo(window), false },
        { "Cut", ICON_CUT, cut, !has_selection(window), true },
        { "Copy", ICON_COPY, copy, !has_selection(window), false },
        { "Paste", ICON_PASTE, paste, !can_paste(window), false },
        { "Select All", ICON_COUNT, select_all, editor->document.length == 0, true },
        { "Find and Replace", ICON_COUNT, open_panel, false, false },
        { "Read File Again", ICON_COUNT, read_file_again, !has_file(window), true },
    };
    window_menu(&editor->window, x, y, items, sizeof(items) / sizeof(items[0]));
}

/* --- Drawing --------------------------------------------------------------- */

static void draw_status(struct editor *editor)
{
    struct area area = status_area(editor);
    const char *help = toolbar_help(&editor->toolbar);
    char text[256], shown[sizeof(text) + 4];
    if (help) {
        snprintf(text, sizeof(text), "%s", help);
    } else {
        /* Unlike the rows, this does not depend on the width of the window. */
        const char *contents = editor->document.text;
        size_t start = editor->cursor;
        while (start > 0 && contents[start - 1] != '\n')
            start--;
        int column = 0;
        for (; start < editor->cursor; start++)
            column = document_advance(contents[start], column);
        const char *notice =
            editor->notice[0]             ? editor->notice
            : editor->state == FILE_GONE  ? "The file is not there any more. Ctrl-S saves it again."
            : editor->state == FILE_CHANGED
                ? "Another program has changed the file. Ctrl-R reads it again."
                : "";
        snprintf(text, sizeof(text), "Line %d, column %d%s%s",
                 document_line(&editor->document, editor->cursor) + 1, column + 1,
                 notice[0] ? "  -  " : "", notice);
    }
    shorten_text(&font_regular, text, area.width - 16, shown, sizeof(shown));
    draw_sunken(area.x + 1, area.y + 2, area.width - 2, area.height - 3);
    draw_text(&font_regular, area.x + 7, area.y + 4, shown, strlen(shown), COLOUR_TEXT);
}

static void draw_row(const struct editor *editor, int row, int y)
{
    const struct document *document = &editor->document;
    size_t selected_from = selection_start(editor), selected_to = selection_end(editor);
    size_t at = document_row_start(document, row);
    size_t end = row + 1 < document->row_count ? document_row_start(document, row + 1)
                                               : document->length;
    int column = 0;
    for (; at < end; at++) {
        char c = document->text[at];
        int next = document_advance(c, column), x = EDGE + column * FONT_WIDTH;
        bool selected = at >= selected_from && at < selected_to;
        uint32_t background = selected ? COLOUR_SELECTION : COLOUR_PAPER;
        if (c == '\n' && selected) /* show that the end of the line is selected, too */
            fill(x, y, FONT_WIDTH / 2, FONT_HEIGHT, background);
        else if (c == '\t')
            fill(x, y, (next - column) * FONT_WIDTH, FONT_HEIGHT, background);
        else if (next != column)
            draw_character(x, y, c, selected ? COLOUR_SELECTED : COLOUR_TEXT, background);
        column = next;
    }
}

static void draw_text_area(const struct editor *editor)
{
    const struct document *document = &editor->document;
    struct area area = text_area(editor);
    fill(area.x, area.y, area.width, area.height, COLOUR_PAPER);
    draw_sunken(area.x, area.y, area.width, area.height);
    draw_only((struct area){ area.x + 1, area.y + 1, area.width - 2, area.height - 2 });
    for (int i = 0; i < editor->bar.visible; i++) {
        int row = editor->bar.position + i, y = area.y + EDGE + i * FONT_HEIGHT;
        struct area drawn = { area.x, y, area.width, FONT_HEIGHT };
        if (row < document->row_count && area_intersect(drawn, drawn_area()).width > 0)
            draw_row(editor, row, y);
    }

    int row = document_row(document, editor->cursor) - editor->bar.position;
    int column = document_column(document, editor->cursor);
    if (column > document->columns) /* after a blank at the end of a full row */
        column = document->columns;
    if (row >= 0 && row < editor->bar.visible)
        fill(EDGE + column * FONT_WIDTH - 1, area.y + EDGE + row * FONT_HEIGHT, 2, FONT_HEIGHT,
             window_is_active(&editor->window) && editor->focus == FOCUS_TEXT ? COLOUR_TEXT
                                                                              : COLOUR_SHADE);
}

static void draw_panel(const struct editor *editor)
{
    static const char *const buttons[] = { "Find Next", "Close", "Replace", "Replace All" };
    static const char *const labels[] = { "Find:", "Replace with:" };
    for (enum panel_button i = BUTTON_NEXT; i < NO_BUTTON; i++) {
        bool is_default = i == (editor->focus == FOCUS_WANTED        ? BUTTON_NEXT
                                : editor->focus == FOCUS_REPLACEMENT ? BUTTON_REPLACE
                                                                     : NO_BUTTON);
        button_draw(panel_button_area(editor, i), buttons[i], is_default, editor->pressed == i,
                    i == BUTTON_CLOSE || editor->wanted.length > 0);
    }
    for (enum focus i = FOCUS_WANTED; i <= FOCUS_REPLACEMENT; i++) {
        const char *label = labels[i - FOCUS_WANTED];
        struct area area = field_area(editor, i);
        draw_text(&font_regular, 8, area.y + 5, label, strlen(label), COLOUR_TEXT);
        field_draw(i == FOCUS_WANTED ? &editor->wanted : &editor->replacement, area,
                   editor->focus == i);
    }
}

static void draw(struct window *window, int width, int height)
{
    struct editor *editor = (struct editor *)window;
    fill(0, 0, width, height, COLOUR_FACE);
    toolbar_draw(&editor->toolbar, window);
    draw_status(editor);
    if (editor->has_panel)
        draw_panel(editor);
    scrollbar_draw(&editor->bar, bar_area(editor));
    draw_text_area(editor); /* the last one, as nothing can be drawn beside it afterwards */
}

/* --- Input ----------------------------------------------------------------- */

static void handle_key(struct window *window, const struct key *key)
{
    struct editor *editor = (struct editor *)window;
    const struct document *document = &editor->document;
    size_t cursor = editor->cursor;
    bool select = key->shift, stop = !select && has_selection(window);
    int row = document_row(document, cursor);
    if (editor->selecting)
        return; /* the mouse is just being used for that */
    clear_notice(editor);
    if (editor->focus != FOCUS_TEXT && panel_key(editor, key))
        return;

    switch (key->code) {
    case KEY_LEFT:
        move_to(editor, key->ctrl ? previous_word(editor, cursor)
                        : stop    ? selection_start(editor)
                                  : document_previous(document, cursor), select);
        break;
    case KEY_RIGHT:
        move_to(editor, key->ctrl ? next_word(editor, cursor)
                        : stop    ? selection_end(editor)
                                  : document_next(document, cursor), select);
        break;
    case KEY_UP:
        move_rows(editor, -1, select);
        break;
    case KEY_DOWN:
        move_rows(editor, 1, select);
        break;
    case KEY_PAGE_UP:
        move_page(editor, -1, select);
        break;
    case KEY_PAGE_DOWN:
        move_page(editor, 1, select);
        break;
    case KEY_HOME:
        move_to(editor, key->ctrl ? 0 : document_row_start(document, row), select);
        break;
    case KEY_END:
        move_to(editor, key->ctrl ? document->length : document_row_end(document, row), select);
        break;
    case KEY_ESCAPE:
        move_to(editor, cursor, false);
        break;
    case KEY_BACKSPACE:
        erase(editor, document_previous(document, cursor));
        break;
    case KEY_DELETE:
        erase(editor, key->ctrl ? next_word(editor, cursor) : document_next(document, cursor));
        break;
    case KEY_ENTER:
        insert(editor, editor->ends_with_return ? "\r\n" : "\n", editor->ends_with_return ? 2 : 1,
               CHANGE_TYPED);
        break;
    case CTRL('A'): select_all(window); break;
    case CTRL('C'): copy(window); break;
    case CTRL('F'): open_panel(window); break;
    case CTRL('G'): editor->wanted.length ? find_next(window) : open_panel(window); break;
    case CTRL('N'): open_new(window); break;
    case CTRL('O'): ask_what_to_open(window); break;
    case CTRL('R'): read_file_again(window); break;
    case CTRL('S'): save(window); break;
    case CTRL('V'): paste(window); break;
    case CTRL('X'): cut(window); break;
    case CTRL('Y'): redo(window); break;
    case CTRL('Z'): undo(window); break;
    default:
        if (key->code == '\t' || (key->code >= ' ' && key->code <= '~'))
            insert(editor, &(char){ (char)key->code }, 1, CHANGE_TYPED);
    }
}

static void press(struct editor *editor, const struct pointer *pointer)
{
    size_t position = position_at(editor, pointer->x, pointer->y);
    editor->focus = FOCUS_TEXT;
    window_changed(&editor->window);
    if (pointer->button == BUTTON_RIGHT) {
        if (position < selection_start(editor) || position > selection_end(editor))
            move_to(editor, position, false);
        open_menu(editor, pointer->x, pointer->y);
    } else if (pointer->button == BUTTON_LEFT && pointer->twice) {
        /* The character below the pointer, and not the closest gap between two. */
        select_word(editor, position_at(editor, pointer->x - FONT_WIDTH / 2, pointer->y));
    } else if (pointer->button == BUTTON_LEFT) {
        move_to(editor, position, false);
        editor->selecting = true;
    }
}

static void handle_pointer(struct window *window, const struct pointer *pointer)
{
    struct editor *editor = (struct editor *)window;
    if (pointer->action == POINTER_PRESSED)
        clear_notice(editor);
    if (editor->selecting) {
        /* Beyond the edge this goes on by a row each time. */
        if (pointer->action == POINTER_MOVED)
            move_to(editor, position_at(editor, pointer->x, pointer->y), true);
        else if (pointer->action == POINTER_RELEASED && pointer->button == BUTTON_LEFT)
            editor->selecting = false;
        return;
    }
    if (!editor->bar.dragging &&
        toolbar_pointer(&editor->toolbar, window, pointer, status_area(editor)))
        return;
    if (editor->has_panel && !editor->bar.dragging && panel_pointer(editor, pointer))
        return;
    if (pointer->action == POINTER_LEFT)
        return;
    int before = editor->bar.position;
    if (scrollbar_pointer(&editor->bar, bar_area(editor), pointer)) {
        if (editor->bar.position != before)
            window_changed(window);
    } else if (pointer->action == POINTER_PRESSED &&
               area_contains(text_area(editor), pointer->x, pointer->y)) {
        press(editor, pointer);
    }
}

/* --- Windows --------------------------------------------------------------- */

static void resized(struct window *window, int width, int height)
{
    struct editor *editor = (struct editor *)window;
    size_t first = document_row_start(&editor->document, editor->bar.position);
    editor->width = width;
    editor->height = height;
    fit_rows(editor);
    /* Without enough memory the rows keep their old width. */
    document_set_columns(&editor->document, (width - EXTRA_WIDTH) / FONT_WIDTH);
    editor->bar.total = editor->document.row_count;
    scrollbar_move(&editor->bar, document_row(&editor->document, first));
    editor->column = NO_COLUMN;
}

static void answer_closing(struct window *window, bool save_first)
{
    if (save_first)
        start_saving((struct editor *)window, true);
    else
        window_close(window);
}

static bool closing(struct window *window)
{
    const struct editor *editor = (const struct editor *)window;
    if (!is_modified(editor))
        return true;
    char name[128], message[256];
    shorten_text(&font_regular, name_of(editor), 280, name, sizeof(name));
    snprintf(message, sizeof(message),
             editor->state == FILE_GONE
                 ? "The file \"%s\" is not there any more. Save it again before closing it?"
                 : "Save the changes to \"%s\" before closing it?", name);
    dialog_ask_to_save(window, message, answer_closing);
    return false;
}

static void closed(struct window *window)
{
    struct editor *editor = (struct editor *)window;
    struct editor **link = &editors;
    while (*link != editor)
        link = &(*link)->next;
    *link = editor->next;
    document_free(&editor->document);
    free(editor);
}

static const struct window_type type = {
    .draw = draw,
    .key = handle_key,
    .pointer = handle_pointer,
    .resized = resized,
    .closing = closing,
    .closed = closed,
    .min_width = 44 * FONT_WIDTH + EXTRA_WIDTH, /* the tool bar has to fit */
    .min_height = 7 * FONT_HEIGHT + EXTRA_HEIGHT, /* and the panel, with some text above it */
    .step_x = FONT_WIDTH,
    .step_y = FONT_HEIGHT,
};

/* Open a text file, or a new text without a path. Problems are reported to the owner. Returns
 * whether it worked. */
static bool open_window(struct window *owner, const char *path)
{
    struct editor *editor = NULL;
    const char *problem;
    char *text = NULL;
    size_t length = 0;
    struct file_status status = { 0 };
    if (!path || (text = read_file(path, &length, &status, &problem))) {
        editor = malloc(sizeof(*editor));
        problem = error_text(ENOMEM);
    }
    if (editor) {
        memset(editor, 0, sizeof(*editor));
        if (document_init(&editor->document, text, length, COLUMNS) != 0) {
            free(editor);
            editor = NULL;
        }
    }
    if (!editor) {
        free(text);
        complain_about_file(owner, path, problem);
        return false;
    }

    use_line_ends(editor);
    editor->looked_at = status;
    editor->known = NO_CONTENTS;
    add_contents(&editor->known, text, length);
    editor->used = editor->pressed = NO_BUTTON;
    snprintf(editor->path, sizeof(editor->path), "%s", path ? path : "");
    editor->column = NO_COLUMN;
    editor->bar.total = editor->document.row_count;
    editor->bar.visible = ROWS;
    editor->width = COLUMNS * FONT_WIDTH + EXTRA_WIDTH;
    editor->height = ROWS * FONT_HEIGHT + EXTRA_HEIGHT;
    toolbar_init(&editor->toolbar, tools, sizeof(tools) / sizeof(tools[0]));
    editor->next = editors;
    editors = editor;
    window_open(&editor->window, &type, editor->width, editor->height, name_of(editor), NULL);
    update_identity(editor);
    return true;
}

int main(int argc, char **argv)
{
    char path[PATH_MAX], directory[PATH_MAX];
    if (argc > 2) {
        fdprintf(STDERR, "usage: editor [FILE]\n");
        return 2;
    }
    if (argc == 2) {
        bool is_absolute = argv[1][0] == '/';
        int error = is_absolute ? 0 : getcwd(directory, sizeof(directory));
        if (error >= 0 && snprintf(path, sizeof(path), "%s%s%s", is_absolute ? "" : directory,
                                   is_absolute ? "" : "/", argv[1]) >= PATH_MAX)
            error = -ENAMETOOLONG;
        if (error < 0) {
            complain("editor", argv[1], error);
            return 1;
        }
        chdir("/"); /* so that the disk can be unmounted, as nothing stays open */
    }
    gui_start("editor");
    if (argc == 2 && show_editor(path))
        return 0;
    open_window(NULL, argc == 2 ? path : NULL);
    gui_run(&(struct application){ .update = look_at_files });
    return 0;
}
