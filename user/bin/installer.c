#include <gui.h>

/*
 * A window to install inFlux on a disk: installer
 *
 * The user chooses a disk there. The work is left to install, which tells through a pipe how far it
 * is. There is only one such window.
 */

#define MARGIN        12
#define WIDTH         460
#define ICON_SIZE     48
#define LINE_HEIGHT   17
#define INTRO_HEIGHT  (4 * LINE_HEIGHT)
#define ROW_HEIGHT    42
#define ROWS          4 /* of the list that can be seen at the same time */
#define LIST_Y        (MARGIN + INTRO_HEIGHT + 8)
#define LIST_HEIGHT   (ROWS * ROW_HEIGHT + 2)
#define STATUS_Y      (LIST_Y + LIST_HEIGHT + 10)
#define BAR_HEIGHT    18
#define BUTTON_WIDTH  84
#define BUTTON_HEIGHT 26
#define BUTTON_Y      (STATUS_Y + LINE_HEIGHT + BAR_HEIGHT + 14)
#define HEIGHT        (BUTTON_Y + BUTTON_HEIGHT + MARGIN)

#define MAX_DISKS 32

static const char intro[] =
    "This installs inFlux on a hard disk or a USB stick. The computer can then be started from "
    "there, without the CD, and all files are kept when it is switched off. Everything that is on "
    "the disk now will be lost.";

struct entry {
    char name[DISK_NAME_SIZE], model[DISK_MODEL_SIZE];
    uint64_t size;
    /* Where it is mounted, or one of its partitions, or empty. */
    char path[64];
};

enum { BUTTON_CLOSE, BUTTON_INSTALL, BUTTON_COUNT }; /* from the right */

static struct application application;

static struct {
    struct window window;
    bool is_open;

    struct entry disks[MAX_DISKS];
    int count, selected; /* the latter is -1 if there is none */
    struct scrollbar bar; /* in rows */

    struct entry target;   /* the disk that the user is asked about */
    bool running, done;
    unsigned percent;
    char step[64];         /* what is being done */
    char line[256];        /* what has arrived of the output, until the line is complete */
    size_t line_length;
    char errors[256];

    int used, pressed; /* buttons, or -1 */
} installer;

/* --- The disks ------------------------------------------------------------- */

static bool is_part_of(const struct disk_info *partition, const char *disk)
{
    size_t length = strlen(disk);
    return partition->type == DISK_PARTITION && strncmp(partition->name, disk, length) == 0 &&
           partition->name[length] >= '0' && partition->name[length] <= '9';
}

/* Get all disks that could be used. Returns how many. */
static int read_disks(struct entry disks[MAX_DISKS])
{
    static struct disk_info disk;
    int count = 0;
    memset(disks, 0, MAX_DISKS * sizeof(*disks)); /* also what is between the fields */
    for (unsigned i = 0; disk_info(i, &disk) == 1; i++) {
        if (disk.type != DISK_HARD || disk.size == 0 || count == MAX_DISKS)
            continue;
        struct entry *entry = &disks[count++];
        strcpy(entry->name, disk.name);
        strcpy(entry->model, disk.model);
        entry->size = disk.size;
    }
    for (unsigned i = 0; disk_info(i, &disk) == 1; i++) {
        for (int j = 0; j < count && disk.path[0]; j++) {
            if (strcmp(disk.name, disks[j].name) == 0 || is_part_of(&disk, disks[j].name))
                snprintf(disks[j].path, sizeof(disks[j].path), "%s", disk.path);
        }
    }
    return count;
}

static void select_disk(int index)
{
    if (index >= installer.count)
        index = installer.count - 1;
    if (index < 0)
        index = installer.count > 0 ? 0 : -1;
    installer.selected = index;
    if (index >= 0 && index < installer.bar.position)
        scrollbar_move(&installer.bar, index);
    else if (index >= installer.bar.position + installer.bar.visible)
        scrollbar_move(&installer.bar, index - installer.bar.visible + 1);
    window_changed(&installer.window);
}

/* The user has chosen a disk, and is not interested in the last installation any more. */
static void choose_disk(int index)
{
    int before = installer.selected;
    select_disk(index);
    if (installer.selected != before)
        installer.done = false;
}

/* Look at the disks again, as they can be plugged in and mounted. The same one stays selected. */
static void refresh(void)
{
    static struct entry disks[MAX_DISKS];
    int count = read_disks(disks), selected = 0;
    if (count == installer.count && memcmp(disks, installer.disks, sizeof(disks)) == 0)
        return;
    for (int i = 0; i < count && installer.selected >= 0; i++) {
        if (strcmp(disks[i].name, installer.disks[installer.selected].name) == 0)
            selected = i;
    }
    memcpy(installer.disks, disks, sizeof(disks));
    installer.count = installer.bar.total = count;
    scrollbar_move(&installer.bar, installer.bar.position);
    select_disk(selected);
}

