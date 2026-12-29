#include "drivers/terminal.h"

#include <stdbool.h>
#include <stdint.h>

#include "drivers/font.h"
#include "kernel/boot.h"
#include "kernel/panic.h"
#include "lib/string.h"
#include "proc/spinlock.h"
#include "proc/thread.h"

/* On a large screen, characters are enlarged until this is enough. */
#define MAX_COLUMNS 240
#define MAX_ROWS    100

#define TAB_WIDTH        8
#define REFRESH_INTERVAL 16 /* milliseconds, for about 60 frames per second */

/* --- Contents -------------------------------------------------------------- */

struct cell {
    char character;
    uint8_t foreground, background; /* indices into the palette */
};

#define DEFAULT_FOREGROUND 7
#define DEFAULT_BACKGROUND 0
#define BRIGHT             8 /* added to a colour */
#define NO_COLOUR          0xFF

static struct spinlock lock; /* protects everything in this section */
static unsigned columns = 80, rows = 24;

/* The lines of the screen, starting with line `top` and wrapping around. This way scrolling
 * does not have to move them. */
static struct cell cells[MAX_ROWS][MAX_COLUMNS];
static unsigned top;

static unsigned cursor_row, cursor_column;
static bool wrap_pending; /* the last column was written to; the next character wraps */

static uint8_t foreground = DEFAULT_FOREGROUND, background = DEFAULT_BACKGROUND;
static bool bold, inverse;

static bool changed; /* since the screen was last drawn */

static struct cell *line_cells(unsigned row)
{
    return cells[(top + row) % rows];
}

/* Erase [from, to) in a line. */
static void erase(unsigned row, unsigned from, unsigned to)
{
    struct cell *line = line_cells(row);
    for (unsigned column = from; column < to; column++)
        line[column] = (struct cell){ ' ', DEFAULT_FOREGROUND, background };
}

static void move_cursor(unsigned row, unsigned column)
{
    cursor_row = row < rows ? row : rows - 1;
    cursor_column = column < columns ? column : columns - 1;
    wrap_pending = false;
}

static void new_line(void)
{
    if (cursor_row + 1 == rows) {
        top = (top + 1) % rows;
        erase(rows - 1, 0, columns);
    }
    move_cursor(cursor_row + 1, 0);
}

static void put_character(char c)
{
    if (wrap_pending)
        new_line();

    uint8_t text = bold && foreground < BRIGHT ? foreground + BRIGHT : foreground;
    line_cells(cursor_row)[cursor_column] = (struct cell){
        .character = c,
        .foreground = inverse ? background : text,
        .background = inverse ? text : background,
    };
    if (cursor_column + 1 == columns)
        wrap_pending = true;
    else
        cursor_column++;
}

static void control_character(char c)
{
    switch (c) {
    case '\n':
        new_line();
        break;
    case '\r':
        move_cursor(cursor_row, 0);
        break;
    case '\b':
        move_cursor(cursor_row, cursor_column > 0 ? cursor_column - 1 : 0);
        break;
    case '\t':
        move_cursor(cursor_row, (cursor_column / TAB_WIDTH + 1) * TAB_WIDTH);
        break;
    }
}

/* --- Escape sequences ------------------------------------------------------ */

#define MAX_PARAMETERS      8
#define MAX_PARAMETER_VALUE 9999

static enum {
    TEXT,
    AFTER_ESCAPE,
    IN_SEQUENCE, /* after "\e[" */
} state;
static unsigned parameters[MAX_PARAMETERS], parameter_count;
static bool unknown_sequence;

/* Zero means the default as well, like in every terminal. */
static unsigned parameter(unsigned index, unsigned fallback)
{
    return index < parameter_count && parameters[index] ? parameters[index] : fallback;
}

static void erase_in_line(unsigned mode)
{
    if (mode > 2)
        return;
    wrap_pending = false;
    erase(cursor_row, mode == 0 ? cursor_column : 0, mode == 1 ? cursor_column + 1 : columns);
}

static void erase_in_screen(unsigned mode)
{
    if (mode > 2)
        return;
    erase_in_line(mode);
    for (unsigned row = 0; row < rows; row++) {
        if ((row < cursor_row && mode != 0) || (row > cursor_row && mode != 1))
            erase(row, 0, columns);
    }
}

static void set_attributes(void)
{
    for (unsigned i = 0; i < parameter_count; i++) {
        unsigned value = parameters[i];
        if (value == 0) {
            foreground = DEFAULT_FOREGROUND;
            background = DEFAULT_BACKGROUND;
            bold = inverse = false;
        } else if (value == 1 || value == 22) {
            bold = value == 1;
        } else if (value == 7 || value == 27) {
            inverse = value == 7;
        } else if (value >= 30 && value <= 37) {
            foreground = (uint8_t)(value - 30);
        } else if (value == 39) {
            foreground = DEFAULT_FOREGROUND;
        } else if (value >= 40 && value <= 47) {
            background = (uint8_t)(value - 40);
        } else if (value == 49) {
            background = DEFAULT_BACKGROUND;
        } else if (value >= 90 && value <= 97) {
            foreground = (uint8_t)(value - 90 + BRIGHT);
        } else if (value >= 100 && value <= 107) {
            background = (uint8_t)(value - 100 + BRIGHT);
        } else if (value == 38 || value == 48) {
            /* Colours we do not have: "5;n" or "2;r;g;b". */
            i += parameter(i + 1, 0) == 5 ? 2 : 4;
        }
    }
}

