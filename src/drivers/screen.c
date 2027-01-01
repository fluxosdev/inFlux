#include "drivers/screen.h"

#include "drivers/font.h"
#include "drivers/terminal.h"
#include "kernel/boot.h"
#include "kernel/panic.h"
#include "lib/string.h"
#include "proc/mutex.h"
#include "proc/spinlock.h"
#include "proc/thread.h"

#define REFRESH_INTERVAL 16 /* milliseconds, for about 60 frames per second */

/* --- Contents -------------------------------------------------------------- */

static struct spinlock lock; /* protects the terminal */
static struct terminal terminal;
static struct terminal_cell cells[TERMINAL_MAX_ROWS * TERMINAL_MAX_COLUMNS];
static bool changed; /* since the screen was last drawn */

/* --- Drawing --------------------------------------------------------------- */

#define NO_COLOUR 0xFF

/* Protects the framebuffer, except in a panic, and before there are threads. */
static struct mutex drawing_mutex;
static bool taken;

static uint8_t *framebuffer;   /* NULL if there is none that can be used */
static unsigned width, height; /* in pixels */
static uint64_t pitch;         /* bytes per row of pixels */
static uint64_t memory_address, memory_size;
static unsigned scale = 1;     /* pixels per pixel of the font, in both directions */
static uint32_t palette[TERMINAL_COLOURS];
static struct terminal_cell shown[TERMINAL_MAX_ROWS][TERMINAL_MAX_COLUMNS]; /* on the screen */

/* The format of the framebuffer. */
struct component {
    uint8_t size, shift;
};
static struct component red, green, blue;
static bool same_format; /* as the 0xRRGGBB that is used everywhere else */

static enum {
    DRAW_AT_ONCE,
    DRAW_IN_BACKGROUND,
    DRAW_IN_PANIC,
} drawing;

/* Convert an 8-bit colour component to the framebuffer's format. */
static uint32_t convert_component(uint32_t value, struct component format)
{
    value &= 0xFF;
    return (format.size < 8 ? value >> (8 - format.size) : value << (format.size - 8))
           << format.shift;
}

static uint32_t convert(uint32_t colour)
{
    return convert_component(colour >> 16, red) | convert_component(colour >> 8, green) |
           convert_component(colour, blue);
}

static volatile uint32_t *pixels_at(unsigned x, unsigned y)
{
    return (volatile uint32_t *)(framebuffer + y * pitch) + x;
}

static void draw_cell(unsigned row, unsigned column, struct terminal_cell cell)
{
    const uint8_t *glyph = font_glyph(cell.character);
    uint32_t text = palette[cell.foreground], empty = palette[cell.background];
    for (unsigned y = 0; y < FONT_HEIGHT * scale; y++) {
        volatile uint32_t *pixels = pixels_at(column * FONT_WIDTH * scale,
                                              row * FONT_HEIGHT * scale + y);
        for (unsigned x = 0; x < FONT_WIDTH * scale; x++)
            pixels[x] = glyph[y / scale] & 0x80 >> x / scale ? text : empty;
    }
}

static bool same_cell(struct terminal_cell a, struct terminal_cell b)
{
    return a.character == b.character && a.foreground == b.foreground &&
           a.background == b.background;
}

/* Copy one line as it should look, with the cursor in inverse colours. */
static void get_line(unsigned row, struct terminal_cell *line)
{
    memcpy(line, terminal_line(&terminal, (int)row), terminal.columns * sizeof(*line));
    if (row == terminal.cursor_row) {
        struct terminal_cell *cursor = &line[terminal.cursor_column];
        *cursor = (struct terminal_cell){ cursor->character, cursor->background,
                                          cursor->foreground };
    }
}

/* Draw the cells that have changed. The lock is only held to copy a line, never while
 * accessing the framebuffer, which is slow. */
static void draw(void)
{
    if (!framebuffer)
        return;
    for (unsigned row = 0; row < terminal.rows; row++) {
        struct terminal_cell line[TERMINAL_MAX_COLUMNS];
        if (drawing == DRAW_IN_BACKGROUND) {
            uint64_t flags = spin_lock(&lock);
            get_line(row, line);
            spin_unlock(&lock, flags);
        } else {
            get_line(row, line);
        }
        for (unsigned column = 0; column < terminal.columns; column++) {
            if (same_cell(line[column], shown[row][column]))
                continue;
            draw_cell(row, column, line[column]);
            shown[row][column] = line[column];
        }
    }
}

/* Clear the framebuffer, also at the edges that are too small for a character, so that all of the
 * text has to be drawn again. */
static void start_drawing(void)
{
    for (unsigned row = 0; row < TERMINAL_MAX_ROWS; row++) {
        for (unsigned column = 0; column < TERMINAL_MAX_COLUMNS; column++)
            shown[row][column].foreground = NO_COLOUR; /* differs from any real cell */
    }
    for (unsigned y = 0; framebuffer && y < height; y++) {
        volatile uint32_t *pixels = pixels_at(0, y);
        for (unsigned x = 0; x < width; x++)
            pixels[x] = palette[0];
    }
}

