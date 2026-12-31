#include "fs/tmpfs.h"

#include "abi/errno.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/memory.h"
#include "mm/pmm.h"
#include "proc/mutex.h"

#define MAX_FILE_SIZE     (1ul << 40)
#define MIN_FRAME_ENTRIES 8

/* File contents are kept in page frames of their own rather than on the heap, so that
 * deleting a file really gives its memory back. */
struct node {
    struct inode inode; /* must come first */
    char *name;
    struct node *parent; /* NULL once removed; the root is its own parent */
    struct node *next;   /* in the parent's list of children */
    uint64_t id;
    uint64_t position;   /* in directory listings; increases along that list */

    /* Files. */
    uint64_t size;
    uint64_t version;     /* see struct file_status */
    uint64_t *frames;     /* physical address of each page; 0 for one full of zeros */
    size_t frame_entries; /* length of that array */

    /* Directories. */
    struct node *first_child, *last_child;
    uint64_t next_position;
};

/* Protects the names, tree and contents of all nodes. */
static struct mutex lock;

static uint64_t last_id;

static const struct inode_operations operations;

static struct node *to_node(struct inode *inode)
{
    return (struct node *)inode;
}

static char *copy_name(const char *name)
{
    size_t size = strlen(name) + 1;
    char *copy = kmalloc(size);
    if (copy)
        memcpy(copy, name, size);
    return copy;
}

static struct node *allocate_node(const char *name, enum inode_type type)
{
    struct node *node = kmalloc(sizeof(*node));
    char *name_copy = copy_name(name);
    if (!node || !name_copy) {
        kfree(node);
        kfree(name_copy);
        return NULL;
    }
    *node = (struct node){
        .inode = { .operations = &operations, .type = type, .references = 1 },
        .name = name_copy,
        .id = __atomic_add_fetch(&last_id, 1, __ATOMIC_RELAXED),
        .version = vfs_new_version(),
    };
    return node;
}

/* --- File contents --------------------------------------------------------- */

static void free_contents(struct node *file)
{
    for (size_t i = 0; i < file->frame_entries; i++) {
        if (file->frames[i])
            pmm_free(file->frames[i]);
    }
    kfree(file->frames);
    file->frames = NULL;
    file->frame_entries = 0;
    file->size = 0;
}

static bool reserve_entries(struct node *file, size_t needed)
{
    if (needed <= file->frame_entries)
        return true;
    size_t entries = file->frame_entries * 2;
    if (entries < MIN_FRAME_ENTRIES)
        entries = MIN_FRAME_ENTRIES;
    if (entries < needed)
        entries = needed;

    uint64_t *frames = kmalloc(entries * sizeof(*frames));
    if (!frames)
        return false;
    size_t old_size = file->frame_entries * sizeof(*frames);
    if (old_size > 0)
        memcpy(frames, file->frames, old_size);
    memset((uint8_t *)frames + old_size, 0, entries * sizeof(*frames) - old_size);
    kfree(file->frames);
    file->frames = frames;
    file->frame_entries = entries;
    return true;
}

/* How much of `count` bytes at `offset` lies in the page containing `offset`. */
static size_t chunk_size(uint64_t offset, size_t count)
{
    size_t left_in_page = PAGE_SIZE - offset % PAGE_SIZE;
    return count < left_in_page ? count : left_in_page;
}

static int64_t tmpfs_read(struct inode *inode, void *buffer, size_t count, uint64_t *offset)
{
    struct node *file = to_node(inode);
    size_t done = 0;

    mutex_lock(&lock);
    uint64_t position = *offset;
    if (position >= file->size)
        count = 0;
    else if (count > file->size - position)
        count = file->size - position;

    while (done < count) {
        size_t chunk = chunk_size(position, count - done);
        uint64_t frame = file->frames[position / PAGE_SIZE];
        uint8_t *target = (uint8_t *)buffer + done;
        if (frame)
            memcpy(target, (uint8_t *)phys_to_virt(frame) + position % PAGE_SIZE, chunk);
        else
            memset(target, 0, chunk);
        done += chunk;
        position += chunk;
    }
    *offset = position;
    mutex_unlock(&lock);
    return (int64_t)done;
}

