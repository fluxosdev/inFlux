#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/files.h"
#include "proc/mutex.h"

/*
 * The virtual file system: path lookup and open files, independent of how a file system
 * stores its data. Functions return 0 or a count on success, and a negated error number
 * (errno.h) on failure. Paths are absolute.
 */

struct inode;

/* What a file system implements. The directory operations are only called on directories,
 * and reading, writing and truncating only on files. Devices only need to read, write,
 * release and give their status, and the ends of pipes to read or write and release. A file
 * system that can only be read leaves out everything that would change it. */
struct inode_operations {
    /* Whether a file may be opened for writing or truncating. Can be left out if it always may,
     * or never because there is no operation to write. Returns 0 or an error. */
    int (*check_write)(struct inode *file);
    /* Read or write at *offset and advance it. Reading returns 0 at the end. Writing
     * with `append` set moves *offset to the end first, as one atomic step. */
    int64_t (*read)(struct inode *file, void *buffer, size_t count, uint64_t *offset);
    int64_t (*write)(struct inode *file, const void *buffer, size_t count, uint64_t *offset,
                     bool append);
    int (*truncate)(struct inode *file); /* to size 0 */
    void (*status)(struct inode *inode, struct file_status *status);
    /* Whether reading would not have to wait now. Can be left out if it never has to. When this
     * may have become true, vfs_ready_changed() has to be called. */
    bool (*is_ready)(struct inode *file);

    /* Both return a new reference in *result. "." and ".." are looked up like any other
     * name. */
    int (*lookup)(struct inode *directory, const char *name, struct inode **result);
    int (*create)(struct inode *directory, const char *name, enum inode_type type,
                  struct inode **result);
    /* Remove a file or a directory. The latter has to be empty, or `with_contents` set, which
     * removes everything in it too, as one atomic step. */
    int (*remove)(struct inode *directory, const char *name, bool with_contents);
    /* Move an entry, which can also be a directory with contents. If there already is one
     * with the new name, it is replaced if it could be removed and is of the same type. */
    int (*rename)(struct inode *old_directory, const char *old_name,
                  struct inode *new_directory, const char *new_name);
    /* Store the next entry and return 1, or return 0 at the end. *cursor starts at 0. */
    int (*read_directory)(struct inode *directory, uint64_t *cursor,
                          struct directory_entry *entry);

    /* Free the inode, now that nothing refers to it. */
    void (*release)(struct inode *inode);
};

/* A file or directory. File systems embed this in their own structure. */
struct inode {
    const struct inode_operations *operations;
    enum inode_type type;
    unsigned references; /* one per user, plus one while it has a name */
};

void inode_get(struct inode *inode);
void inode_put(struct inode *inode);

/* An open file. Processes can share one, including its offset. */
struct file {
    struct inode *inode;
    int flags;
    unsigned references;
    struct mutex lock; /* protects the offset */
    uint64_t offset;   /* in directories, the cursor of vfs_read_directory() */
};

/* A number that has never been used before as the version of a file, for its status. It is larger
 * than all others. */
uint64_t vfs_new_version(void);

/* Set the root directory, taking over the caller's reference. */
void vfs_mount_root(struct inode *root);

int vfs_open(const char *path, int flags, struct file **result);

/* Open an inode that has no path, taking over the caller's reference to it. */
int vfs_open_inode(struct inode *inode, int flags, struct file **result);

int64_t vfs_read(struct file *file, void *buffer, size_t count);
int64_t vfs_write(struct file *file, const void *buffer, size_t count);

/* Read at a given position, without using or moving the file's offset. */
int64_t vfs_read_at(struct file *file, void *buffer, size_t count, uint64_t offset);

/* Wait until at least one of some files can be read without waiting, or timer_ticks() reaches
 * `tick`. Sets a bit for each of those that can be. At most 64 files are possible. Returns how many
 * it are, or -EINTR if the process is being killed. */
int vfs_wait(struct file *const files[], int count, uint64_t tick, uint64_t *ready);

/* There may be something new to read somewhere. Can be called by interrupt handlers. */
void vfs_ready_changed(void);

/* Add a reference to an open file. Each one has to be closed. */
void vfs_share(struct file *file);
void vfs_close(struct file *file);

/* Read the next entry of an open directory. Returns 1, or 0 when there are no more. */
int vfs_read_directory(struct file *file, struct directory_entry *entry);

int vfs_mkdir(const char *path);

int vfs_stat(const char *path, struct file_status *status);

/* Give a file or directory another name, another place, or both. If something of the same type
 * is already there, it is replaced, unless it is a directory that is not empty. */
int vfs_rename(const char *old_path, const char *new_path);

/* Remove a file or an empty directory. A file that is still open keeps its contents until
 * it is closed. */
int vfs_remove(const char *path);

/* The same, but a directory is removed along with everything in it. Nobody ever gets to see it
 * half empty. */
int vfs_remove_tree(const char *path);
