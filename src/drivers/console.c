#include "drivers/console.h"

#include <stddef.h>
#include <stdint.h>

#include "abi/errno.h"
#include "drivers/screen.h"
#include "drivers/terminal.h"
#include "fs/vfs.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "proc/process.h"
#include "proc/spinlock.h"
#include "proc/thread.h"

#define CTRL(letter) ((letter) & 0x1F)

#define TYPED_SIZE 256
#define MAX_GROUPS 64
#define LINE_SIZE  1024
#define TAB_WIDTH  8

/* Lines that a window keeps after they have left the screen. */
#define HISTORY 1000

struct console {
    struct inode device; /* what programs have open */

    struct spinlock lock; /* protects the next three groups */

    /* What nobody has read yet. The indices run freely and wrap when used. */
    char typed[TYPED_SIZE];
    size_t read_index, write_index;
    struct wait_queue input_arrived;
    bool drop_line; /* the rest of the entered line below is not to be read any more */
    enum console_mode input_mode;

    /* The process groups that have the console: the last one is in the foreground, and each of
     * the others has passed it on to the next. */
    int groups[MAX_GROUPS];
    int group_count;

    /* Only one process at a time reads, or two could get parts of the same line. This is not a
     * mutex because it must be possible to kill those that wait. */
    bool reading;
    struct wait_queue turns;

    /* Used only by the process whose turn it is to read. */
    char line[LINE_SIZE];
    size_t line_length, line_used; /* the program may take it in parts */

    /* The rest is not used by the main console, whose output goes to the screen. */
    struct inode window; /* what the program that shows it has open */
    struct spinlock terminal_lock; /* protects the rest */
    bool changed; /* since the window has looked at it */
    struct terminal terminal;
    bool closed, unused; /* nobody has the window, or the device, open any more */
    unsigned sides;      /* how many of these two still need this structure; not protected */
};

static bool is_main(const struct console *console)
{
    return console == console_main();
}

/* --- Output ---------------------------------------------------------------- */

/* Printing disables interrupts, so long output is split up. */
#define PRINT_CHUNK 128

/* Tell the window that there is something new. Needs the lock of the terminal. */
static void set_changed(struct console *console)
{
    if (!console->changed)
        vfs_ready_changed();
    console->changed = true;
}

static void print(struct console *console, const char *text, size_t length)
{
    if (is_main(console)) {
        kwrite(text, length);
        return;
    }
    uint64_t flags = spin_lock(&console->terminal_lock);
    if (!console->closed) {
        terminal_write(&console->terminal, text, length);
        set_changed(console);
    }
    spin_unlock(&console->terminal_lock, flags);
}

void console_notify(struct console *console, const char *text, size_t length)
{
    if (!is_main(console)) /* the kernel's own messages are there anyway */
        print(console, text, length);
}

/* --- Typed characters ------------------------------------------------------ */

/* Needs the lock. */
static bool in_foreground(const struct console *console, int group)
{
    return console->group_count > 0 && console->groups[console->group_count - 1] == group;
}

static void type_character(struct console *console, char c)
{
    uint64_t flags = spin_lock(&console->lock);
    int victims = 0;
    if (c == CTRL('C') && console->input_mode == CONSOLE_LINE_MODE && console->group_count > 0)
        victims = console->groups[console->group_count - 1];
    if (victims) {
        console->read_index = console->write_index; /* this was meant for them as well */
        console->drop_line = true;
    } else if (console->write_index - console->read_index < TYPED_SIZE) {
        console->typed[console->write_index++ % TYPED_SIZE] = c;
    }
    spin_unlock(&console->lock, flags);

    if (victims) {
        print(console, "^C", 2);
        process_kill_group(victims);
    }
}

void console_input(struct console *console, const char *text, size_t length)
{
    for (size_t i = 0; i < length; i++)
        type_character(console, text[i]);
    wait_queue_wake_all(&console->input_arrived);
    vfs_ready_changed();
}

/* Why a process has to stop reading, apart from -EINTR if it is being killed. */
#define NOT_IN_FOREGROUND (-1)

/* Take up to `count` characters, waiting only if there are none yet. Returns how many, or one of
 * the two reasons to stop. */