static void finish_sequence(char command)
{
    unsigned distance = parameter(0, 1);
    switch (command) {
    case 'A':
        move_cursor(cursor_row > distance ? cursor_row - distance : 0, cursor_column);
        break;
    case 'B':
        move_cursor(cursor_row + distance, cursor_column);
        break;
    case 'C':
        move_cursor(cursor_row, cursor_column + distance);
        break;
    case 'D':
        move_cursor(cursor_row, cursor_column > distance ? cursor_column - distance : 0);
        break;
    case 'H':
        move_cursor(parameter(0, 1) - 1, parameter(1, 1) - 1);
        break;
    case 'J':
        erase_in_screen(parameter(0, 0));
        break;
    case 'K':
        erase_in_line(parameter(0, 0));
        break;
    case 'm':
        set_attributes();
        break;
    }
}

static void sequence_character(char c)
{
    unsigned index = parameter_count - 1;
    if (c >= '0' && c <= '9') {
        if (index < MAX_PARAMETERS) {
            unsigned value = parameters[index] * 10 + (unsigned)(c - '0');
            parameters[index] = value < MAX_PARAMETER_VALUE ? value : MAX_PARAMETER_VALUE;
        }
    } else if (c == ';') {
        if (index < MAX_PARAMETERS)
            parameter_count++;
    } else if (c >= '@' && c <= '~') {
        if (parameter_count > MAX_PARAMETERS)
            parameter_count = MAX_PARAMETERS;
        if (!unknown_sequence)
            finish_sequence(c);
        state = TEXT;
    } else {
        unknown_sequence = true; /* a private or more recent one: skip to its end */
    }
}

static void put(char c)
{
    uint8_t code = (uint8_t)c;
    if (c == '\e') {
        state = AFTER_ESCAPE;
    } else if (code < ' ') {
        control_character(c); /* even in the middle of a sequence */
    } else if (code == 0x7F || (code & 0xC0) == 0x80) {
        return; /* DEL, or a further byte of a UTF-8 character: show only one box */
    } else if (state == IN_SEQUENCE) {
        sequence_character(c);
    } else if (state == TEXT) {
        put_character(c);
    } else if (c == '[') {
        state = IN_SEQUENCE;
        memset(parameters, 0, sizeof(parameters));
        parameter_count = 1;
        unknown_sequence = false;
    } else if (code >= '0') {
        state = TEXT; /* the end of a sequence of another kind */
    }
}

/* --- Drawing --------------------------------------------------------------- */

/* Used by whoever draws; that is never more than one at a time. */
static uint8_t *framebuffer; /* NULL if there is none */
static uint64_t pitch;       /* bytes per row of pixels */
static unsigned scale;       /* pixels per pixel of the font, in both directions */
static uint32_t palette[2 * BRIGHT];
static struct cell shown[MAX_ROWS][MAX_COLUMNS]; /* what is on the screen */

static enum {
    DRAW_AT_ONCE,
    DRAW_IN_BACKGROUND,
    DRAW_IN_PANIC,
} drawing;

static const uint32_t colours[2 * BRIGHT] = {
    0x000000, 0xCD3131, 0x0DBC79, 0xE5E510, 0x2472C8, 0xBC3FBC, 0x11A8CD, 0xCCCCCC,
    0x666666, 0xF14C4C, 0x23D18B, 0xF5F543, 0x3B8EEA, 0xD670D6, 0x29B8DB, 0xFFFFFF,
};

static void draw_cell(unsigned row, unsigned column, struct cell cell)
{
    const uint8_t *glyph = font_glyph(cell.character);
    uint32_t text = palette[cell.foreground], empty = palette[cell.background];
    uint8_t *line = framebuffer + (uint64_t)row * FONT_HEIGHT * scale * pitch +
                    (uint64_t)column * FONT_WIDTH * scale * sizeof(uint32_t);
    for (unsigned y = 0; y < FONT_HEIGHT * scale; y++, line += pitch) {
        volatile uint32_t *pixels = (volatile uint32_t *)line;
        for (unsigned x = 0; x < FONT_WIDTH * scale; x++)
            pixels[x] = glyph[y / scale] & 0x80 >> x / scale ? text : empty;
    }
}

static bool same_cell(struct cell a, struct cell b)
{
    return a.character == b.character && a.foreground == b.foreground &&
           a.background == b.background;
}

