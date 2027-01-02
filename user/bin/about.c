#include <gui.h>
#include <network.h>
#include <sound.h>

#include "abi/gpu.h"
#include "abi/version.h"

/*
 * About This PC: about
 *
 * It shows what the computer is made of. That is looked up when the window opens, and only the time
 * that it has been running for changes afterwards. There is only one such window.
 */

#define WIDTH       440
#define MARGIN      14
#define HEAD_HEIGHT 76 /* the logo and the name, with the line below */
#define ROW_HEIGHT  20
#define LABEL_WIDTH 90
#define MAX_ROWS    20
#define VALUE_SIZE  96

struct row {
    const char *label; /* empty for more of what the row above is about */
    char value[VALUE_SIZE];
};

/* start.asm */
int64_t system_call(uint64_t number, uint64_t a, uint64_t b, uint64_t c, uint64_t d);

static struct window window;
static struct row rows[MAX_ROWS];
static int row_count;
static int uptime_row;

/* Add a row, and return where its value of sizeof(rows[0].value) bytes goes. If there are too
 * many, that is a place that is not shown. */
static char *add(const char *label)
{
    static struct row ignored;
    struct row *row = row_count < MAX_ROWS ? &rows[row_count++] : &ignored;
    row->label = label;
    return row->value;
}

/* --- Looking things up ------------------------------------------------------ */

static void cpuid(uint32_t leaf, uint32_t registers[4])
{
    __asm__ volatile("cpuid"
                     : "=a"(registers[0]), "=b"(registers[1]), "=c"(registers[2]),
                       "=d"(registers[3])
                     : "a"(leaf), "c"(0));
}

/* The name that the processor gives itself, or else that of its maker. */
static void add_processor(void)
{
    uint32_t registers[4];
    char name[49] = { 0 };
    cpuid(0x80000000, registers);
    if (registers[0] >= 0x80000004) {
        for (uint32_t i = 0; i < 3; i++) {
            cpuid(0x80000002 + i, registers);
            memcpy(name + i * sizeof(registers), registers, sizeof(registers));
        }
    } else {
        cpuid(0, registers);
        memcpy(name, &registers[1], 4);
        memcpy(name + 4, &registers[3], 4);
        memcpy(name + 8, &registers[2], 4);
    }
    /* Some put spaces around it. */
    char *start = name;
    while (*start == ' ')
        start++;
    size_t length = strlen(start);
    while (length > 0 && start[length - 1] == ' ')
        start[--length] = '\0';
    struct system_info system;
    if (system_info(&system) == 0 && system.processors > 1)
        snprintf(add("Processors"), VALUE_SIZE, "%u x %s", (unsigned)system.processors, start);
    else
        snprintf(add("Processor"), VALUE_SIZE, "%s", start);
}

static void add_memory(void)
{
    struct system_info system;
    char size[24];
    if (system_info(&system))
        return;
    format_size(size, sizeof(size), system.total_memory);
    snprintf(add("Memory"), VALUE_SIZE, "%s", size);
}

static void add_display(void)
{
    struct display_status status;
    if (display_status(&status))
        return;
    snprintf(add("Display"), VALUE_SIZE, "%d x %d%s%.*s", status.now.width, status.now.height,
        status.monitor[0] ? ", " : "", (int)sizeof(status.monitor), status.monitor);
}

/* Only a card that can draw in 3D tells its name. */
static void add_graphics(void)
{
    struct gpu_info gpu;
    int fd = (int)system_call(SYS_GPU_OPEN, (uint64_t)&gpu, 0, 0, 0);
    if (fd < 0)
        return;
    close(fd);
    snprintf(add("Graphics"), VALUE_SIZE, "%.*s", (int)sizeof(gpu.name), gpu.name);
}

