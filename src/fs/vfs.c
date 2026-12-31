#include "fs/vfs.h"

#include "abi/errno.h"
#include "arch/x86_64/timer.h"
#include "fs/mount.h"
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

uint64_t vfs_new_version(void)
{
    static uint64_t last;
    return __atomic_add_fetch(&last, 1, __ATOMIC_RELAXED);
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
    /* The way up from a mounted file system goes on where it is mounted. */
    struct inode *covered = strcmp(name, "..") == 0 ? mount_leave(directory) : NULL;
    if (covered)
        directory = covered;
    int error = directory->operations->lookup(directory, name, result);
    if (covered)
        inode_put(covered);
    if (!error)
        *result = mount_enter(*result);
    return error;
}

/* The operations that change a directory. */

static int create(struct inode *directory, const char *name, enum inode_type type,
                  struct inode **result)
{
    if (directory->operations->create)
        return directory->operations->create(directory, name, type, result);
    /* If it exists, that is the better explanation. */
    int error = lookup(directory, name, result);
    if (error)
        return error == -ENOENT ? -EROFS : error;
    inode_put(*result);
    return -EEXIST;
}

static int remove_entry(struct inode *directory, const char *name, bool with_contents)
{
    if (!directory->operations->remove)
        return -EROFS;
    return directory->operations->remove(directory, name, with_contents);
}

static int rename_entry(struct inode *old_directory, const char *old_name,
                        struct inode *new_directory, const char *new_name)
{
    if (old_directory->operations != new_directory->operations)
        return -EXDEV;
    if (!old_directory->operations->rename)
        return -EROFS;
    return old_directory->operations->rename(old_directory, old_name, new_directory, new_name);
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
        error = create(target->parent, target->name, INODE_FILE, result);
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

/* Whether the contents of a file can be changed as the flags demand. */
static int check_write(struct inode *inode, int flags)
{
    if (inode->type != INODE_FILE || !(can_write(flags) || flags & O_TRUNC))
        return 0;
    if (!inode->operations->write)
        return -EROFS;
    return inode->operations->check_write ? inode->operations->check_write(inode) : 0;
}

int vfs_open_inode(struct inode *inode, int flags, struct file **result)
{
    struct file *file = NULL;
    int error = check_write(inode, flags);
    if (!error) {
        file = kmalloc(sizeof(*file));
        error = file ? 0 : -ENOMEM;
    }
    if (!error && flags & O_TRUNC && inode->type == INODE_FILE)
        error = inode->operations->truncate(inode);
    if (error) {
        kfree(file);
        inode_put(inode);
        return error;
    }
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

/* --- Waiting for any of several files -------------------------------------- */

/* All who wait look at their files again whenever there is something new in any file. There are
 * only a few of them, and this way the files do not have to know who waits. */
static struct spinlock ready_lock;
static uint64_t ready_changes; /* how often that has happened */
static struct wait_queue ready_changed;

void vfs_ready_changed(void)
{
    uint64_t flags = spin_lock(&ready_lock);
    ready_changes++;
    wait_queue_wake_all(&ready_changed);
    spin_unlock(&ready_lock, flags);
}

static int find_ready(struct file *const files[], int count, uint64_t *ready)
{
    int found = 0;
    *ready = 0;
    for (int i = 0; i < count; i++) {
        struct inode *inode = files[i]->inode;
        if (inode->operations->is_ready && !inode->operations->is_ready(inode))
            continue;
        *ready |= 1ul << i;
        found++;
    }
    return found;
}

int vfs_wait(struct file *const files[], int count, uint64_t tick, uint64_t *ready)
{
    for (;;) {
        uint64_t before = __atomic_load_n(&ready_changes, __ATOMIC_ACQUIRE);
        int found = find_ready(files, count, ready);
        if (found > 0)
            return found;
        bool killed = false;
        uint64_t flags = spin_lock(&ready_lock);
        while (ready_changes == before && timer_ticks() < tick && !killed)
            killed = !wait_queue_sleep_until_interruptible(&ready_changed, &ready_lock, tick);
        bool changed = ready_changes != before;
        spin_unlock(&ready_lock, flags);
        if (killed)
            return -EINTR;
        if (!changed)
            return 0;
    }
}

/* --- References ------------------------------------------------------------ */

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

    struct inode *inode;
    error = create(target.parent, target.name, INODE_DIRECTORY, &inode);
    if (!error)
        inode_put(inode);
    inode_put(target.parent);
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

/* Needs the lock for mounts. */
static int rename(const struct target *old, const struct target *new)
{
    if (is_special(old->name) || is_special(new->name))
        return -EBUSY;

    struct inode *inode, *replaced;
    int error = lookup(old->parent, old->name, &inode);
    if (error)
        return error;
    bool busy = mount_is_in_use(inode);
    if (lookup(new->parent, new->name, &replaced) == 0) {
        busy |= mount_is_in_use(replaced);
        inode_put(replaced);
    }
    if (busy)
        error = -EBUSY;
    else if (inode->type != INODE_DIRECTORY && (old->trailing_slash || new->trailing_slash))
        error = -ENOTDIR;
    else
        error = rename_entry(old->parent, old->name, new->parent, new->name);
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
        mount_lock();
        error = rename(&old, &new);
        mount_unlock();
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
    mount_lock();
    error = lookup(target.parent, target.name, &inode);
    if (!error) {
        if (inode == root || mount_is_in_use(inode))
            error = -EBUSY;
        else if (inode->type != INODE_DIRECTORY && target.trailing_slash)
            error = -ENOTDIR;
        else if (is_special(target.name))
            error = -EINVAL; /* a directory can only be removed by its name */
        else
            error = remove_entry(target.parent, target.name, with_contents);
        inode_put(inode);
    }
    mount_unlock();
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
