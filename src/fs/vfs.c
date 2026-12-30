#include "fs/vfs.h"

#include "abi/errno.h"
#include "lib/string.h"
#include "mm/heap.h"

static struct inode *root;

void inode_get(struct inode *inode)
{
    __atomic_add_fetch(&inode->references, 1, __ATOMIC_RELAXED);
}

void inode_put(struct inode *inode)
{
    if (__atomic_sub_fetch(&inode->references, 1, __ATOMIC_ACQ_REL) == 0)
        inode->operations->release(inode);
}

void vfs_mount_root(struct inode *inode)
{
    root = inode;
}

/* --- Path lookup ----------------------------------------------------------- */

static int lookup(struct inode *directory, const char *name, struct inode **result)
{
    if (directory->type != INODE_DIRECTORY)
        return -ENOTDIR;
    return directory->operations->lookup(directory, name, result);
}

/* The last component of a path, and the directory it is in. */
struct target {
    struct inode *parent; /* a reference; always a directory */
    char name[NAME_MAX + 1];
    bool trailing_slash; /* so it can only mean a directory */
};

/* Follow `path` up to, but not including, its last component. */
static int find_target(const char *path, struct target *target)
{
    if (*path != '/')
        return -EINVAL;

    struct inode *current = root;
    inode_get(current);
    int error;
    for (;;) {
        while (*path == '/')
            path++;
        size_t length = 0;
        while (path[length] && path[length] != '/')
            length++;
        if (length > NAME_MAX) {
            error = -ENAMETOOLONG;
            break;
        }
        memcpy(target->name, path, length);
        target->name[length] = '\0';
        path += length;

        target->trailing_slash = *path == '/';
        while (*path == '/')
            path++;
        if (!*path) {
            if (current->type != INODE_DIRECTORY) {
                error = -ENOTDIR;
                break;
            }
            if (length == 0) /* the root directory itself */
                strcpy(target->name, ".");
            target->parent = current;
            return 0;
        }

        struct inode *next;
        error = lookup(current, target->name, &next);
        if (error)
            break;
        inode_put(current);
        current = next;
    }
    inode_put(current);
    return error;
}

/* --- Open files ------------------------------------------------------------ */

static bool can_read(int flags)
{
    return (flags & O_ACCMODE) != O_WRONLY;
}

static bool can_write(int flags)
{
    return (flags & O_ACCMODE) != O_RDONLY;
}

static int find_or_create(const struct target *target, int flags, struct inode **result)
{
    if (flags & O_CREAT && target->trailing_slash)
        return -EISDIR; /* only regular files can be created this way */
    for (;;) {
        int error = lookup(target->parent, target->name, result);
        if (error != -ENOENT || !(flags & O_CREAT))
            return error;
        struct inode *parent = target->parent;
        error = parent->operations->create(parent, target->name, INODE_FILE, result);
        if (error != -EEXIST)
            return error;
        /* Another thread created it in the meantime, so look again. */
    }
}

int vfs_open(const char *path, int flags, struct file **result)
{
    if ((flags & O_ACCMODE) == O_ACCMODE)
        return -EINVAL;

    struct target target;
    int error = find_target(path, &target);
    if (error)
        return error;
    struct inode *inode;
    error = find_or_create(&target, flags, &inode);
    inode_put(target.parent);
    if (error)
        return error;

    if (inode->type == INODE_DIRECTORY) {
        if (can_write(flags) || flags & (O_CREAT | O_TRUNC))
            error = -EISDIR;
    } else if (target.trailing_slash) {
        error = -ENOTDIR;
    }
    if (error) {
        inode_put(inode);
        return error;
    }
    return vfs_open_inode(inode, flags, result);
}

int vfs_open_inode(struct inode *inode, int flags, struct file **result)
{
    struct file *file = kmalloc(sizeof(*file));
    if (!file) {
        inode_put(inode);
        return -ENOMEM;
    }
    if (flags & O_TRUNC && inode->type == INODE_FILE)
        inode->operations->truncate(inode);
    *file = (struct file){ .inode = inode, .flags = flags, .references = 1 };
    *result = file;
    return 0;
}

/* Devices and pipes have no position to protect. Not locking them also matters because reading
 * from one can block, and that must not keep others from writing, or from being killed. */
static void lock_offset(struct file *file)
{
    if (file->inode->type == INODE_FILE)
        mutex_lock(&file->lock);
}

static void unlock_offset(struct file *file)
{
    if (file->inode->type == INODE_FILE)
        mutex_unlock(&file->lock);
}