static void add_disks(void)
{
    const char *label = "Disks";
    struct disk_info disk;
    for (unsigned i = 0; disk_info(i, &disk) == 1; i++) {
        if (disk.type == DISK_PARTITION || disk.size == 0)
            continue;
        char size[24];
        format_size(size, sizeof(size), disk.size);
        snprintf(add(label), VALUE_SIZE, "%s: %s%s%s", disk.name, size, disk.model[0] ? ", " : "", disk.model);
        label = "";
    }
}

static void add_network(void)
{
    const char *label = "Network";
    struct network_info card;
    for (unsigned i = 0; network_info(i, &card) == 1; i++) {
        if (strcmp(card.name, "lo") == 0)
            continue;
        snprintf(add(label), VALUE_SIZE, "%s", card.model);
        label = "";
    }
}

static void add_sound(void)
{
    struct sound_info sound;
    if (sound_info(&sound))
        return;
    snprintf(add("Sound"), VALUE_SIZE, "%s %04x:%04x", sound.maker[0] ? sound.maker : "Sound chip", sound.chip >> 16,
        sound.chip & 0xFFFF);
}

static void describe_uptime(char *text, size_t size)
{
    unsigned minutes = (unsigned)(uptime() / 60000);
    snprintf(text, size, "%u:%02u hours", minutes / 60, minutes % 60);
}

static void look_up(void)
{
    add_processor();
    add_memory();
    add_display();
    add_graphics();
    add_disks();
    add_network();
    add_sound();
    uptime_row = row_count;
    add("Running for");
    if (uptime_row < row_count)
        describe_uptime(rows[uptime_row].value, VALUE_SIZE);
}

/* --- The window ------------------------------------------------------------ */

static void draw(struct window *self, int width, int height)
{
    (void)self;
    fill(0, 0, width, height, COLOUR_FACE);
    draw_icon(ICON_LOGO, ICON_HUGE, MARGIN, MARGIN, true);
    const char *name = "inFlux " INFLUX_VERSION, *kind = "A Unix-like system for x86-64";
    draw_text(&font_bold, MARGIN + 62, MARGIN + 8, name, strlen(name), COLOUR_TEXT);
    draw_text(&font_regular, MARGIN + 62, MARGIN + 28, kind, strlen(kind), COLOUR_TEXT);
    fill(MARGIN, HEAD_HEIGHT - 4, width - 2 * MARGIN, 1, COLOUR_SHADE);
    fill(MARGIN, HEAD_HEIGHT - 3, width - 2 * MARGIN, 1, COLOUR_LIGHT);

    for (int i = 0; i < row_count; i++) {
        int y = HEAD_HEIGHT + 6 + i * ROW_HEIGHT;
        draw_text(&font_bold, MARGIN, y, rows[i].label, strlen(rows[i].label), COLOUR_TEXT);
        char shown[sizeof(rows[i].value) + 4];
        shorten_text(&font_regular, rows[i].value, width - 2 * MARGIN - LABEL_WIDTH, shown,
                     sizeof(shown));
        draw_text(&font_regular, MARGIN + LABEL_WIDTH, y, shown, strlen(shown), COLOUR_TEXT);
    }
}

static void closed(struct window *self)
{
    (void)self;
}

static const struct window_type type = {
    .draw = draw,
    .closed = closed,
};

static void update(void)
{
    if (uptime_row >= row_count)
        return;
    char text[sizeof(rows[0].value)];
    describe_uptime(text, sizeof(text));
    if (strcmp(text, rows[uptime_row].value) == 0)
        return;
    strcpy(rows[uptime_row].value, text);
    window_changed(&window);
}

int main(int argc, char **argv)
{
    (void)argv;
    if (argc > 1) {
        fdprintf(STDERR, "usage: about\n");
        return 2;
    }
    gui_start("about");
    if (show_window("about"))
        return 0;
    look_up();
    window_open(&window, &type, WIDTH, HEAD_HEIGHT + 6 + row_count * ROW_HEIGHT + MARGIN - 2,
                "About This PC", NULL);
    window_set_identity(&window, "about");
    gui_run(&(struct application){ .update = update });
    return 0;
}