static void update(void)
{
    if (installer.is_open && !installer.running)
        refresh();
}

/* --- Installing ------------------------------------------------------------ */

static void finish(void)
{
    close(application.files[0]);
    application.file_count = 0;
    installer.running = false;
    window_set_modified(&installer.window, false);
    refresh();
    window_changed(&installer.window);
    if (installer.done)
        return;
    if (!installer.errors[0])
        strcpy(installer.errors, "The installation has been ended before it was complete.");
    dialog_error(&installer.window, installer.errors);
}

/* Lines that do not start with a number are errors. */
static void handle_line(void)
{
    const char *text = installer.line;
    unsigned percent = 0;
    for (; *text >= '0' && *text <= '9' && percent <= 100; text++)
        percent = percent * 10 + (unsigned)(*text - '0');
    if (text > installer.line && *text == ' ' && percent <= 100) {
        installer.percent = percent;
        installer.done = percent == 100;
        snprintf(installer.step, sizeof(installer.step), "%s", text + 1);
        window_changed(&installer.window);
        return;
    }
    text = installer.line;
    static const char program[] = "install: "; /* does not mean anything to the user */
    if (strncmp(text, program, sizeof(program) - 1) == 0)
        text += sizeof(program) - 1;
    size_t length = strlen(installer.errors);
    snprintf(installer.errors + length, sizeof(installer.errors) - length, "%s%s.",
             length > 0 ? " " : "", text);
}

/* Read what the other program has written. */
static void ready(void)
{
    char buffer[256];
    if (application.file_count == 0)
        return;
    int64_t count = read(application.files[0], buffer, sizeof(buffer));
    for (int64_t i = 0; i < count; i++) {
        if (buffer[i] != '\n') {
            if (installer.line_length < sizeof(installer.line) - 1)
                installer.line[installer.line_length++] = buffer[i];
            continue;
        }
        installer.line[installer.line_length] = '\0';
        installer.line_length = 0;
        handle_line();
    }
    if (count <= 0)
        finish();
}

static void install(struct window *window, const char *input)
{
    (void)input;
    refresh();
    const struct entry *target = &installer.target;
    bool found = false;
    for (int i = 0; i < installer.count; i++)
        found |= memcmp(&installer.disks[i], target, sizeof(*target)) == 0;
    if (!found) {
        char message[128];
        snprintf(message, sizeof(message),
                 "%s has been unplugged or changed in the meantime. Nothing has been done.",
                 target->name);
        dialog_error(window, message);
        return;
    }

    int output[2];
    int error = pipe(output);
    if (!error) {
        char *const arguments[] = { "install", "--progress", "-f", installer.target.name, NULL };
        int pid = spawn_in_group("/bin/install", arguments,
                                 (const int[]){ STDIN, output[1], output[1] }, GROUP_NEW);
        close(output[1]);
        if (pid < 0) {
            close(output[0]);
            error = pid;
        }
    }
    if (error) {
        char message[128];
        snprintf(message, sizeof(message), "The installation cannot be started: %s.",
                 error_text(error));
        dialog_error(window, message);
        return;
    }
    application.files[0] = output[0];
    application.file_count = 1;
    installer.running = true;
    installer.done = false;
    installer.percent = 0;
    installer.line_length = 0;
    installer.errors[0] = '\0';
    strcpy(installer.step, "Starting");
    window_set_modified(window, true); /* so there is a question before switching off */
    window_changed(window);
}

static bool can_install(void)
{
    return !installer.running && installer.selected >= 0 &&
           !installer.disks[installer.selected].path[0];
}

static void ask_to_install(void)
{
    if (!can_install())
        return;
    installer.target = installer.disks[installer.selected];
    const struct entry *target = &installer.target;
    char message[300], size[24];
    format_size(size, sizeof(size), target->size);
    snprintf(message, sizeof(message),
             "Erase %s (%s%s%s) and install inFlux there? Everything on it will be lost, including "
             "all partitions. This cannot be undone.",
             target->name, target->model, target->model[0] ? ", " : "", size);
    dialog_ask(&installer.window, "Install inFlux", message, NULL, "Erase", install);
}

static bool closing(struct window *window)
{
    if (!installer.running)
        return true;
    dialog_error(window, "inFlux is just being installed. Please wait until that is done.");
    return false;
}

/* --- Drawing --------------------------------------------------------------- */

