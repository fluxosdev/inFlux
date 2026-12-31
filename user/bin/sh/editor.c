#include "sh.h"

/*
 * The command line editor. After every key it prints the prompt and the line again, in one
 * piece, over what was there before. Both can take up several rows of the screen.
 */

#define CTRL(letter) ((letter) & 0x1F)

enum key {
    KEY_ERROR = -1,
    KEY_NONE = 256, /* one without a function here */
    KEY_UP,
    KEY_DOWN,
    KEY_LEFT,
    KEY_RIGHT,
    KEY_HOME,
    KEY_END,
    KEY_DELETE,
};

static const struct prompt *prompt;
static int columns; /* of the screen */

static char *line;
static int length, cursor;
static int cursor_row; /* on the screen, relative to the start of the prompt */

static int history_age; /* of the line being shown; 0 is the new one */
static char new_line[LINE_SIZE];

static char removed[LINE_SIZE]; /* by the last command that cuts, for Ctrl-Y */

/* --- Keys ------------------------------------------------------------------ */

/* Read no more than needed: what is typed ahead can be for the program started next. */
static int read_character(void)
{
    char c;
    return read(STDIN, &c, 1) == 1 ? (unsigned char)c : KEY_ERROR;
}

static int read_key(void)
{
    int c = read_character();
    if (c != '\e')
        return c;
    c = read_character();
    if (c != '[')
        return c == KEY_ERROR ? KEY_ERROR : KEY_NONE;

    int number = 0;
    while ((c = read_character()) >= '0' && c <= '9')
        number = (number * 10 + c - '0') % 100;
    if (c == ';') { /* Shift or Ctrl, which make no difference here */
        while ((c = read_character()) >= '0' && c <= '9')
            continue;
    }
    switch (c) {
    case KEY_ERROR: return KEY_ERROR;
    case 'A': return KEY_UP;
    case 'B': return KEY_DOWN;
    case 'C': return KEY_RIGHT;
    case 'D': return KEY_LEFT;
    case 'H': return KEY_HOME;
    case 'F': return KEY_END;
    case '~': return number == 3 ? KEY_DELETE : KEY_NONE;
    default:  return KEY_NONE;
    }
}

/* --- Display --------------------------------------------------------------- */

static char output[sizeof(((struct prompt *)0)->text) + LINE_SIZE + 64];
static size_t output_length;

#define PRINT(...) \
    (output_length += (size_t)snprintf(output + output_length, sizeof(output) - output_length, \
                                       __VA_ARGS__))

static void flush(void)
{
    write_all(STDOUT, output, output_length);
    output_length = 0;
}

/* The window of a terminal can get another size at any time. Returns false if the input is not a
 * console. */
static bool get_columns(void)
{
    struct console_info console;
    if (console_info(STDIN, &console) != 0)
        return false;
    columns = console.columns;
    return true;
}

/* Print everything and put the cursor at its place, given that it is in `cursor_row`. */
static void redraw(void)
{
    get_columns();
    if (cursor_row > 0)
        PRINT("\e[%dA", cursor_row);
    PRINT("\r%s%.*s", prompt->text, length, line);

    int end = prompt->width + length;
    if (end > 0 && end % columns == 0)
        PRINT("\n"); /* the cursor does not leave a full row by itself */
    PRINT("\e[J");

    int position = prompt->width + cursor;
    cursor_row = position / columns;
    if (end / columns > cursor_row)
        PRINT("\e[%dA", end / columns - cursor_row);
    PRINT("\r");
    if (position % columns > 0)
        PRINT("\e[%dC", position % columns);
    flush();
}

/* Leave the line, for output that is to come after it. */
static void leave(const char *mark)
{
    cursor = length;
    redraw();
    PRINT("%s\n", mark);
    flush();
}

/* --- Changes --------------------------------------------------------------- */

static void insert(const char *text, int count)
{
    if (count > LINE_SIZE - 1 - length)
        return;
    memmove(line + cursor + count, line + cursor, (size_t)(length - cursor));
    memcpy(line + cursor, text, (size_t)count);
    length += count;
    cursor += count;
}

/* Remove [from, to). */
static void cut(int from, int to)
{
    memmove(line + from, line + to, (size_t)(length - to));
    length -= to - from;
    cursor = from;
}

/* The same, keeping the text for Ctrl-Y. */
static void cut_and_keep(int from, int to)
{
    if (from == to)
        return;
    memcpy(removed, line + from, (size_t)(to - from));
    removed[to - from] = '\0';
    cut(from, to);
}

static int start_of_word(void)
{
    int start = cursor;
    while (start > 0 && line[start - 1] == ' ')
        start--;
    while (start > 0 && line[start - 1] != ' ')
        start--;
    return start;
}

static void show_history(int age)
{
    const char *text = age == 0 ? new_line : history_get(age);
    if (age < 0 || !text)
        return;
    if (history_age == 0) {
        memcpy(new_line, line, (size_t)length);
        new_line[length] = '\0';
    }
    history_age = age;
    length = cursor = (int)strlen(text);
    memcpy(line, text, (size_t)length);
}

/* Handle all keys that do not end the editing. */
static void handle_key(int key)
{
    switch (key) {
    case KEY_LEFT:
    case CTRL('B'):
        cursor -= cursor > 0;
        break;
    case KEY_RIGHT:
    case CTRL('F'):
        cursor += cursor < length;
        break;
    case KEY_HOME:
    case CTRL('A'):
        cursor = 0;
        break;
    case KEY_END:
    case CTRL('E'):
        cursor = length;
        break;
    case KEY_UP:
    case CTRL('P'):
        show_history(history_age + 1);
        break;
    case KEY_DOWN:
    case CTRL('N'):
        show_history(history_age - 1);
        break;
    case '\b':
        if (cursor > 0)
            cut(cursor - 1, cursor);
        break;
    case KEY_DELETE:
    case CTRL('D'):
        if (cursor < length)
            cut(cursor, cursor + 1);
        break;
    case CTRL('K'):
        cut_and_keep(cursor, length);
        break;
    case CTRL('U'):
        cut_and_keep(0, cursor);
        break;
    case CTRL('W'):
        cut_and_keep(start_of_word(), cursor);
        break;
    case CTRL('Y'):
        insert(removed, (int)strlen(removed));
        break;
    case CTRL('L'):
        PRINT("\e[H\e[J");
        cursor_row = 0;
        break;
    default:
        if (key >= ' ' && key <= '~') {
            char c = (char)key;
            insert(&c, 1);
        }
    }
}

static enum edit_result edit(void)
{
    for (;;) {
        redraw();
        int key = read_key();
        if (key == KEY_ERROR || (key == CTRL('D') && length == 0)) {
            leave("");
            return EDIT_END;
        }
        if (key == CTRL('C')) {
            leave("^C");
            return EDIT_CANCELLED;
        }
        if (key == '\n') {
            leave("");
            line[length] = '\0';
            return EDITED_LINE;
        }
        handle_key(key);
    }
}

enum edit_result edit_line(const struct prompt *new_prompt, char result[LINE_SIZE])
{
    if (!get_columns())
        return EDIT_END;
    prompt = new_prompt;
    line = result;
    length = cursor = 0;
    cursor_row = 0;
    history_age = 0;

    return edit();
}