static int64_t take_typed(struct console *console, char *buffer, size_t count)
{
    int group = process_current()->group;
    int64_t result = 0;
    uint64_t flags = spin_lock(&console->lock);
    while (result == 0) {
        if (!in_foreground(console, group)) {
            result = NOT_IN_FOREGROUND;
        } else if (console->read_index == console->write_index) {
            if (!wait_queue_sleep_interruptible(&console->input_arrived, &console->lock))
                result = -EINTR;
        } else {
            while ((size_t)result < count && console->read_index != console->write_index)
                buffer[result++] = console->typed[console->read_index++ % TYPED_SIZE];
        }
    }
    spin_unlock(&console->lock, flags);
    return result;
}

/* --- Line editing ---------------------------------------------------------- */

/* How many columns the first `length` characters take up when echoed. */
static unsigned echo_width(const struct console *console, size_t length)
{
    unsigned width = 0;
    for (size_t i = 0; i < length; i++) {
        if (console->line[i] == '\t')
            width += TAB_WIDTH - width % TAB_WIDTH;
        else
            width += console->line[i] < ' ' ? 2 : 1;
    }
    return width;
}

static void append(struct console *console, char c)
{
    static const char blanks[] = "        "; /* TAB_WIDTH */
    unsigned width = echo_width(console, console->line_length);
    console->line[console->line_length++] = c;
    if (c == '\t')
        print(console, blanks, echo_width(console, console->line_length) - width);
    else if (c < ' ' && c != '\n')
        print(console, (char[]){ '^', c + '@' }, 2);
    else
        print(console, &c, 1);
}

static void erase_last(struct console *console)
{
    unsigned width = echo_width(console, console->line_length--);
    for (; width > echo_width(console, console->line_length); width--)
        print(console, "\b \b", 3);
}

/* Let the user type a line. Returns 0, or why the process has to stop reading. */
static int edit_line(struct console *console)
{
    console->line_length = console->line_used = 0;
    for (;;) {
        char c;
        int64_t result = take_typed(console, &c, 1);
        if (result < 0) {
            console->line_length = 0; /* nobody is going to finish it */
            return (int)result;
        }
        switch (c) {
        case CTRL('D'):
            return 0;
        case '\b':
            if (console->line_length > 0)
                erase_last(console);
            break;
        case CTRL('U'):
            while (console->line_length > 0)
                erase_last(console);
            break;
        case '\n':
            append(console, c);
            return 0;
        default:
            if (console->line_length < LINE_SIZE - 1) /* leave room for the newline */
                append(console, c);
        }
    }
}

/* --- The device ------------------------------------------------------------ */

static struct console *console_of_device(const struct inode *inode)
{
    return (struct console *)((char *)inode - offsetof(struct console, device));
}

/* Wait until the running process may read. Returns false if it is being killed. */
static bool take_turn(struct console *console)
{
    int group = process_current()->group;
    uint64_t flags = spin_lock(&console->lock);
    bool killed = false;
    while ((console->reading || !in_foreground(console, group)) && !killed)
        killed = !wait_queue_sleep_interruptible(&console->turns, &console->lock);
    if (!killed) {
        console->reading = true;
        if (console->drop_line)
            console->line_length = console->line_used = 0;
        console->drop_line = false;
    }
    spin_unlock(&console->lock, flags);
    return !killed;
}

static void end_turn(struct console *console)
{
    uint64_t flags = spin_lock(&console->lock);
    console->reading = false;
    wait_queue_wake_all(&console->turns);
    spin_unlock(&console->lock, flags);
}

static int64_t read_line(struct console *console, char *buffer, size_t count)
{
    if (console->line_used == console->line_length) {
        int error = edit_line(console);
        if (error)
            return error;
    }
    size_t left = console->line_length - console->line_used;
    if (count > left)
        count = left;
    memcpy(buffer, console->line + console->line_used, count);
    console->line_used += count;
    return (int64_t)count;
}

static int64_t console_read(struct inode *inode, void *buffer, size_t count, uint64_t *offset)
{
    (void)offset;
    struct console *console = console_of_device(inode);
    if (count == 0)
        return 0;
    int64_t result;
    do {
        if (!take_turn(console))
            return -EINTR;
        if (console->line_used < console->line_length ||
            __atomic_load_n(&console->input_mode, __ATOMIC_RELAXED) == CONSOLE_LINE_MODE)
            result = read_line(console, buffer, count);
        else
            result = take_typed(console, buffer, count);
        end_turn(console);
    } while (result == NOT_IN_FOREGROUND);
    return result;
}