static struct area list_area(void)
{
    int bar_width = installer.count > ROWS ? SCROLLBAR_WIDTH : 0;
    return (struct area){ MARGIN, LIST_Y, WIDTH - 2 * MARGIN - bar_width, LIST_HEIGHT };
}

static struct area bar_area(void)
{
    struct area list = list_area();
    return (struct area){ list.x + list.width, list.y, SCROLLBAR_WIDTH, list.height };
}

static struct area button_area(int button)
{
    return (struct area){ WIDTH - MARGIN - (button + 1) * BUTTON_WIDTH - button * 8, BUTTON_Y,
                          BUTTON_WIDTH, BUTTON_HEIGHT };
}

static void draw_lines(const char *text, int x, int y, int width)
{
    while (*text) {
        size_t length = line_length(&font_regular, text, width);
        draw_text(&font_regular, x, y, text, length, COLOUR_TEXT);
        text += length;
        while (*text == ' ')
            text++;
        y += LINE_HEIGHT;
    }
}

static void draw_shortened(int x, int y, const char *text, int width, uint32_t colour)
{
    char shown[128];
    if (width <= 0)
        return;
    shorten_text(&font_regular, text, width, shown, sizeof(shown));
    draw_text(&font_regular, x, y, shown, strlen(shown), colour);
}

static void draw_row(int index, struct area row)
{
    const struct entry *disk = &installer.disks[index];
    bool selected = index == installer.selected;
    uint32_t colour = selected ? COLOUR_SELECTED : COLOUR_TEXT;
    char size[24], text[128];
    if (selected)
        fill(row.x, row.y, row.width, row.height, COLOUR_SELECTION);
    draw_icon(strncmp(disk->name, "usb", 3) == 0 ? ICON_REMOVABLE : ICON_DISK, ICON_LARGE,
              row.x + 7, row.y + (ROW_HEIGHT - 32) / 2, !disk->path[0]);
    int x = row.x + 49;
    format_size(size, sizeof(size), disk->size);
    int right = row.x + row.width - 10 - text_width(&font_regular, size, strlen(size));
    draw_text(&font_regular, right, row.y + 5, size, strlen(size), colour);
    draw_text(&font_bold, x, row.y + 5, disk->name, strlen(disk->name), colour);
    int name_end = x + text_width(&font_bold, disk->name, strlen(disk->name)) + 10;
    draw_shortened(name_end, row.y + 5, disk->model, right - 10 - name_end, colour);
    if (strcmp(disk->path, "/") == 0)
        snprintf(text, sizeof(text), "This system is running from it");
    else if (disk->path[0])
        snprintf(text, sizeof(text), "In use, as it is mounted on %s", disk->path);
    else if (installer.done && strcmp(disk->name, installer.target.name) == 0)
        snprintf(text, sizeof(text), "inFlux is installed on it");
    else
        snprintf(text, sizeof(text), "Will be erased");
    draw_shortened(x, row.y + 21, text, row.x + row.width - 10 - x, colour);
}

static void draw_list(void)
{
    struct area list = list_area(), before = drawn_area();
    if (installer.count > ROWS)
        scrollbar_draw(&installer.bar, bar_area());
    fill(list.x, list.y, list.width, list.height, COLOUR_PAPER);
    draw_sunken(list.x, list.y, list.width, list.height);
    draw_only((struct area){ list.x + 1, list.y + 1, list.width - 2, list.height - 2 });
    for (int i = 0; i < ROWS && installer.bar.position + i < installer.count; i++)
        draw_row(installer.bar.position + i,
                 (struct area){ list.x + 1, list.y + 1 + i * ROW_HEIGHT, list.width - 2,
                                ROW_HEIGHT });
    if (installer.count == 0)
        draw_shortened(list.x + 14, list.y + 14, "There is no hard disk or USB stick.",
                       list.width - 28, COLOUR_TEXT);
    set_drawn_area(before);
}

static void draw_status(void)
{
    char text[160];
    const struct entry *disk = installer.selected >= 0 ? &installer.disks[installer.selected]
                                                       : NULL;
    if (installer.running)
        snprintf(text, sizeof(text), "%s...", installer.step);
    else if (installer.done)
        snprintf(text, sizeof(text), "inFlux is installed on %s. To use it, restart without the CD.",
                 installer.target.name);
    else if (disk && disk->path[0])
        snprintf(text, sizeof(text), "%s cannot be used while it is mounted.", disk->name);
    else
        snprintf(text, sizeof(text), "%s", disk ? "Choose the disk to install inFlux on." : "");
    draw_shortened(MARGIN, STATUS_Y, text, WIDTH - 2 * MARGIN, COLOUR_TEXT);
    if (!installer.running && !installer.done)
        return;
    int y = STATUS_Y + LINE_HEIGHT + 2, width = WIDTH - 2 * MARGIN;
    fill(MARGIN, y, width, BAR_HEIGHT, COLOUR_PAPER);
    draw_sunken(MARGIN, y, width, BAR_HEIGHT);
    fill(MARGIN + 2, y + 2, (width - 4) * (int)installer.percent / 100, BAR_HEIGHT - 4,
         COLOUR_SELECTION);
}