static void draw_in_background(void *argument)
{
    (void)argument;
    for (;;) {
        mutex_lock(&drawing_mutex);
        if (!taken && __atomic_exchange_n(&changed, false, __ATOMIC_ACQ_REL))
            draw();
        mutex_unlock(&drawing_mutex);
        thread_sleep(REFRESH_INTERVAL);
    }
}

/* --- Interface ------------------------------------------------------------- */

static void set_up_framebuffer(const struct boot_info *boot)
{
    if (!boot->framebuffer.address)
        return;
    memory_address = boot->framebuffer.address - boot->hhdm_offset;
    memory_size = boot->framebuffer.pitch * boot->framebuffer.height;
    if (boot->framebuffer.bpp != 32 || boot->framebuffer.width < FONT_WIDTH ||
        boot->framebuffer.height < FONT_HEIGHT)
        return;
    framebuffer = (uint8_t *)boot->framebuffer.address;
    width = (unsigned)boot->framebuffer.width;
    height = (unsigned)boot->framebuffer.height;
    pitch = boot->framebuffer.pitch;
    red = (struct component){ boot->framebuffer.red_mask_size, boot->framebuffer.red_mask_shift };
    green = (struct component){ boot->framebuffer.green_mask_size,
                                boot->framebuffer.green_mask_shift };
    blue = (struct component){ boot->framebuffer.blue_mask_size,
                               boot->framebuffer.blue_mask_shift };
    same_format = convert(0xFF0000) == 0xFF0000 && convert(0x00FF00) == 0x00FF00 &&
                  convert(0x0000FF) == 0x0000FF;

    static const uint32_t colours[TERMINAL_COLOURS] = TERMINAL_PALETTE;
    for (unsigned i = 0; i < TERMINAL_COLOURS; i++)
        palette[i] = convert(colours[i]);
}

void screen_init(const struct boot_info *boot)
{
    set_up_framebuffer(boot);
    unsigned columns = 80, rows = 24;
    if (framebuffer) {
        /* On a large screen, characters are enlarged. */
        while (width / (FONT_WIDTH * scale) > TERMINAL_MAX_COLUMNS ||
               height / (FONT_HEIGHT * scale) > TERMINAL_MAX_ROWS)
            scale++;
        columns = width / (FONT_WIDTH * scale);
        rows = height / (FONT_HEIGHT * scale);
    }
    terminal_init(&terminal, cells, columns, rows, rows);
    start_drawing();
}

void screen_start(void)
{
    drawing = DRAW_IN_BACKGROUND;
    if (!thread_create("screen", draw_in_background, NULL))
        panic("screen: out of memory while starting");
}

void screen_enter_panic(void)
{
    drawing = DRAW_IN_PANIC;
    terminal_reset(&terminal);
    start_drawing(); /* drawing may have been interrupted at any point */
}

void screen_write(const char *text, size_t length)
{
    if (drawing == DRAW_IN_PANIC) {
        terminal_write(&terminal, text, length);
        draw();
        return;
    }
    uint64_t flags = spin_lock(&lock);
    terminal_write(&terminal, text, length);
    if (drawing == DRAW_AT_ONCE)
        draw();
    else
        __atomic_store_n(&changed, true, __ATOMIC_RELEASE);
    spin_unlock(&lock, flags);
}

struct screen_info screen_get_info(void)
{
    uint64_t flags = spin_lock(&lock);
    struct screen_info info = { terminal.columns, terminal.rows, terminal.cursor_column };
    spin_unlock(&lock, flags);
    return info;
}

unsigned screen_width(void)
{
    return width;
}

unsigned screen_height(void)
{
    return height;
}

void screen_find_memory(uint64_t *address, uint64_t *size)
{
    *address = memory_address;
    *size = memory_size;
}

void screen_take(void)
{
    mutex_lock(&drawing_mutex);
    taken = true;
    mutex_unlock(&drawing_mutex);
}

void screen_give_back(void)
{
    mutex_lock(&drawing_mutex);
    taken = false;
    start_drawing();
    __atomic_store_n(&changed, true, __ATOMIC_RELEASE);
    mutex_unlock(&drawing_mutex);
}

void screen_draw(unsigned x, unsigned y, const uint32_t *colours, unsigned count)
{
    mutex_lock(&drawing_mutex);
    volatile uint32_t *pixels = pixels_at(x, y);
    if (taken && same_format) {
        memcpy((void *)pixels, colours, count * sizeof(*colours));
    } else if (taken) {
        for (unsigned i = 0; i < count; i++)
            pixels[i] = convert(colours[i]);
    }
    mutex_unlock(&drawing_mutex);
}
