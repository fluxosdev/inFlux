#include "drivers/display.h"

#include "abi/errno.h"
#include "arch/x86_64/timer.h"
#include "drivers/gpu.h"
#include "drivers/input.h"
#include "drivers/screen.h"
#include "fs/channel.h"
#include "fs/vfs.h"
#include "lib/string.h"
#include "proc/spinlock.h"
#include "proc/thread.h"

#define MAX_EVENTS      256
#define MAX_CONNECTIONS 16

static struct spinlock lock; /* protects everything below */
static bool in_use;
static struct wait_queue event_arrived;

/* Keys and the pointer. The indices run freely and wrap when used. */
static struct event events[MAX_EVENTS];
static size_t read_index, write_index;

/* The ends of channels for programs that want to have windows, and are still to be accepted. */
static struct file *connections[MAX_CONNECTIONS];
static int connection_count;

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
    vfs_ready_changed();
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

int display_get_event(struct event *event, uint64_t tick)
{
    int result = -1;
    uint64_t flags = spin_lock(&lock);
    while (result == -1) {
        if (read_index != write_index) {
            *event = events[read_index++ % MAX_EVENTS];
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
    gpu_finish(); /* or it could still draw over the text */
    screen_give_back();
    struct file *unused[MAX_CONNECTIONS]; /* the next program can already get new ones */
    uint64_t flags = spin_lock(&lock);
    in_use = false;
    int count = connection_count;
    connection_count = 0;
    memcpy(unused, connections, (size_t)count * sizeof(unused[0]));
    spin_unlock(&lock, flags);
    for (int i = 0; i < count; i++)
        vfs_close(unused[i]);
}

static bool display_is_ready(struct inode *inode)
{
    (void)inode;
    uint64_t flags = spin_lock(&lock);
    bool ready = read_index != write_index || connection_count > 0;
    spin_unlock(&lock, flags);
    return ready;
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
    .is_ready = display_is_ready,
};

static struct inode display;

int display_open(struct file **result)
{
    if (!screen_width())
        return -ENODEV;
    uint64_t flags = spin_lock(&lock);
    bool busy = in_use;
    in_use = true;
    if (!busy)
        read_index = write_index;
    spin_unlock(&lock, flags);
    if (busy)
        return -EBUSY;

    screen_take();
    input_center_pointer();
    display = (struct inode){ &operations, INODE_DEVICE, 1 };
    return vfs_open_inode(&display, O_RDONLY, result); /* if this fails, it releases it */
}

int display_resize(int64_t width, int64_t height)
{
    int error = screen_resize(width, height);
    input_limit_pointer();
    return error;
}

bool display_is(const struct file *file)
{
    return file->inode == &display;
}

/* --- Programs with windows ------------------------------------------------- */

int display_connect(struct file **result)
{
    struct file *server;
    int error = channel_open(&server, result);
    if (error)
        return error;
    uint64_t flags = spin_lock(&lock);
    if (!in_use)
        error = -ENODEV;
    else if (connection_count == MAX_CONNECTIONS)
        error = -EBUSY;
    else
        connections[connection_count++] = server;
    vfs_ready_changed();
    spin_unlock(&lock, flags);
    if (error) {
        vfs_close(server);
        vfs_close(*result);
    }
    return error;
}

int display_accept(struct file **result)
{
    uint64_t flags = spin_lock(&lock);
    int error = connection_count > 0 ? 0 : -EAGAIN;
    if (!error) {
        *result = connections[0];
        connection_count--;
        memmove(connections, connections + 1, (size_t)connection_count * sizeof(connections[0]));
    }
    spin_unlock(&lock, flags);
    return error;
}
