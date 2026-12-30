#include "drivers/console.h"

#include <stddef.h>
#include <stdint.h>

#include "abi/errno.h"
#include "drivers/terminal.h"
#include "fs/vfs.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "proc/process.h"
#include "proc/spinlock.h"
#include "proc/thread.h"

#define CTRL(letter) ((letter) & 0x1F)

/* --- Typed characters ------------------------------------------------------ */

#define TYPED_SIZE 256

static struct spinlock lock; /* protects this section and the turns below */

/* What nobody has read yet. The indices run freely and wrap when used. */
static char typed[TYPED_SIZE];
static size_t read_index, write_index;
static struct wait_queue input_arrived;
static bool drop_line; /* the rest of the entered line below is not to be read any more */

static enum console_mode input_mode;

/* The process groups that have the console: the last one is in the foreground, and each of the
 * others has passed it on to the next. */
#define MAX_GROUPS 64
static int groups[MAX_GROUPS];
static int group_count;

/* Needs the lock. */
static bool in_foreground(int group)
{
    return group_count > 0 && groups[group_count - 1] == group;
}

void console_input(char c)
{
    uint64_t flags = spin_lock(&lock);
    int victims = 0;
    if (c == CTRL('C') && input_mode == CONSOLE_LINE_MODE && group_count > 0)
        victims = groups[group_count - 1];
    if (victims) {
        read_index = write_index; /* this was meant for them as well */
        drop_line = true;
    } else if (write_index - read_index < TYPED_SIZE) {
        typed[write_index++ % TYPED_SIZE] = c;
    }
    spin_unlock(&lock, flags);

    if (victims) {
        kwrite("^C", 2);
        process_kill_group(victims);
    } else {
        wait_queue_wake_all(&input_arrived);
    }
}

/* Why a process has to stop reading, apart from -EINTR if it is being killed. */
#define NOT_IN_FOREGROUND (-1)

/* Take up to `count` characters, waiting only if there are none yet. Returns how many, or one of
 * the two reasons to stop. */
static int64_t take_typed(char *buffer, size_t count)
{
    int group = process_current()->group;
    int64_t result = 0;
    uint64_t flags = spin_lock(&lock);
    while (result == 0) {
        if (!in_foreground(group)) {
            result = NOT_IN_FOREGROUND;
        } else if (read_index == write_index) {
            if (!wait_queue_sleep_interruptible(&input_arrived, &lock))
                result = -EINTR;
        } else {
            while ((size_t)result < count && read_index != write_index)
                buffer[result++] = typed[read_index++ % TYPED_SIZE];
        }
    }
    spin_unlock(&lock, flags);
    return result;
}

/* --- Line editing ---------------------------------------------------------- */

#define LINE_SIZE 1024
#define TAB_WIDTH 8

/* Used only by the process whose turn it is to read. */
static char line[LINE_SIZE];
static size_t line_length, line_used; /* the program may take it in parts */

/* How many columns the first `length` characters take up when echoed. */
static unsigned echo_width(size_t length)
{
    unsigned width = 0;
    for (size_t i = 0; i < length; i++) {
        if (line[i] == '\t')
            width += TAB_WIDTH - width % TAB_WIDTH;
        else
            width += line[i] < ' ' ? 2 : 1;
    }
    return width;
}

static void append(char c)
{
    unsigned width = echo_width(line_length);
    line[line_length++] = c;
    if (c == '\n')
        kprintf("\n");
    else if (c == '\t')
        kprintf("%*s", (int)(echo_width(line_length) - width), "");
    else if (c < ' ')
        kprintf("^%c", c + '@');
    else
        kprintf("%c", c);
}

static void erase_last(void)
{
    unsigned width = echo_width(line_length--);
    for (; width > echo_width(line_length); width--)
        kprintf("\b \b");
}

/* Let the user type a line. Returns 0, or why the process has to stop reading. */
static int edit_line(void)
{
    line_length = line_used = 0;
    for (;;) {
        char c;
        int64_t result = take_typed(&c, 1);
        if (result < 0) {
            line_length = 0; /* nobody is going to finish it */
            return (int)result;
        }
        switch (c) {
        case CTRL('D'):
            return 0;
        case '\b':
            if (line_length > 0)
                erase_last();
            break;
        case CTRL('U'):
            while (line_length > 0)
                erase_last();
            break;
        case '\n':
            append(c);
            return 0;
        default:
            if (line_length < LINE_SIZE - 1) /* leave room for the newline */
                append(c);
        }
    }
}

/* --- The device ------------------------------------------------------------ */

