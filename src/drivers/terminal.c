#include "drivers/terminal.h"

#include "lib/string.h"

#define TAB_WIDTH 8

#define DEFAULT_FOREGROUND 7
#define DEFAULT_BACKGROUND 0
#define BRIGHT             8 /* added to a colour */

/* --- Contents -------------------------------------------------------------- */

static struct terminal_cell *line_cells(const struct terminal *terminal, int row)
{
    unsigned line = (terminal->top + terminal->lines + (unsigned)row) % terminal->lines;
    return terminal->cells + (size_t)line * terminal->columns;
}

const struct terminal_cell *terminal_line(const struct terminal *terminal, int row)
{
    return line_cells(terminal, row);
}

/* Erase [from, to) in a line. */
static void erase(struct terminal *terminal, unsigned row, unsigned from, unsigned to)
{
    struct terminal_cell *line = line_cells(terminal, (int)row);
    for (unsigned column = from; column < to; column++)
        line[column] = (struct terminal_cell){ ' ', DEFAULT_FOREGROUND, terminal->background };
}

static void move_cursor(struct terminal *terminal, unsigned row, unsigned column)
{
    terminal->cursor_row = row < terminal->rows ? row : terminal->rows - 1;
    terminal->cursor_column = column < terminal->columns ? column : terminal->columns - 1;
    terminal->wrap_pending = false;
}

static void new_line(struct terminal *terminal)
{
    if (terminal->cursor_row + 1 == terminal->rows) {
        terminal->top = (terminal->top + 1) % terminal->lines;
        if (terminal->history < terminal->lines - terminal->rows)
            terminal->history++;
        terminal->scrolled++;
        erase(terminal, terminal->rows - 1, 0, terminal->columns);
    }
    move_cursor(terminal, terminal->cursor_row + 1, 0);
}

static void put_character(struct terminal *terminal, char c)
{
    if (terminal->wrap_pending)
        new_line(terminal);

    uint8_t background = terminal->background, text = terminal->foreground;
    if (terminal->bold && text < BRIGHT)
        text += BRIGHT;
    line_cells(terminal, (int)terminal->cursor_row)[terminal->cursor_column] =
        (struct terminal_cell){
            .character = c,
            .foreground = terminal->inverse ? background : text,
            .background = terminal->inverse ? text : background,
        };
    if (terminal->cursor_column + 1 == terminal->columns)
        terminal->wrap_pending = true;
    else
        terminal->cursor_column++;
}

static void control_character(struct terminal *terminal, char c)
{
    unsigned row = terminal->cursor_row, column = terminal->cursor_column;
    switch (c) {
    case '\n':
        new_line(terminal);
        break;
    case '\r':
        move_cursor(terminal, row, 0);
        break;
    case '\b':
        move_cursor(terminal, row, column > 0 ? column - 1 : 0);
        break;
    case '\t':
        move_cursor(terminal, row, (column / TAB_WIDTH + 1) * TAB_WIDTH);
        break;
    }
}

/* --- Escape sequences ------------------------------------------------------ */

#define MAX_PARAMETER_VALUE 9999

/* Zero means the default as well, like in every terminal. */
static unsigned parameter(const struct terminal *terminal, unsigned index, unsigned fallback)
{
    return index < terminal->parameter_count && terminal->parameters[index]
               ? terminal->parameters[index] : fallback;
}

static void erase_in_line(struct terminal *terminal, unsigned mode)
{
    if (mode > 2)
        return;
    terminal->wrap_pending = false;
    erase(terminal, terminal->cursor_row, mode == 0 ? terminal->cursor_column : 0,
          mode == 1 ? terminal->cursor_column + 1 : terminal->columns);
}

static void erase_in_screen(struct terminal *terminal, unsigned mode)
{
    if (mode > 2)
        return;
    erase_in_line(terminal, mode);
    for (unsigned row = 0; row < terminal->rows; row++) {
        if ((row < terminal->cursor_row && mode != 0) || (row > terminal->cursor_row && mode != 1))
            erase(terminal, row, 0, terminal->columns);
    }
}