/* Returns the frame holding a page of the file, allocating it if necessary, or 0. */
static uint64_t writable_frame(struct node *file, size_t page)
{
    if (!file->frames[page]) {
        uint64_t frame = pmm_alloc();
        if (frame)
            memset(phys_to_virt(frame), 0, PAGE_SIZE);
        file->frames[page] = frame;
    }
    return file->frames[page];
}

static int64_t tmpfs_write(struct inode *inode, const void *buffer, size_t count,
                           uint64_t *offset, bool append)
{
    if (count == 0)
        return 0;

    struct node *file = to_node(inode);
    size_t done = 0;
    int64_t error = 0;

    mutex_lock(&lock);
    uint64_t position = append ? file->size : *offset;
    if (position > MAX_FILE_SIZE || count > MAX_FILE_SIZE - position)
        error = -EFBIG;
    else if (!reserve_entries(file, (position + count - 1) / PAGE_SIZE + 1))
        error = -ENOSPC;

    while (!error && done < count) {
        size_t chunk = chunk_size(position, count - done);
        uint64_t frame = writable_frame(file, position / PAGE_SIZE);
        if (!frame) {
            error = -ENOSPC;
            break;
        }
        memcpy((uint8_t *)phys_to_virt(frame) + position % PAGE_SIZE,
               (const uint8_t *)buffer + done, chunk);
        done += chunk;
        position += chunk;
    }
    if (done > 0) {
        *offset = position;
        file->version = vfs_new_version();
        if (position > file->size)
            file->size = position;
    }
    mutex_unlock(&lock);
    /* Running out of space half-way still counts as a, shorter, success. */
    return done > 0 ? (int64_t)done : error;
}

static int tmpfs_truncate(struct inode *inode)
{
    struct node *file = to_node(inode);
    mutex_lock(&lock);
    free_contents(file);
    file->version = vfs_new_version();
    mutex_unlock(&lock);
    return 0;
}

/* --- Directories ----------------------------------------------------------- */

/* These all need the lock. */

static struct node *find_child(struct node *directory, const char *name)
{
    if (strcmp(name, ".") == 0)
        return directory;
    if (strcmp(name, "..") == 0)
        return directory->parent;
    for (struct node *child = directory->first_child; child; child = child->next) {
        if (strcmp(child->name, name) == 0)
            return child;
    }
    return NULL;
}

static void add_child(struct node *directory, struct node *node)
{
    node->parent = directory;
    node->position = directory->next_position++;
    if (directory->last_child)
        directory->last_child->next = node;
    else
        directory->first_child = node;
    directory->last_child = node;
}

static void remove_child(struct node *directory, struct node *node)
{
    struct node *previous = NULL;
    for (struct node *child = directory->first_child; child != node; child = child->next)
        previous = child;
    if (previous)
        previous->next = node->next;
    else
        directory->first_child = node->next;
    if (directory->last_child == node)
        directory->last_child = previous;
    node->next = NULL;
    node->parent = NULL;
}

/* Remove everything below a directory. This goes down to whatever is empty and back up again,
 * because with recursion a deep tree would need too much stack. */
static void remove_contents(struct node *directory)
{
    struct node *node = directory;
    while (directory->first_child) {
        while (node->first_child)
            node = node->first_child;
        struct node *parent = node->parent;
        remove_child(parent, node);
        inode_put(&node->inode);
        node = parent;
    }
}

/* The operations. */

static int tmpfs_lookup(struct inode *inode, const char *name, struct inode **result)
{
    mutex_lock(&lock);
    struct node *node = find_child(to_node(inode), name);
    if (node) {
        inode_get(&node->inode);
        *result = &node->inode;
    }
    mutex_unlock(&lock);
    return node ? 0 : -ENOENT;
}

static int tmpfs_create_node(struct inode *inode, const char *name, enum inode_type type,
                             struct inode **result)
{
    struct node *directory = to_node(inode);
    struct node *node = allocate_node(name, type);
    if (!node)
        return -ENOMEM;

    int error = 0;
    mutex_lock(&lock);
    if (!directory->parent) {
        error = -ENOENT; /* it has been removed, but somebody still uses it */
    } else if (find_child(directory, name)) {
        error = -EEXIST;
    } else {
        add_child(directory, node);
        inode_get(&node->inode); /* the first reference is the name's, this the caller's */
        *result = &node->inode;
    }
    mutex_unlock(&lock);