static int64_t console_write(struct inode *inode, const void *buffer, size_t count,
                             uint64_t *offset, bool append_only)
{
    (void)offset;
    (void)append_only;
    const char *text = buffer;
    for (size_t done = 0; done < count;) {
        size_t chunk = count - done < PRINT_CHUNK ? count - done : PRINT_CHUNK;
        print(console_of_device(inode), text + done, chunk);
        done += chunk;
    }
    return (int64_t)count;
}

/* In line mode, this just means that the user has started to type. */
static bool console_is_ready(struct inode *inode)
{
    struct console *console = console_of_device(inode);
    uint64_t flags = spin_lock(&console->lock);
    bool ready = in_foreground(console, process_current()->group) &&
                 (console->read_index != console->write_index ||
                  (console->line_used < console->line_length && !console->drop_line));
    spin_unlock(&console->lock, flags);
    return ready;
}

static void console_status(struct inode *inode, struct file_status *status)
{
    (void)inode;
    *status = (struct file_status){ .type = INODE_DEVICE };
}

/* Free a console once neither side of it is needed any more. */
static void release_side(struct console *console)
{
    if (__atomic_sub_fetch(&console->sides, 1, __ATOMIC_ACQ_REL) > 0)
        return;
    kfree(console->terminal.cells);
    kfree(console);
}

static void release_device(struct inode *inode)
{
    struct console *console = console_of_device(inode);
    uint64_t flags = spin_lock(&console->terminal_lock);
    console->unused = true;
    if (!console->closed)
        set_changed(console); /* the window can be closed now */
    spin_unlock(&console->terminal_lock, flags);
    release_side(console);
}

static const struct inode_operations operations = {
    .read = console_read,
    .write = console_write,
    .status = console_status,
    .is_ready = console_is_ready,
    .release = release_device,
};

/* The one reference held from the start keeps this from ever being released. */
static struct console main_console = {
    .device = {
        .operations = &operations,
        .type = INODE_DEVICE,
        .references = 1,
    },
};

struct console *console_main(void)
{
    return &main_console;
}

int console_open(struct file **result)
{
    console_get(&main_console);
    return vfs_open_inode(&main_console.device, O_RDWR, result);
}

struct console *console_from_file(const struct file *file)
{
    return file->inode->operations == &operations ? console_of_device(file->inode) : NULL;
}

void console_get(struct console *console)
{
    inode_get(&console->device);
}

void console_put(struct console *console)
{
    inode_put(&console->device);
}

/* --- Windows --------------------------------------------------------------- */

static struct console *console_of_window(const struct inode *inode)
{
    return (struct console *)((char *)inode - offsetof(struct console, window));
}

static int64_t window_write(struct inode *inode, const void *buffer, size_t count,
                            uint64_t *offset, bool append_only)
{
    (void)offset;
    (void)append_only;
    console_input(console_of_window(inode), buffer, count);
    return (int64_t)count;
}

static void release_window(struct inode *inode)
{
    struct console *console = console_of_window(inode);
    uint64_t flags = spin_lock(&console->terminal_lock);
    console->closed = true;
    spin_unlock(&console->terminal_lock, flags);
    /* A process that is just being started is either killed by this, or notices by itself. */
    process_kill_all_on(console);
    release_side(console);
}

static bool window_is_ready(struct inode *inode)
{
    struct console *console = console_of_window(inode);
    uint64_t flags = spin_lock(&console->terminal_lock);
    bool ready = console->changed;
    spin_unlock(&console->terminal_lock, flags);
    return ready;
}

static const struct inode_operations window_operations = {
    .is_ready = window_is_ready,
    .write = window_write,
    .release = release_window,
};

struct console *console_from_window(const struct file *file)
{
    return file->inode->operations == &window_operations ? console_of_window(file->inode) : NULL;
}

static struct terminal_cell *allocate_cells(int columns, int rows)
{
    if (columns < 1 || columns > TERMINAL_MAX_COLUMNS || rows < 1 || rows > TERMINAL_MAX_ROWS)
        return NULL;
    return kmalloc((size_t)columns * (size_t)(rows + HISTORY) * sizeof(struct terminal_cell));
}

int console_create(int columns, int rows, struct file **window, struct file **result)
{
    struct console *console = kmalloc(sizeof(*console));
    struct terminal_cell *cells = allocate_cells(columns, rows);
    if (!console || !cells) {
        kfree(console);
        kfree(cells);
        return -ENOMEM;
    }
    memset(console, 0, sizeof(*console));
    console->device = (struct inode){ &operations, INODE_DEVICE, 1 };
    console->window = (struct inode){ &window_operations, INODE_DEVICE, 1 };
    console->sides = 2;
    terminal_init(&console->terminal, cells, (unsigned)columns, (unsigned)rows,
                  (unsigned)rows + HISTORY);

    /* Even if this fails, it takes over the reference and so closes that side. */
    int error = vfs_open_inode(&console->window, O_WRONLY, window);
    if (error) {
        console_put(console);
        return error;
    }
    error = vfs_open_inode(&console->device, O_RDWR, result);
    if (error)
        vfs_close(*window);
    return error;
}

