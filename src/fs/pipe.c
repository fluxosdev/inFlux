#include "fs/pipe.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/errno.h"
#include "fs/vfs.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "proc/spinlock.h"
#include "proc/thread.h"

#define PIPE_SIZE 16384 /* a power of two, so that the indices can wrap */

_Static_assert(PIPE_SIZE >= PIPE_ATOMIC, "an atomic write has to fit");

struct pipe {
    struct inode read_end, write_end;

    struct spinlock lock; /* protects everything below */
    bool read_closed, write_closed;
    size_t read_index, write_index; /* they run freely and are reduced when used */
    struct wait_queue readable, writable;
    char data[PIPE_SIZE];
};

static struct pipe *pipe_of_read_end(struct inode *inode)
{
    return (struct pipe *)((char *)inode - offsetof(struct pipe, read_end));
}

static struct pipe *pipe_of_write_end(struct inode *inode)
{
    return (struct pipe *)((char *)inode - offsetof(struct pipe, write_end));
}

/* --- Transfer -------------------------------------------------------------- */

/* Both need the lock, and that there is enough data or space. */
static void take(struct pipe *pipe, char *buffer, size_t count)
{
    size_t start = pipe->read_index % PIPE_SIZE;
    size_t first = count < PIPE_SIZE - start ? count : PIPE_SIZE - start;
    memcpy(buffer, pipe->data + start, first);
    memcpy(buffer + first, pipe->data, count - first);
    pipe->read_index += count;
}

static void put(struct pipe *pipe, const char *buffer, size_t count)
{
    size_t start = pipe->write_index % PIPE_SIZE;
    size_t first = count < PIPE_SIZE - start ? count : PIPE_SIZE - start;
    memcpy(pipe->data + start, buffer, first);
    memcpy(pipe->data, buffer + first, count - first);
    pipe->write_index += count;
    vfs_ready_changed();
}

static int64_t pipe_read(struct inode *inode, void *buffer, size_t count, uint64_t *offset)
{
    (void)offset;
    if (count == 0)
        return 0;
    struct pipe *pipe = pipe_of_read_end(inode);
    uint64_t flags = spin_lock(&pipe->lock);
    while (pipe->read_index == pipe->write_index && !pipe->write_closed) {
        if (!wait_queue_sleep_interruptible(&pipe->readable, &pipe->lock)) {
            spin_unlock(&pipe->lock, flags);
            return -EINTR;
        }
    }
    size_t available = pipe->write_index - pipe->read_index; /* 0 at the end */
    if (count > available)
        count = available;
    take(pipe, buffer, count);
    wait_queue_wake_all(&pipe->writable);
    spin_unlock(&pipe->lock, flags);
    return (int64_t)count;
}

static size_t free_space(const struct pipe *pipe)
{
    return PIPE_SIZE - (pipe->write_index - pipe->read_index);
}

static int64_t pipe_write(struct inode *inode, const void *buffer, size_t count,
                          uint64_t *offset, bool append)
{
    (void)offset;
    (void)append;
    struct pipe *pipe = pipe_of_write_end(inode);
    size_t needed = count <= PIPE_ATOMIC ? count : 1;
    size_t done = 0;
    int error = 0;
    uint64_t flags = spin_lock(&pipe->lock);
    while (done < count && !error) {
        if (pipe->read_closed) {
            error = -EPIPE;
        } else if (free_space(pipe) < needed) {
            if (!wait_queue_sleep_interruptible(&pipe->writable, &pipe->lock))
                error = -EINTR;
        } else {
            size_t space = free_space(pipe);
            size_t chunk = count - done < space ? count - done : space;
            put(pipe, (const char *)buffer + done, chunk);
            done += chunk;
            wait_queue_wake_all(&pipe->readable);
        }
    }
    spin_unlock(&pipe->lock, flags);
    return done > 0 ? (int64_t)done : error; /* the next attempt gets the error */
}

static bool pipe_is_ready(struct inode *inode)
{
    struct pipe *pipe = pipe_of_read_end(inode);
    uint64_t flags = spin_lock(&pipe->lock);
    bool ready = pipe->read_index != pipe->write_index || pipe->write_closed;
    spin_unlock(&pipe->lock, flags);
    return ready;
}

/* --- Creation and closing -------------------------------------------------- */

/* Close one end. The pipe itself goes away with the second one. */
static void close_end(struct pipe *pipe, bool *closed)
{
    uint64_t flags = spin_lock(&pipe->lock);
    *closed = true;
    bool unused = pipe->read_closed && pipe->write_closed;
    wait_queue_wake_all(&pipe->readable);
    wait_queue_wake_all(&pipe->writable);
    vfs_ready_changed();
    spin_unlock(&pipe->lock, flags);
    if (unused)
        kfree(pipe);
}

static void close_read_end(struct inode *inode)
{
    struct pipe *pipe = pipe_of_read_end(inode);
    close_end(pipe, &pipe->read_closed);
}

static void close_write_end(struct inode *inode)
{
    struct pipe *pipe = pipe_of_write_end(inode);
    close_end(pipe, &pipe->write_closed);
}

static const struct inode_operations read_operations = {
    .read = pipe_read,
    .is_ready = pipe_is_ready,
    .release = close_read_end,
};

static const struct inode_operations write_operations = {
    .write = pipe_write,
    .release = close_write_end,
};

int pipe_open(struct file **read_end, struct file **write_end)
{
    struct pipe *pipe = kmalloc(sizeof(*pipe));
    if (!pipe)
        return -ENOMEM;
    memset(pipe, 0, sizeof(*pipe));
    pipe->read_end = (struct inode){ &read_operations, INODE_PIPE, 1 };
    pipe->write_end = (struct inode){ &write_operations, INODE_PIPE, 1 };

    /* Even if this fails, it takes over the reference and so closes the end. */
    int error = vfs_open_inode(&pipe->read_end, O_RDONLY, read_end);
    if (error) {
        inode_put(&pipe->write_end);
        return error;
    }
    error = vfs_open_inode(&pipe->write_end, O_WRONLY, write_end);
    if (error)
        vfs_close(*read_end);
    return error;
}