static void reset_attributes(struct terminal *terminal)
{
    terminal->foreground = DEFAULT_FOREGROUND;
    terminal->background = DEFAULT_BACKGROUND;
    terminal->bold = terminal->inverse = false;
}

static void set_attributes(struct terminal *terminal)
{
    for (unsigned i = 0; i < terminal->parameter_count; i++) {
        unsigned value = terminal->parameters[i];
        if (value == 0) {
            reset_attributes(terminal);
        } else if (value == 1 || value == 22) {
            terminal->bold = value == 1;
        } else if (value == 7 || value == 27) {
            terminal->inverse = value == 7;
        } else if (value >= 30 && value <= 37) {
            terminal->foreground = (uint8_t)(value - 30);
        } else if (value == 39) {
            terminal->foreground = DEFAULT_FOREGROUND;
        } else if (value >= 40 && value <= 47) {
            terminal->background = (uint8_t)(value - 40);
        } else if (value == 49) {
            terminal->background = DEFAULT_BACKGROUND;
        } else if (value >= 90 && value <= 97) {
            terminal->foreground = (uint8_t)(value - 90 + BRIGHT);
        } else if (value >= 100 && value <= 107) {
            terminal->background = (uint8_t)(value - 100 + BRIGHT);
        } else if (value == 38 || value == 48) {
            /* Colours we do not have: "5;n" or "2;r;g;b". */
            i += parameter(terminal, i + 1, 0) == 5 ? 2 : 4;
        }
    }
}

static void finish_sequence(struct terminal *terminal, char command)
{
    unsigned distance = parameter(terminal, 0, 1);
    unsigned row = terminal->cursor_row, column = terminal->cursor_column;
    switch (command) {
    case 'A':
        move_cursor(terminal, row > distance ? row - distance : 0, column);
        break;
    case 'B':
        move_cursor(terminal, row + distance, column);
        break;
    case 'C':
        move_cursor(terminal, row, column + distance);
        break;
    case 'D':
        move_cursor(terminal, row, column > distance ? column - distance : 0);
        break;
    case 'H':
        move_cursor(terminal, parameter(terminal, 0, 1) - 1, parameter(terminal, 1, 1) - 1);
        break;
    case 'J':
        erase_in_screen(terminal, parameter(terminal, 0, 0));
        break;
    case 'K':
        erase_in_line(terminal, parameter(terminal, 0, 0));
        break;
    case 'm':
        set_attributes(terminal);
        break;
    }
}

static void sequence_character(struct terminal *terminal, char c)
{
    unsigned index = terminal->parameter_count - 1;
    if (c >= '0' && c <= '9') {
        if (index < TERMINAL_MAX_PARAMETERS) {
            unsigned value = terminal->parameters[index] * 10 + (unsigned)(c - '0');
            terminal->parameters[index] = value < MAX_PARAMETER_VALUE ? value
                                                                      : MAX_PARAMETER_VALUE;
        }
    } else if (c == ';') {
        if (index < TERMINAL_MAX_PARAMETERS)
            terminal->parameter_count++;
    } else if (c >= '@' && c <= '~') {
        if (terminal->parameter_count > TERMINAL_MAX_PARAMETERS)
            terminal->parameter_count = TERMINAL_MAX_PARAMETERS;
        if (!terminal->unknown_sequence)
            finish_sequence(terminal, c);
        terminal->state = TERMINAL_TEXT;
    } else {
        terminal->unknown_sequence = true; /* a private or more recent one: skip to its end */
    }
}

