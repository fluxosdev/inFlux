#include "drivers/screen.h"

#include "abi/errno.h"
#include "drivers/edid.h"
#include "drivers/font.h"
#include "drivers/terminal.h"
#include "kernel/boot.h"
#include "kernel/panic.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/vmm.h"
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
static bool taken; /* by a program */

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

/* The resolutions. Programs expect that there is room for their windows, so that the smallest ones
 * are left out. */
#define MIN_WIDTH  640
#define MIN_HEIGHT 480

static struct display_mode modes[BOOT_MAX_MODES];
static size_t mode_count;
static struct edid monitor;
static screen_set_mode *driver; /* NULL if the resolution cannot be changed */
static uint8_t *driver_memory;  /* the picture, for any resolution */
static struct {                 /* what the bootloader has set up */
    uint8_t *framebuffer;
    struct display_mode mode;
    uint64_t pitch;
} first;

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

/* --- Resolutions ----------------------------------------------------------- */

static bool same_mode(const struct display_mode *a, const struct display_mode *b)
{
    return a->width == b->width && a->height == b->height;
}

/* Put a resolution in its place in the list, unless it is there already. */
static void add_mode(const struct display_mode *mode)
{
    size_t place = 0;
    while (place < mode_count &&
           (modes[place].width < mode->width ||
            (modes[place].width == mode->width && modes[place].height < mode->height)))
        place++;
    if (mode_count == BOOT_MAX_MODES ||
        (place < mode_count && same_mode(&modes[place], mode)))
        return;
    memmove(modes + place + 1, modes + place, (mode_count - place) * sizeof(modes[0]));
    modes[place] = *mode;
    mode_count++;
}

static void find_modes(const struct boot_info *boot)
{
    const uint32_t most = 16384; /* as more makes no sense */
    add_mode(&first.mode); /* also if there are too many */
    for (size_t i = 0; i < boot->mode_count; i++) {
        const struct boot_mode *source = &boot->modes[i];
        if (source->width >= MIN_WIDTH && source->height >= MIN_HEIGHT && source->width <= most &&
            source->height <= most)
            add_mode(&(struct display_mode){ (int)source->width, (int)source->height });
    }
    _Static_assert(BOOT_EDID_SIZE == EDID_SIZE, "size of what the monitor tells");
    edid_read(boot->edid, &monitor);
}

/* These need the mutex, except in a panic. */

static void use_mode(const struct display_mode *mode, uint64_t new_pitch, uint8_t *memory)
{
    framebuffer = memory;
    width = (unsigned)mode->width;
    height = (unsigned)mode->height;
    pitch = new_pitch;
}

static void restore_mode(void)
{
    if (width == (unsigned)first.mode.width && height == (unsigned)first.mode.height)
        return;
    driver(&first.mode, first.pitch); /* it has worked before */
    use_mode(&first.mode, first.pitch, first.framebuffer);
}

void screen_add_driver(screen_set_mode *set_mode, uint64_t address, uint64_t size,
                       unsigned width_multiple)
{
    /* Only use as much of the memory as it takes, as there can be a lot. */
    size_t count = 0;
    uint64_t needed = 0;
    for (size_t i = 0; i < mode_count; i++) {
        uint64_t picture = (uint64_t)modes[i].width * (uint64_t)modes[i].height * sizeof(uint32_t);
        if ((picture > size || modes[i].width % width_multiple) &&
            !same_mode(&modes[i], &first.mode))
            continue;
        modes[count++] = modes[i];
        if (picture > needed)
            needed = picture;
    }
    mode_count = count;
    driver_memory = vmm_map_picture(address, needed);
    if (!driver_memory) {
        kprintf("screen: out of memory, so the resolution stays as it is\n");
        return;
    }
    driver = set_mode;
}

void screen_get_status(struct display_status *status)
{
    memset(status, 0, sizeof(*status));
    mutex_lock(&drawing_mutex);
    status->now = (struct display_mode){ (int)width, (int)height };
    status->first = first.mode;
    status->best = monitor.best;
    status->can_change = driver != NULL;
    strcpy(status->monitor, monitor.name);
    mutex_unlock(&drawing_mutex);
}

bool screen_get_mode(uint64_t index, struct display_mode *mode)
{
    if (!framebuffer || index >= mode_count)
        return false;
    *mode = modes[index];
    return true;
}

int screen_resize(int64_t new_width, int64_t new_height)
{
    const struct display_mode *mode = NULL;
    for (size_t i = 0; i < mode_count; i++) {
        if (modes[i].width == new_width && modes[i].height == new_height)
            mode = &modes[i];
    }
    if (!driver)
        return -ENOSYS;
    if (!mode)
        return -EINVAL;

    int error = 0;
    bool is_first = same_mode(mode, &first.mode);
    uint64_t new_pitch = is_first ? first.pitch : (uint64_t)mode->width * sizeof(uint32_t);
    mutex_lock(&drawing_mutex);
    if (driver(mode, new_pitch)) {
        use_mode(mode, new_pitch, is_first ? first.framebuffer : driver_memory);
    } else {
        driver(&(struct display_mode){ (int)width, (int)height }, pitch);
        error = -EIO;
    }
    mutex_unlock(&drawing_mutex);
    return error;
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
    first.framebuffer = framebuffer;
    first.mode = (struct display_mode){ (int)width, (int)height };
    first.pitch = pitch;
    find_modes(boot);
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
    restore_mode();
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

bool screen_get_picture(struct screen_picture *picture)
{
    mutex_lock(&drawing_mutex);
    /* In another resolution, the picture belongs to the driver for that. */
    bool is_there = framebuffer && same_format && framebuffer == first.framebuffer;
    *picture = (struct screen_picture){ memory_address, pitch, width, height };
    mutex_unlock(&drawing_mutex);
    return is_there;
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
    restore_mode();
    start_drawing();
    __atomic_store_n(&changed, true, __ATOMIC_RELEASE);
    mutex_unlock(&drawing_mutex);
}

void screen_draw(unsigned x, unsigned y, const uint32_t *colours, unsigned count)
{
    mutex_lock(&drawing_mutex);
    volatile uint32_t *pixels = pixels_at(x, y);
    if (!taken || y >= height || x > width || count > width - x) {
        /* There is nothing to draw on. */
    } else if (same_format) {
        memcpy((void *)pixels, colours, count * sizeof(*colours));
    } else {
        for (unsigned i = 0; i < count; i++)
            pixels[i] = convert(colours[i]);
    }
    mutex_unlock(&drawing_mutex);
}