int console_resize(struct console *console, int columns, int rows)
{
    struct terminal_cell *cells = allocate_cells(columns, rows);
    if (!cells)
        return -ENOMEM;
    uint64_t flags = spin_lock(&console->terminal_lock);
    struct terminal_cell *old_cells = console->terminal.cells;
    terminal_resize(&console->terminal, cells, (unsigned)columns, (unsigned)rows,
                    (unsigned)rows + HISTORY);
    set_changed(console);
    spin_unlock(&console->terminal_lock, flags);
    kfree(old_cells);
    return 0;
}

void console_start_reading(struct console *console)
{
    uint64_t flags = spin_lock(&console->terminal_lock);
    console->changed = false;
    spin_unlock(&console->terminal_lock, flags);
}

void console_read_screen(struct console *console, int row, struct terminal_cell *cells,
                         struct terminal_state *state)
{
    uint64_t flags = spin_lock(&console->terminal_lock);
    const struct terminal *terminal = &console->terminal;
    *state = (struct terminal_state){
        .columns = (int)terminal->columns,
        .rows = (int)terminal->rows,
        .cursor_column = (int)terminal->cursor_column,
        .cursor_row = (int)terminal->cursor_row,
        .history = (int)terminal->history,
        .in_use = !console->unused,
        .scrolled = terminal->scrolled,
    };
    if (row >= -state->history && row < state->rows) {
        memcpy(cells, terminal_line(terminal, row), terminal->columns * sizeof(*cells));
    } else {
        for (unsigned i = 0; i < terminal->columns; i++)
            cells[i] = (struct terminal_cell){ .character = ' ' };
    }
    spin_unlock(&console->terminal_lock, flags);
}

bool console_is_closed(struct console *console)
{
    return __atomic_load_n(&console->closed, __ATOMIC_ACQUIRE);
}

/* --- State ----------------------------------------------------------------- */

void console_get_info(struct console *console, struct console_info *info)
{
    if (is_main(console)) {
        struct screen_info screen = screen_get_info();
        info->columns = (int)screen.columns;
        info->rows = (int)screen.rows;
        info->cursor_column = (int)screen.cursor_column;
    } else {
        uint64_t flags = spin_lock(&console->terminal_lock);
        info->columns = (int)console->terminal.columns;
        info->rows = (int)console->terminal.rows;
        info->cursor_column = (int)console->terminal.cursor_column;
        spin_unlock(&console->terminal_lock, flags);
    }

    uint64_t flags = spin_lock(&console->lock);
    info->foreground = in_foreground(console, process_current()->group);
    spin_unlock(&console->lock, flags);
}

int console_set_mode(struct console *console, enum console_mode mode)
{
    uint64_t flags = spin_lock(&console->lock);
    bool allowed = in_foreground(console, process_current()->group);
    if (allowed)
        console->input_mode = mode;
    spin_unlock(&console->lock, flags);
    return allowed ? 0 : -EPERM;
}

/* Returns how many of the first `count` groups there are up to `group`, or 0 if it is not one of
 * them. Needs the lock. */
static int count_up_to(const struct console *console, int group, int count)
{
    while (count > 0 && console->groups[count - 1] != group)
        count--;
    return count;
}

int console_set_foreground(struct console *console, int by, int group, enum console_mode mode)
{
    int error = 0;
    uint64_t flags = spin_lock(&console->lock);
    int kept = count_up_to(console, by, console->group_count);
    if (by != 0 && kept == 0 && console->group_count > 0) {
        error = -EPERM;
    } else if (count_up_to(console, group, kept) > 0) {
        console->group_count = count_up_to(console, group, kept);
    } else if (kept == MAX_GROUPS) {
        error = -ENOMEM;
    } else {
        console->groups[kept] = group;
        console->group_count = kept + 1;
    }
    if (!error) {
        console->input_mode = mode;
        wait_queue_wake_all(&console->turns);
        wait_queue_wake_all(&console->input_arrived);
        vfs_ready_changed();
    }
    spin_unlock(&console->lock, flags);
    return error;
}