static void draw(struct window *window, int width, int height)
{
    (void)window;
    static const char *const names[BUTTON_COUNT] = { "Close", "Install..." };
    fill(0, 0, width, height, COLOUR_FACE);
    draw_icon(ICON_INSTALL, ICON_HUGE, MARGIN, MARGIN, true);
    draw_lines(intro, MARGIN + ICON_SIZE + 14, MARGIN, WIDTH - 2 * MARGIN - ICON_SIZE - 14);
    draw_list();
    draw_status();
    for (int i = 0; i < BUTTON_COUNT; i++) {
        bool enabled = i == BUTTON_CLOSE ? !installer.running : can_install();
        button_draw(button_area(i), names[i], i == (installer.done ? BUTTON_CLOSE : BUTTON_INSTALL),
                    enabled && i == installer.pressed, enabled);
    }
}

/* --- Input ----------------------------------------------------------------- */

static void use_button(int button)
{
    if (button == BUTTON_INSTALL)
        ask_to_install();
    else if (!installer.running)
        window_close(&installer.window);
}

static void handle_key(struct window *window, const struct key *key)
{
    (void)window;
    if (key->code == KEY_ENTER)
        use_button(installer.done ? BUTTON_CLOSE : BUTTON_INSTALL);
    else if (key->code == KEY_ESCAPE)
        use_button(BUTTON_CLOSE);
    else if (!installer.running && (key->code == KEY_UP || key->code == KEY_DOWN))
        choose_disk(installer.selected + (key->code == KEY_UP ? -1 : 1));
}

/* Let the buttons react to the pointer. Returns whether it is about them. The window can be closed
 * then. */
static bool use_buttons(const struct pointer *pointer)
{
    int button = -1;
    for (int i = 0; i < BUTTON_COUNT && pointer->action != POINTER_LEFT; i++) {
        if (area_contains(button_area(i), pointer->x, pointer->y))
            button = i;
    }
    bool is_left = pointer->button == BUTTON_LEFT;
    if (pointer->action == POINTER_PRESSED && is_left)
        installer.used = button;
    int pressed = pointer->held & BUTTON_LEFT && button == installer.used ? button : -1;
    if (pressed != installer.pressed)
        window_changed(&installer.window);
    installer.pressed = pressed;
    if (pointer->action == POINTER_RELEASED && is_left && installer.used >= 0) {
        int used = installer.used;
        installer.used = -1;
        if (used == button)
            use_button(button);
        return true;
    }
    return button >= 0 || installer.used >= 0;
}

static void handle_pointer(struct window *window, const struct pointer *pointer)
{
    if (!installer.bar.dragging && use_buttons(pointer))
        return;
    if (pointer->action == POINTER_LEFT)
        return;
    int before = installer.bar.position;
    if (installer.count > ROWS && scrollbar_pointer(&installer.bar, bar_area(), pointer)) {
        if (installer.bar.position != before)
            window_changed(window);
        return;
    }
    if (pointer->action != POINTER_PRESSED || pointer->button != BUTTON_LEFT ||
        installer.running || !area_contains(list_area(), pointer->x, pointer->y))
        return;
    int index = installer.bar.position + (pointer->y - LIST_Y - 1) / ROW_HEIGHT;
    if (index < installer.count)
        choose_disk(index);
}

/* --- The window ------------------------------------------------------------ */

static void closed(struct window *window)
{
    (void)window;
    installer.is_open = false;
}

static const struct window_type type = {
    .draw = draw,
    .key = handle_key,
    .pointer = handle_pointer,
    .closing = closing,
    .closed = closed,
};

int main(int argc, char **argv)
{
    (void)argv;
    if (argc > 1) {
        fdprintf(STDERR, "usage: installer\n");
        return 2;
    }
    gui_start("installer");
    if (show_window("installer"))
        return 0;
    installer.used = installer.pressed = installer.selected = -1;
    installer.is_open = true;
    installer.bar.visible = ROWS;
    window_open(&installer.window, &type, WIDTH, HEIGHT, "Install inFlux", NULL);
    window_set_identity(&installer.window, "installer");
    refresh();
    application = (struct application){ .update = update, .ready = ready };
    gui_run(&application);
    return 0;
}