int64_t vfs_read(struct file *file, void *buffer, size_t count)
{
    if (!can_read(file->flags))
        return -EBADF;
    if (file->inode->type == INODE_DIRECTORY)
        return -EISDIR;
    lock_offset(file);
    int64_t result = file->inode->operations->read(file->inode, buffer, count, &file->offset);
    unlock_offset(file);
    return result;
}

int64_t vfs_read_at(struct file *file, void *buffer, size_t count, uint64_t offset)
{
    if (!can_read(file->flags))
        return -EBADF;
    if (file->inode->type != INODE_FILE)
        return file->inode->type == INODE_DIRECTORY ? -EISDIR : -EINVAL;
    return file->inode->operations->read(file->inode, buffer, count, &offset);
}

int64_t vfs_write(struct file *file, const void *buffer, size_t count)
{
    if (!can_write(file->flags))
        return -EBADF;
    lock_offset(file);
    int64_t result = file->inode->operations->write(file->inode, buffer, count, &file->offset,
                                                    file->flags & O_APPEND);
    unlock_offset(file);
    return result;
}

void vfs_share(struct file *file)
{
    __atomic_add_fetch(&file->references, 1, __ATOMIC_RELAXED);
}

void vfs_close(struct file *file)
{
    if (__atomic_sub_fetch(&file->references, 1, __ATOMIC_ACQ_REL) > 0)
        return;
    inode_put(file->inode);
    kfree(file);
}

/* --- Directories ----------------------------------------------------------- */

int vfs_read_directory(struct file *file, struct directory_entry *entry)
{
    if (file->inode->type != INODE_DIRECTORY)
        return -ENOTDIR;
    mutex_lock(&file->lock);
    int result = file->inode->operations->read_directory(file->inode, &file->offset, entry);
    mutex_unlock(&file->lock);
    return result;
}

int vfs_mkdir(const char *path)
{
    struct target target;
    int error = find_target(path, &target);
    if (error)
        return error;

    struct inode *parent = target.parent, *inode;
    error = parent->operations->create(parent, target.name, INODE_DIRECTORY, &inode);
    if (!error)
        inode_put(inode);
    inode_put(parent);
    return error;
}

int vfs_stat(const char *path, struct file_status *status)
{
    struct target target;
    int error = find_target(path, &target);
    if (error)
        return error;

    struct inode *inode;
    error = lookup(target.parent, target.name, &inode);
    if (!error) {
        if (inode->type != INODE_DIRECTORY && target.trailing_slash)
            error = -ENOTDIR;
        else
            inode->operations->status(inode, status);
        inode_put(inode);
    }
    inode_put(target.parent);
    return error;
}

/* "." and ".." are not names that can be changed. */
static bool is_special(const char *name)
{
    return strcmp(name, ".") == 0 || strcmp(name, "..") == 0;
}

static int rename(const struct target *old, const struct target *new)
{
    if (is_special(old->name) || is_special(new->name))
        return -EBUSY;

    struct inode *inode;
    int error = lookup(old->parent, old->name, &inode);
    if (error)
        return error;
    if (inode->type != INODE_DIRECTORY && (old->trailing_slash || new->trailing_slash))
        error = -ENOTDIR;
    else
        error = old->parent->operations->rename(old->parent, old->name, new->parent, new->name);
    inode_put(inode);
    return error;
}

int vfs_rename(const char *old_path, const char *new_path)
{
    struct target old, new;
    int error = find_target(old_path, &old);
    if (error)
        return error;
    error = find_target(new_path, &new);
    if (!error) {
        error = rename(&old, &new);
        inode_put(new.parent);
    }
    inode_put(old.parent);
    return error;
}

static int remove(const char *path, bool with_contents)
{
    struct target target;
    int error = find_target(path, &target);
    if (error)
        return error;

    struct inode *inode;
    error = lookup(target.parent, target.name, &inode);
    if (!error) {
        if (inode == root)
            error = -EBUSY;
        else if (inode->type != INODE_DIRECTORY && target.trailing_slash)
            error = -ENOTDIR;
        else if (is_special(target.name))
            error = -EINVAL; /* a directory can only be removed by its name */
        else
            error = target.parent->operations->remove(target.parent, target.name, with_contents);
        inode_put(inode);
    }
    inode_put(target.parent);
    return error;
}

int vfs_remove(const char *path)
{
    return remove(path, false);
}

int vfs_remove_tree(const char *path)
{
    return remove(path, true);
}
