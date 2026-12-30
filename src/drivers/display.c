#include "drivers/display.h"

#include "abi/errno.h"
#include "arch/x86_64/timer.h"
#include "drivers/input.h"
#include "drivers/screen.h"
#include "fs/vfs.h"
#include "lib/string.h"
#include "proc/process.h"
#include "proc/spinlock.h"
#include "proc/thread.h"

#define MAX_EVENTS 256

static struct spinlock lock; /* protects everything below */
static bool in_use;
static struct wait_queue event_arrived;

/* Keys and the pointer. The indices run freely and wrap when used. */
static struct event events[MAX_EVENTS];
static size_t read_index, write_index;

/* The terminals that have changed, one bit for each. However much a terminal prints, this is just
 * one event until the program has asked for it. */
static uint64_t changed_terminals;

_Static_assert(MAX_OPEN_FILES <= 64, "there must be a bit for every terminal");

/* --- Events ---------------------------------------------------------------- */

static uint64_t milliseconds(void)
{
    return timer_ticks() * 1000 / TIMER_HZ;
}

/* Needs the lock. */
static void add_event(const struct event *event)
{
    /* If the program is that slow, it is better to lose what comes last. */
    if (write_index - read_index < MAX_EVENTS)
        events[write_index++ % MAX_EVENTS] = *event;
    wait_queue_wake_all(&event_arrived);
}

bool display_typed(const char *text, size_t length)
{
    struct event event = { .type = EVENT_KEY, .time = milliseconds() };
    if (length > sizeof(event.text))
        length = sizeof(event.text);
    event.length = (int)length;
    memcpy(event.text, text, length);

    uint64_t flags = spin_lock(&lock);
    bool taken = in_use;
    if (taken)
        add_event(&event);
    spin_unlock(&lock, flags);
    return taken;
}

void display_pointer(int x, int y, unsigned buttons, int wheel)
{
    struct event event = {
        .type = EVENT_POINTER,
        .time = milliseconds(),
        .x = x,
        .y = y,
        .buttons = buttons,
        .wheel = wheel,
    };
    uint64_t flags = spin_lock(&lock);
    struct event *last = &events[(write_index - 1) % MAX_EVENTS];
    if (!in_use) {
        /* Nobody is interested. */
    } else if (write_index > read_index && last->type == EVENT_POINTER &&
               last->buttons == buttons) {
        event.wheel += last->wheel; /* only where it is now matters, not the way there */
        *last = event;
    } else {
        add_event(&event);
    }
    spin_unlock(&lock, flags);
}

void display_terminal_changed(int id)
{
    uint64_t flags = spin_lock(&lock);
    changed_terminals |= 1ul << id;
    wait_queue_wake_all(&event_arrived);
    spin_unlock(&lock, flags);
}

int display_get_event(struct event *event, uint64_t tick)
{
    int result = -1;
    uint64_t flags = spin_lock(&lock);
    while (result == -1) {
        if (read_index != write_index) {
            *event = events[read_index++ % MAX_EVENTS];
            result = 1;
        } else if (changed_terminals) {
            int id = __builtin_ctzll(changed_terminals);
            changed_terminals &= ~(1ul << id);
            *event = (struct event){ .type = EVENT_TERMINAL, .terminal = id };
            event->time = milliseconds();
            result = 1;
        } else if (timer_ticks() >= tick) {
            result = 0;
        } else if (!wait_queue_sleep_until_interruptible(&event_arrived, &lock, tick)) {
            result = -EINTR;
        }
    }
    spin_unlock(&lock, flags);
    return result;
}

/* --- The device ------------------------------------------------------------ */

static void display_release(struct inode *inode)
{
    (void)inode;
    screen_give_back();
    uint64_t flags = spin_lock(&lock);
    in_use = false;
    spin_unlock(&lock, flags);
}

/* Events are more than bytes, so there is an own system call for them. */
static int64_t display_read(struct inode *inode, void *buffer, size_t count, uint64_t *offset)
{
    (void)inode;
    (void)buffer;
    (void)count;
    (void)offset;
    return -EINVAL;
}

static const struct inode_operations operations = {
    .release = display_release,
    .read = display_read,
};

static struct inode display;

int display_open(struct file **result)
{
    if (!screen_width())
        return -ENODEV;
    uint64_t flags = spin_lock(&lock);
    bool busy = in_use;
    in_use = true;
    if (!busy) {
        read_index = write_index;
        changed_terminals = 0;
    }
    spin_unlock(&lock, flags);
    if (busy)
        return -EBUSY;

    screen_take();
    input_center_pointer();
    display = (struct inode){ &operations, INODE_DEVICE, 1 };
    return vfs_open_inode(&display, O_RDONLY, result); /* if this fails, it releases it */
}

bool display_is(const struct file *file)
{
    return file->inode == &display;
}