static void put(struct terminal *terminal, char c)
{
    uint8_t code = (uint8_t)c;
    if (c == '\e') {
        terminal->state = TERMINAL_AFTER_ESCAPE;
    } else if (code < ' ') {
        control_character(terminal, c); /* even in the middle of a sequence */
    } else if (code == 0x7F || (code & 0xC0) == 0x80) {
        return; /* DEL, or a further byte of a UTF-8 character: show only one box */
    } else if (terminal->state == TERMINAL_IN_SEQUENCE) {
        sequence_character(terminal, c);
    } else if (terminal->state == TERMINAL_TEXT) {
        put_character(terminal, c);
    } else if (c == '[') {
        terminal->state = TERMINAL_IN_SEQUENCE;
        memset(terminal->parameters, 0, sizeof(terminal->parameters));
        terminal->parameter_count = 1;
        terminal->unknown_sequence = false;
    } else if (code >= '0') {
        terminal->state = TERMINAL_TEXT; /* the end of a sequence of another kind */
    }
}

/* --- Interface ------------------------------------------------------------- */

void terminal_init(struct terminal *terminal, struct terminal_cell *cells, unsigned columns,
                   unsigned rows, unsigned lines)
{
    *terminal = (struct terminal){
        .columns = columns,
        .rows = rows,
        .cells = cells,
        .lines = lines,
    };
    reset_attributes(terminal);
    for (unsigned row = 0; row < rows; row++)
        erase(terminal, row, 0, columns);
}

static bool is_blank(const struct terminal *terminal, unsigned row)
{
    const struct terminal_cell *line = line_cells(terminal, (int)row);
    for (unsigned column = 0; column < terminal->columns; column++) {
        if (line[column].character != ' ' || line[column].background != DEFAULT_BACKGROUND)
            return false;
    }
    return true;
}

void terminal_resize(struct terminal *terminal, struct terminal_cell *cells, unsigned columns,
                     unsigned rows, unsigned lines)
{
    const struct terminal old = *terminal;
    unsigned used = old.rows; /* without the blank ones at the end */
    while (used > old.cursor_row + 1 && is_blank(&old, used - 1))
        used--;

    /* The row of the old screen that becomes the first one of the new screen. */
    int first = 0;
    if (used > rows) {
        first = (int)(used - rows < old.cursor_row ? used - rows : old.cursor_row);
    } else if (used == old.rows) {
        unsigned room = rows - used;
        first = -(int)(room < old.history ? room : old.history);
    }
    /* All of the history that there is room for stays, along with what is new in there. */
    unsigned history = (unsigned)((int)old.history + first);
    if (history > lines - rows)
        history = lines - rows;

    *terminal = (struct terminal){
        .columns = columns,
        .rows = rows,
        .cells = cells,
        .lines = lines,
        .top = history,
        .history = history,
        .scrolled = old.scrolled + (uint64_t)(int64_t)first,
        .foreground = old.foreground,
        .background = old.background,
        .bold = old.bold,
        .inverse = old.inverse,
        .state = old.state,
        .parameter_count = old.parameter_count,
        .unknown_sequence = old.unknown_sequence,
    };
    memcpy(terminal->parameters, old.parameters, sizeof(old.parameters));

    unsigned kept = old.columns < columns ? old.columns : columns;
    for (int row = -(int)history; row < (int)rows; row++) {
        struct terminal_cell *line = line_cells(terminal, row);
        unsigned column = 0;
        if (row + first < (int)old.rows) {
            memcpy(line, line_cells(&old, row + first), kept * sizeof(*line));
            column = kept;
        }
        for (; column < columns; column++)
            line[column] = (struct terminal_cell){ ' ', DEFAULT_FOREGROUND, DEFAULT_BACKGROUND };
    }
    move_cursor(terminal, (unsigned)((int)old.cursor_row - first), old.cursor_column);
    terminal->wrap_pending = old.wrap_pending && columns == old.columns;
}

void terminal_write(struct terminal *terminal, const char *text, size_t length)
{
    for (size_t i = 0; i < length; i++)
        put(terminal, text[i]);
}

void terminal_reset(struct terminal *terminal)
{
    terminal->state = TERMINAL_TEXT;
    reset_attributes(terminal);
}
