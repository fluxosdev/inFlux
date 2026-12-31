#include "fs/mount.h"

#include <stddef.h>

#include "abi/disk.h"
#include "abi/errno.h"
#include "drivers/block.h"
#include "fs/fat32/fat32.h"
#include "fs/iso9660.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "proc/mutex.h"
#include "proc/spinlock.h"

static const struct file_system *const file_systems[] = {
    &fat32_file_system,
    &iso9660_file_system,
};

struct mount {
    struct inode *covered; /* the directory whose place it takes, or NULL for the root of all */
    struct inode *root;
    struct block_device *device;           /* these two are NULL if it is only a directory */
    const struct file_system *file_system;
    struct mount *next;
    char path[];
};

static struct mutex changing; /* see mount_lock() */
static struct spinlock lock;  /* protects the list; changing it takes both */
static struct mount *mounts;

/* --- For the VFS ----------------------------------------------------------- */

void mount_lock(void)
{
    mutex_lock(&changing);
}

void mount_unlock(void)
{
    mutex_unlock(&changing);
}

struct inode *mount_enter(struct inode *inode)
{
    struct inode *root = NULL;
    uint64_t flags = spin_lock(&lock);
    for (struct mount *mount = mounts; mount && !root; mount = mount->next) {
        if (mount->covered == inode)
            root = mount->root;
    }
    if (root)
        inode_get(root);
    spin_unlock(&lock, flags);
    if (!root)
        return inode;
    inode_put(inode);
    return root;
}

struct inode *mount_leave(struct inode *inode)
{
    struct inode *covered = NULL;
    uint64_t flags = spin_lock(&lock);
    for (struct mount *mount = mounts; mount && !covered; mount = mount->next) {
        if (mount->root == inode)
            covered = mount->covered;
    }
    if (covered)
        inode_get(covered);
    spin_unlock(&lock, flags);
    return covered;
}

/* Whether `inode` is `directory` or somewhere below it. */
static bool is_below(struct inode *inode, const struct inode *directory)
{
    inode_get(inode);
    for (;;) {
        bool found = inode == directory;
        struct inode *parent = found ? NULL : mount_leave(inode);
        if (!found && !parent && inode->operations->lookup(inode, "..", &parent) != 0)
            found = true; /* cannot happen; better be careful */
        bool at_top = parent == inode;
        inode_put(inode);
        if (found || at_top) {
            if (parent)
                inode_put(parent);
            return found;
        }
        inode = parent;
    }
}

bool mount_is_in_use(struct inode *inode)
{
    if (inode->type != INODE_DIRECTORY)
        return false;
    for (const struct mount *mount = mounts; mount; mount = mount->next) {
        if (mount->root == inode || (mount->covered && is_below(mount->covered, inode)))
            return true;
    }
    return false;
}

/* --- Mounting -------------------------------------------------------------- */

/* Get a reference to the directory to mount something on. Needs the mutex. */
static int find_covered(const char *path, struct inode **result)
{
    if (strcmp(path, "/") == 0)
        return -EBUSY;
    struct file *file;
    int error = vfs_open(path, O_RDONLY, &file);
    if (error)
        return error;
    struct inode *inode = file->inode;
    struct inode *covered = mount_leave(inode);
    if (inode->type != INODE_DIRECTORY) {
        error = -ENOTDIR;
    } else if (covered) { /* there already is something */
        error = -EBUSY;
    } else {
        inode_get(inode);
        *result = inode;
    }
    if (covered)
        inode_put(covered);
    vfs_close(file);
    return error;
}

/* Takes over the reference to the root if it succeeds. The path "/" is only for the first one. */
static int add_mount(struct inode *root, const char *path, struct block_device *device,
                     const struct file_system *file_system, bool is_first)
{
    if (strlen(path) >= PATH_MAX)
        return -ENAMETOOLONG;
    struct mount *mount = kmalloc(sizeof(*mount) + strlen(path) + 1);
    if (!mount)
        return -ENOMEM;
    *mount = (struct mount){ .root = root, .device = device, .file_system = file_system };
    strcpy(mount->path, path);

    mutex_lock(&changing);
    int error = is_first ? 0 : find_covered(path, &mount->covered);
    if (!error) {
        uint64_t flags = spin_lock(&lock);
        mount->next = mounts;
        mounts = mount;
        spin_unlock(&lock, flags);
    }
    mutex_unlock(&changing);
    if (error)
        kfree(mount);
    return error;
}