    if (error)
        inode_put(&node->inode);
    return error;
}

static int tmpfs_remove(struct inode *inode, const char *name, bool with_contents)
{
    struct node *directory = to_node(inode);
    int error = 0;

    mutex_lock(&lock);
    struct node *node = find_child(directory, name);
    if (!node) {
        error = -ENOENT;
    } else if (node->first_child && !with_contents) {
        error = -ENOTEMPTY;
    } else {
        remove_child(directory, node);
        remove_contents(node);
    }
    mutex_unlock(&lock);

    if (!error)
        inode_put(&node->inode);
    return error;
}

static bool is_inside(const struct node *node, const struct node *directory)
{
    while (node != directory && node->parent != node)
        node = node->parent;
    return node == directory;
}

/* Whether `node` can become an entry of `directory`, in place of `replaced` if not NULL. */
static int check_rename(const struct node *node, const struct node *directory,
                        const struct node *replaced)
{
    if (!node || !directory->parent) /* the directory has been removed */
        return -ENOENT;
    if (is_inside(directory, node))
        return -EINVAL;
    if (!replaced)
        return 0;
    if (node->inode.type == INODE_DIRECTORY && replaced->inode.type != INODE_DIRECTORY)
        return -ENOTDIR;
    if (node->inode.type != INODE_DIRECTORY && replaced->inode.type == INODE_DIRECTORY)
        return -EISDIR;
    return replaced->first_child ? -ENOTEMPTY : 0;
}

static int tmpfs_rename(struct inode *old_inode, const char *old_name, struct inode *new_inode,
                        const char *new_name)
{
    struct node *old_directory = to_node(old_inode), *new_directory = to_node(new_inode);
    char *name = copy_name(new_name);
    if (!name)
        return -ENOMEM;

    mutex_lock(&lock);
    struct node *node = find_child(old_directory, old_name);
    struct node *replaced = find_child(new_directory, new_name);
    int error = 0;
    if (node && node == replaced) {
        replaced = NULL; /* nothing to do */
    } else {
        error = check_rename(node, new_directory, replaced);
        if (!error) {
            if (replaced)
                remove_child(new_directory, replaced);
            remove_child(old_directory, node);
            char *old = node->name;
            node->name = name;
            name = old;
            add_child(new_directory, node);
        }
    }
    mutex_unlock(&lock);

    kfree(name);
    if (!error && replaced)
        inode_put(&replaced->inode);
    return error;
}

static int tmpfs_read_directory(struct inode *inode, uint64_t *cursor,
                                struct directory_entry *entry)
{
    /* The cursor is a position rather than an index, so that removing entries while
     * reading does not make the reader skip others. */
    mutex_lock(&lock);
    struct node *child = to_node(inode)->first_child;
    while (child && child->position < *cursor)
        child = child->next;
    if (child) {
        strcpy(entry->name, child->name); /* the VFS enforces NAME_MAX */
        entry->type = child->inode.type;
        entry->size = child->size;
        *cursor = child->position + 1;
    }
    mutex_unlock(&lock);
    return child ? 1 : 0;
}

static void tmpfs_status(struct inode *inode, struct file_status *status)
{
    const struct node *node = to_node(inode);
    mutex_lock(&lock);
    *status = (struct file_status){
        .type = inode->type,
        .size = node->size,
        .id = node->id,
        .version = node->version,
    };
    mutex_unlock(&lock);
}

static void tmpfs_release(struct inode *inode)
{
    struct node *node = to_node(inode);
    free_contents(node);
    kfree(node->name);
    kfree(node);
}

static const struct inode_operations operations = {
    .read = tmpfs_read,
    .write = tmpfs_write,
    .truncate = tmpfs_truncate,
    .status = tmpfs_status,
    .lookup = tmpfs_lookup,
    .create = tmpfs_create_node,
    .remove = tmpfs_remove,
    .rename = tmpfs_rename,
    .read_directory = tmpfs_read_directory,
    .release = tmpfs_release,
};

struct inode *tmpfs_create(void)
{
    struct node *node = allocate_node("", INODE_DIRECTORY);
    if (!node)
        return NULL;
    node->parent = node;
    return &node->inode;
}