/* Copy one line as it should look, with the cursor in inverse colours. */
static void get_line(unsigned row, struct cell *line)
{
    memcpy(line, line_cells(row), columns * sizeof(*line));
    if (row == cursor_row) {
        struct cell *cursor = &line[cursor_column];
        *cursor = (struct cell){ cursor->character, cursor->background, cursor->foreground };
    }
}

/* Draw the cells that have changed. The lock is only held to copy a line, never while
 * accessing the framebuffer, which is slow. */
static void draw(void)
{
    if (!framebuffer)
        return;
    for (unsigned row = 0; row < rows; row++) {
        struct cell line[MAX_COLUMNS];
        if (drawing == DRAW_IN_BACKGROUND) {
            uint64_t flags = spin_lock(&lock);
            get_line(row, line);
            spin_unlock(&lock, flags);
        } else {
            get_line(row, line);
        }
        for (unsigned column = 0; column < columns; column++) {
            if (same_cell(line[column], shown[row][column]))
                continue;
            draw_cell(row, column, line[column]);
            shown[row][column] = line[column];
        }
    }
}

static void redraw_everything(void)
{
    for (unsigned row = 0; row < rows; row++) {
        for (unsigned column = 0; column < columns; column++)
            shown[row][column].foreground = NO_COLOUR; /* differs from any real cell */
    }
}

static void draw_in_background(void *argument)
{
    (void)argument;
    for (;;) {
        if (__atomic_exchange_n(&changed, false, __ATOMIC_ACQ_REL))
            draw();
        thread_sleep(REFRESH_INTERVAL);
    }
}

/* --- Interface ------------------------------------------------------------- */

/* Convert an 8-bit colour component to the framebuffer's format. */
static uint32_t convert_component(uint32_t value, uint8_t size, uint8_t shift)
{
    return (size < 8 ? value >> (8 - size) : value << (size - 8)) << shift;
}

static void set_up_framebuffer(const struct boot_info *boot)
{
    if (!boot->framebuffer.address || boot->framebuffer.bpp != 32 ||
        boot->framebuffer.width < FONT_WIDTH || boot->framebuffer.height < FONT_HEIGHT)
        return;
    framebuffer = (uint8_t *)boot->framebuffer.address;
    pitch = boot->framebuffer.pitch;

    do {
        scale++;
        columns = (unsigned)(boot->framebuffer.width / (FONT_WIDTH * scale));
        rows = (unsigned)(boot->framebuffer.height / (FONT_HEIGHT * scale));
    } while (columns > MAX_COLUMNS || rows > MAX_ROWS);

    for (unsigned i = 0; i < 2 * BRIGHT; i++)
        palette[i] = convert_component(colours[i] >> 16, boot->framebuffer.red_mask_size,
                                       boot->framebuffer.red_mask_shift) |
                     convert_component(colours[i] >> 8 & 0xFF, boot->framebuffer.green_mask_size,
                                       boot->framebuffer.green_mask_shift) |
                     convert_component(colours[i] & 0xFF, boot->framebuffer.blue_mask_size,
                                       boot->framebuffer.blue_mask_shift);

    /* Also covers the edges that are too small for a character. */
    for (uint64_t y = 0; y < boot->framebuffer.height; y++) {
        volatile uint32_t *pixels = (volatile uint32_t *)(framebuffer + y * pitch);
        for (uint64_t x = 0; x < boot->framebuffer.width; x++)
            pixels[x] = palette[DEFAULT_BACKGROUND];
    }
}

void terminal_init(const struct boot_info *boot)
{
    set_up_framebuffer(boot);
    for (unsigned row = 0; row < rows; row++)
        erase(row, 0, columns);
    redraw_everything();
}

void terminal_start(void)
{
    drawing = DRAW_IN_BACKGROUND;
    if (!thread_create("terminal", draw_in_background, NULL))
        panic("terminal: out of memory while starting");
}

void terminal_enter_panic(void)
{
    drawing = DRAW_IN_PANIC;
    state = TEXT;
    foreground = DEFAULT_FOREGROUND;
    background = DEFAULT_BACKGROUND;
    bold = inverse = false;
    redraw_everything(); /* drawing may have been interrupted at any point */
}

static void put_text(const char *text, size_t length)
{
    for (size_t i = 0; i < length; i++)
        put(text[i]);
}

void terminal_write(const char *text, size_t length)
{
    if (drawing == DRAW_IN_PANIC) {
        put_text(text, length);
        draw();
        return;
    }
    uint64_t flags = spin_lock(&lock);
    put_text(text, length);
    if (drawing == DRAW_AT_ONCE)
        draw();
    else
        __atomic_store_n(&changed, true, __ATOMIC_RELEASE);
    spin_unlock(&lock, flags);
}

struct terminal_info terminal_get_info(void)
{
    uint64_t flags = spin_lock(&lock);
    struct terminal_info info = { columns, rows, cursor_column };
    spin_unlock(&lock, flags);
    return info;
}