static int mount_device(const char *name, const char *path, int flags, bool is_first)
{
    static uint64_t last_id; /* ids of the first file system in memory start at 0 */
    if (flags & ~MOUNT_READ_ONLY)
        return -EINVAL;
    struct block_device *device;
    int error = block_open(name, &device);
    if (error)
        return error;

    bool read_only = flags & MOUNT_READ_ONLY || device->read_only;
    uint64_t id = __atomic_add_fetch(&last_id, FILE_IDS, __ATOMIC_RELAXED);
    struct inode *root = NULL;
    size_t i = 0;
    do {
        error = file_systems[i]->mount(device, id, read_only, &root);
    } while (error == -EMEDIUMTYPE && ++i < sizeof(file_systems) / sizeof(file_systems[0]));

    if (!error) {
        if (is_first) /* the VFS has a reference of its own */
            inode_get(root);
        error = add_mount(root, path, device, file_systems[i], is_first);
        if (error && is_first)
            inode_put(root);
        if (error)
            inode_put(root);
        else if (is_first)
            vfs_mount_root(root);
    }
    if (error)
        block_close(device);
    return error;
}

int mount_disk(const char *name, const char *path, int flags)
{
    return mount_device(name, path, flags, false);
}

int mount_root_disk(const char *name)
{
    return mount_device(name, "/", 0, true);
}

int mount_directory(struct inode *directory, const char *path)
{
    int error = add_mount(directory, path, NULL, NULL, false);
    if (error)
        inode_put(directory);
    return error;
}

/* Take the mount with this path off the list. Needs the mutex. */
static int remove_mount(const char *path, struct mount **result)
{
    struct mount **link = &mounts;
    while (*link && strcmp((*link)->path, path) != 0)
        link = &(*link)->next;
    struct mount *mount = *link;
    if (!mount)
        return -EINVAL;

    int error = 0;
    uint64_t flags = spin_lock(&lock);
    /* Everything in use there has a reference, directly or not, to the root. New ones can only
     * come from the list. */
    if (__atomic_load_n(&mount->root->references, __ATOMIC_ACQUIRE) > 1)
        error = -EBUSY;
    else
        *link = mount->next;
    spin_unlock(&lock, flags);
    *result = mount;
    return error;
}

int unmount(const char *path)
{
    struct mount *mount;
    mutex_lock(&changing);
    int error = remove_mount(path, &mount);
    mutex_unlock(&changing);
    if (error)
        return error;

    inode_put(mount->root); /* the last one, so the file system is done with the disk */
    inode_put(mount->covered);
    if (mount->device) {
        if (!block_is_removed(mount->device)) /* otherwise there is nothing left to be done */
            error = block_flush(mount->device);
        block_close(mount->device);
    }
    kfree(mount);
    return error;
}

/* --- Information ----------------------------------------------------------- */

int mount_get_disk(unsigned index, struct disk_info *info)
{
    struct block_device *device = block_get(index);
    if (!device)
        return 0;
    memset(info, 0, sizeof(*info));
    strcpy(info->name, device->name);
    strcpy(info->model, device->model);
    info->type = device->type;
    info->size = block_size(device);
    info->table = device->table;
    info->start = device->first_sector * device->sector_size;

    mutex_lock(&changing);
    for (const struct mount *mount = mounts; mount; mount = mount->next) {
        if (mount->device != device)
            continue;
        bool read_only;
        strcpy(info->path, mount->path);
        strcpy(info->file_system, mount->file_system->name);
        mount->file_system->get_state(mount->root, &info->free_space, &read_only);
        info->read_only = read_only;
    }
    mutex_unlock(&changing);
    block_put(device);
    return 1;
}