/* Printing disables interrupts, so long output is split up. */
#define PRINT_CHUNK 128

/* Only one process at a time reads, or two could get parts of the same line. This is not a
 * mutex because it must be possible to kill those that wait. */
static bool reading;
static struct wait_queue turns;

/* Wait until the running process may read. Returns false if it is being killed. */
static bool take_turn(void)
{
    int group = process_current()->group;
    uint64_t flags = spin_lock(&lock);
    bool killed = false;
    while ((reading || !in_foreground(group)) && !killed)
        killed = !wait_queue_sleep_interruptible(&turns, &lock);
    if (!killed) {
        reading = true;
        if (drop_line)
            line_length = line_used = 0;
        drop_line = false;
    }
    spin_unlock(&lock, flags);
    return !killed;
}

static void end_turn(void)
{
    uint64_t flags = spin_lock(&lock);
    reading = false;
    wait_queue_wake_all(&turns);
    spin_unlock(&lock, flags);
}

static int64_t read_line(char *buffer, size_t count)
{
    if (line_used == line_length) {
        int error = edit_line();
        if (error)
            return error;
    }
    size_t left = line_length - line_used;
    if (count > left)
        count = left;
    memcpy(buffer, line + line_used, count);
    line_used += count;
    return (int64_t)count;
}

static int64_t console_read(struct inode *inode, void *buffer, size_t count, uint64_t *offset)
{
    (void)inode;
    (void)offset;
    if (count == 0)
        return 0;
    int64_t result;
    do {
        if (!take_turn())
            return -EINTR;
        if (line_used < line_length ||
            __atomic_load_n(&input_mode, __ATOMIC_RELAXED) == CONSOLE_LINE_MODE)
            result = read_line(buffer, count);
        else
            result = take_typed(buffer, count);
        end_turn();
    } while (result == NOT_IN_FOREGROUND);
    return result;
}

static int64_t console_write(struct inode *inode, const void *buffer, size_t count,
                             uint64_t *offset, bool append_only)
{
    (void)inode;
    (void)offset;
    (void)append_only;
    const char *text = buffer;
    for (size_t done = 0; done < count;) {
        size_t chunk = count - done < PRINT_CHUNK ? count - done : PRINT_CHUNK;
        kwrite(text + done, chunk);
        done += chunk;
    }
    return (int64_t)count;
}

static void console_status(struct inode *inode, struct file_status *status)
{
    (void)inode;
    *status = (struct file_status){ .type = INODE_DEVICE };
}

static const struct inode_operations operations = {
    .read = console_read,
    .write = console_write,
    .status = console_status,
};

/* The one reference held from the start keeps this from ever being released. */
static struct inode console = {
    .operations = &operations,
    .type = INODE_DEVICE,
    .references = 1,
};

int console_open(struct file **result)
{
    inode_get(&console);
    return vfs_open_inode(&console, O_RDWR, result);
}

bool console_is(const struct file *file)
{
    return file->inode == &console;
}

void console_get_info(struct console_info *info)
{
    struct terminal_info terminal = terminal_get_info();
    info->columns = (int)terminal.columns;
    info->rows = (int)terminal.rows;
    info->cursor_column = (int)terminal.cursor_column;

    uint64_t flags = spin_lock(&lock);
    info->foreground = in_foreground(process_current()->group);
    spin_unlock(&lock, flags);
}

int console_set_mode(enum console_mode mode)
{
    uint64_t flags = spin_lock(&lock);
    bool allowed = in_foreground(process_current()->group);
    if (allowed)
        input_mode = mode;
    spin_unlock(&lock, flags);
    return allowed ? 0 : -EPERM;
}

/* Returns how many of the first `count` groups there are up to `group`, or 0 if it is not one of
 * them. Needs the lock. */
static int count_up_to(int group, int count)
{
    while (count > 0 && groups[count - 1] != group)
        count--;
    return count;
}

int console_set_foreground(int by, int group, enum console_mode mode)
{
    int error = 0;
    uint64_t flags = spin_lock(&lock);
    int kept = count_up_to(by, group_count);
    if (by != 0 && kept == 0) {
        error = -EPERM;
    } else if (count_up_to(group, kept) > 0) {
        group_count = count_up_to(group, kept);
    } else if (kept == MAX_GROUPS) {
        error = -ENOMEM;
    } else {
        groups[kept] = group;
        group_count = kept + 1;
    }
    if (!error) {
        input_mode = mode;
        wait_queue_wake_all(&turns);
        wait_queue_wake_all(&input_arrived);
    }
    spin_unlock(&lock, flags);
    return error;
}
