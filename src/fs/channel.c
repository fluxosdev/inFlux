#include "fs/channel.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/errno.h"
#include "abi/syscall.h"
#include "fs/vfs.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "proc/spinlock.h"
#include "proc/thread.h"

struct message {
    struct message *next;
    size_t size;
    char data[];
};

_Static_assert(CHANNEL_SIZE >= 2 * (MAX_TRANSFER + sizeof(struct message)),
               "large messages have to fit");

struct end {
    struct inode inode;
    struct channel *channel;
    struct end *other;
    bool waits;

    /* Protected by the lock of the channel. */
    bool closed;
    struct message *first, *last; /* those that have been written to the other end */
    size_t used;                  /* what they count for CHANNEL_SIZE */
    struct wait_queue changed;    /* something has happened that this end could wait for */
};

struct channel {
    struct spinlock lock;
    struct end ends[2];
};

static struct end *end_of(struct inode *inode)
{
    return (struct end *)((char *)inode - offsetof(struct end, inode));
}

static void wake(struct end *end)
{
    wait_queue_wake_all(&end->changed);
    vfs_ready_changed();
}

/* Needs the lock. Returns 0, or why it is no use to go on. */
static int wait_for_other(struct end *end)
{
    if (!end->waits)
        return -EAGAIN;
    return wait_queue_sleep_interruptible(&end->changed, &end->channel->lock) ? 0 : -EINTR;
}

static int64_t channel_read(struct inode *inode, void *buffer, size_t count, uint64_t *offset)
{
    (void)offset;
    struct end *end = end_of(inode);
    struct message *message;
    int error = 0;
    uint64_t flags = spin_lock(&end->channel->lock);
    while (!(message = end->first) && !end->other->closed && !error)
        error = wait_for_other(end);
    if (message && message->size > count)
        error = -EINVAL;
    if (message && !error) {
        end->first = message->next;
        end->used -= sizeof(*message) + message->size;
        wake(end->other); /* it may have more */
    }
    spin_unlock(&end->channel->lock, flags);
    if (!message || error)
        return error;
    memcpy(buffer, message->data, message->size);
    int64_t size = (int64_t)message->size;
    kfree(message);
    return size;
}

static int64_t channel_write(struct inode *inode, const void *buffer, size_t count,
                             uint64_t *offset, bool append)
{
    (void)offset;
    (void)append;
    struct end *end = end_of(inode), *other = end->other;
    if (count == 0)
        return -EINVAL; /* reading that would look like the end */
    struct message *message = kmalloc(sizeof(*message) + count);
    if (!message)
        return -ENOMEM;
    message->next = NULL;
    message->size = count;
    memcpy(message->data, buffer, count);

    int error = 0;
    uint64_t flags = spin_lock(&end->channel->lock);
    while (!other->closed && other->used + sizeof(*message) + count > CHANNEL_SIZE && !error)
        error = wait_for_other(end);
    if (!error && other->closed)
        error = -EPIPE;
    if (!error) {
        if (other->first)
            other->last->next = message;
        else
            other->first = message;
        other->last = message;
        other->used += sizeof(*message) + count;
        wake(other);
    }
    spin_unlock(&end->channel->lock, flags);
    if (error)
        kfree(message);
    return error ? error : (int64_t)count;
}

static bool channel_is_ready(struct inode *inode)
{
    struct end *end = end_of(inode);
    uint64_t flags = spin_lock(&end->channel->lock);
    bool ready = end->first || end->other->closed;
    spin_unlock(&end->channel->lock, flags);
    return ready;
}

/* The channel goes away with its second end. */
static void channel_release(struct inode *inode)
{
    struct end *end = end_of(inode);
    struct channel *channel = end->channel;
    uint64_t flags = spin_lock(&channel->lock);
    end->closed = true;
    struct message *message = end->first;
    end->first = NULL;
    bool unused = end->other->closed;
    if (!unused)
        wake(end->other);
    spin_unlock(&channel->lock, flags);

    for (struct message *next; message; message = next) {
        next = message->next;
        kfree(message);
    }
    if (unused)
        kfree(channel);
}

static const struct inode_operations operations = {
    .read = channel_read,
    .write = channel_write,
    .is_ready = channel_is_ready,
    .release = channel_release,
};

int channel_open(struct file **server, struct file **program)
{
    struct channel *channel = kmalloc(sizeof(*channel));
    if (!channel)
        return -ENOMEM;
    memset(channel, 0, sizeof(*channel));
    for (int i = 0; i < 2; i++) {
        channel->ends[i].inode = (struct inode){ &operations, INODE_PIPE, 1 };
        channel->ends[i].channel = channel;
        channel->ends[i].other = &channel->ends[1 - i];
        channel->ends[i].waits = i == 1;
    }

    /* Even if this fails, it takes over the reference and so closes the end. */
    int error = vfs_open_inode(&channel->ends[0].inode, O_RDWR, server);
    if (error) {
        inode_put(&channel->ends[1].inode);
        return error;
    }
    error = vfs_open_inode(&channel->ends[1].inode, O_RDWR, program);
    if (error)
        vfs_close(*server);
    return error;
}
