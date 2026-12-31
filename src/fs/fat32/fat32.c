#include "fs/fat32/fat32.h"

#include "abi/errno.h"
#include "drivers/block.h"
#include "drivers/rtc.h"
#include "fs/cache.h"
#include "fs/fat32/volume.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"

/*
 * The operations on files and directories.
 *
 * Each one collects its changes in the cache, and they go to the disk together at the end. If
 * something goes wrong before that, they are dropped, and nothing has happened. They are written
 * in the order in which they were made, which is chosen so that being interrupted in the middle
 * at worst leaves clusters reserved that nobody uses.
 */

struct node {
    struct disk_node base; /* must come first */
    struct volume *volume;
    struct chain chain; /* the contents; a directory always has some */
    uint32_t size;      /* 0 for a directory */
    bool read_only;
};

static const struct inode_operations operations;

static struct node *to_node(struct inode *inode)
{
    return (struct node *)inode;
}

static bool is_directory(const struct short_slot *slot)
{
    return slot->attributes & ATTRIBUTE_DIRECTORY;
}

/* --- Changes --------------------------------------------------------------- */

/* Begin an operation. It ends with mutex_unlock(). */
static void begin(struct volume *volume)
{
    mutex_lock(&volume->lock);
    volume->saved_free_clusters = volume->free_clusters;
    volume->saved_next_free = volume->next_free;
}

/* Write the changes to the disk, or drop them if there was an error. The nodes in memory should
 * only be changed after this has succeeded. */
static int commit(struct volume *volume, int error)
{
    if (!error && volume->free_clusters != volume->saved_free_clusters)
        error = fat_write_info(volume);
    if (!error)
        error = cache_commit(volume->cache);
    if (error) {
        volume->free_clusters = volume->saved_free_clusters;
        volume->next_free = volume->saved_next_free;
        if (!cache_discard(volume->cache) && !volume->read_only) {
            volume->read_only = true;
            kprintf("fat32: %s: a change could not be completed, so there will be no more\n",
                    volume->device->name);
        }
    }
    disk_nodes_settle(&volume->nodes, !error);
    return error;
}

/* Whether entries of a directory can be changed. */
static int check_directory(const struct node *directory)
{
    if (directory->base.removed)
        return -ENOENT;
    return directory->volume->read_only ? -EROFS : 0;
}

/* Give the file whose entry is at a position a new version. This takes the place of the oldest one
 * that is remembered. Then all files that are not get a new version, too, but this is rare. */
static void set_changed(struct volume *volume, uint64_t position)
{
    struct changed_file *file = &volume->changed_files[0];
    for (int i = 0; i < CHANGED_FILES && file->position != position; i++) {
        struct changed_file *other = &volume->changed_files[i];
        if (other->position == position || other->version < file->version)
            file = other;
    }
    if (file->position != position && file->version > volume->other_version)
        volume->other_version = file->version;
    *file = (struct changed_file){ position, vfs_new_version() };
}

static uint64_t find_version(const struct volume *volume, uint64_t position)
{
    for (int i = 0; i < CHANGED_FILES; i++) {
        if (volume->changed_files[i].version && volume->changed_files[i].position == position)
            return volume->changed_files[i].version;
    }
    return volume->other_version;
}

/* --- Times ----------------------------------------------------------------- */

struct fat_time {
    uint16_t date, time;
    uint8_t hundredths;
};

static struct fat_time get_time(void)
{
    struct date_time now;
    rtc_read(&now);
    return (struct fat_time){
        .date = (uint16_t)((now.year - 1980) << 9 | now.month << 5 | now.day),
        .time = (uint16_t)(now.hour << 11 | now.minute << 5 | now.second / 2),
        .hundredths = (uint8_t)(now.second % 2 * 100),
    };
}

static void set_modified(struct short_slot *slot)
{
    struct fat_time now = get_time();
    slot->modified_date = slot->accessed_date = now.date;
    slot->modified_time = now.time;
}

struct short_slot fat_new_slot(uint8_t attributes)
{
    struct fat_time now = get_time();
    return (struct short_slot){
        .attributes = attributes,
        .created_hundredths = now.hundredths,
        .created_time = now.time,
        .created_date = now.date,
        .accessed_date = now.date,
        .modified_time = now.time,
        .modified_date = now.date,
    };
}

/* --- Nodes ----------------------------------------------------------------- */

static void initialise_node(struct node *node, struct volume *volume, uint64_t position,
                            const struct short_slot *slot)
{
    enum inode_type type = is_directory(slot) ? INODE_DIRECTORY : INODE_FILE;
    *node = (struct node){
        .base = {
            .inode = { .operations = &operations, .type = type, .references = 1 },
            .position = position,
        },
        .volume = volume,
        .chain = { .first = fat_get_cluster(volume, slot) },
        .size = type == INODE_FILE ? slot->size : 0,
        .read_only = slot->attributes & ATTRIBUTE_READ_ONLY,
    };
}

/* Get a reference to the node for an entry. */
static int get_node(struct node *directory, const struct entry *entry, struct inode **result)
{
    struct volume *volume = directory->volume;
    struct disk_node *existing = disk_nodes_find(&volume->nodes, entry->position);
    if (existing) {
        *result = &existing->inode;
        return 0;
    }
    if (is_directory(&entry->slot) && !fat_get_cluster(volume, &entry->slot))
        return fat_report_damage(volume);
    struct node *node = kmalloc(sizeof(*node));
    if (!node)
        return -ENOMEM;
    initialise_node(node, volume, entry->position, &entry->slot);
    disk_nodes_add(&volume->nodes, &node->base, &directory->base);
    *result = &node->base.inode;
    return 0;
}

static void destroy_volume(struct volume *volume)
{
    cache_destroy(volume->cache);
    kfree(volume);
}

static void fat_release(struct inode *inode)
{
    struct node *node = to_node(inode);
    struct volume *volume = node->volume;
    begin(volume); /* also waits until it is settled whether the file has been removed */
    if (node->base.removed && inode->type == INODE_FILE && !volume->read_only)
        commit(volume, fat_free_chain(volume, node->chain.first));
    mutex_unlock(&volume->lock);
    if (disk_nodes_release(&volume->nodes, &node->base))
        destroy_volume(volume);
}

static void fat_status(struct inode *inode, struct file_status *status)
{
    struct node *node = to_node(inode);
    mutex_lock(&node->volume->lock);
    *status = (struct file_status){
        .type = inode->type,
        .size = node->size,
        .id = node->volume->id + node->base.position,
        .version = find_version(node->volume, node->base.position),
    };
    mutex_unlock(&node->volume->lock);
}

/* --- File contents --------------------------------------------------------- */

static int fat_check_write(struct inode *inode)
{
    const struct node *file = to_node(inode);
    if (file->volume->read_only)
        return -EROFS;
    return file->read_only ? -EPERM : 0;
}

/* Find the place of a position in a file, and how many bytes from there on are next to each
 * other on the disk, up to `count`. */
static int find_contents(struct volume *volume, struct chain *chain, uint32_t position,
                         size_t count, uint64_t *place, size_t *contiguous)
{
    uint32_t index = position / volume->cluster_size, first;
    int error = fat_chain_find(volume, chain, index, &first);
    if (!error && !first) /* the size says that there is more */
        error = fat_report_damage(volume);
    if (error)
        return error;
    *place = fat_cluster_position(volume, first) + position % volume->cluster_size;
    size_t size = volume->cluster_size - position % volume->cluster_size;
    for (uint32_t i = 1; size < count; i++) {
        uint32_t cluster;
        error = fat_chain_find(volume, chain, index + i, &cluster);
        if (error)
            return error;
        if (cluster != first + i)
            break;
        size += volume->cluster_size;
    }
    *contiguous = size < count ? size : count;
    return 0;
}

static int64_t fat_read(struct inode *inode, void *buffer, size_t count, uint64_t *offset)
{
    struct node *file = to_node(inode);
    struct volume *volume = file->volume;
    size_t done = 0;
    int error = 0;

    mutex_lock(&volume->lock);
    if (*offset >= file->size)
        count = 0;
    else if (count > file->size - *offset)
        count = file->size - *offset;
    while (done < count && !error) {
        uint64_t place;
        size_t size;
        error = find_contents(volume, &file->chain, (uint32_t)(*offset + done), count - done,
                              &place, &size);
        if (!error)
            error = cache_read(volume->cache, place, (uint8_t *)buffer + done, size);
        if (!error)
            done += size;
    }
    *offset += done;
    mutex_unlock(&volume->lock);
    return done > 0 ? (int64_t)done : error; /* the next attempt gets the error */
}

/* Write part of a file that already has clusters. Without a buffer, this writes zeros. */
static int write_contents(struct volume *volume, struct chain *chain, uint32_t position,
                          const uint8_t *buffer, size_t count)
{
    while (count > 0) {
        uint64_t place;
        size_t size;
        int error = find_contents(volume, chain, position, count, &place, &size);
        if (error)
            return error;
        if (buffer) {
            error = cache_write(volume->cache, place, buffer, size);
            buffer += size;
        } else {
            error = cache_write_zeros(volume->cache, place, size);
        }
        if (error)
            return error;
        position += (uint32_t)size;
        count -= size;
    }
    return 0;
}

/* Update the entry of a file whose contents have changed. */
static int update_entry(struct node *file, uint32_t first_cluster, uint32_t size)
{
    if (file->base.removed)
        return 0;
    struct short_slot slot;
    int error = cache_read(file->volume->cache, file->base.position, &slot, sizeof(slot));
    if (error)
        return error;
    fat_set_cluster(&slot, first_cluster);
    slot.size = size;
    slot.attributes |= ATTRIBUTE_ARCHIVE;
    set_modified(&slot);
    return cache_write(file->volume->cache, file->base.position, &slot, sizeof(slot));
}

/* Make room for writing at a position beyond the clusters that a file has. If there is not
 * enough space for everything, this reduces the count to what fits. */
static int reserve(struct volume *volume, struct chain *chain, uint64_t position, size_t *count)
{
    int error = fat_chain_find_end(volume, chain);
    if (error)
        return error;
    uint64_t clusters = chain->cluster ? chain->index + 1ul : 0;
    uint64_t limit = (clusters + volume->free_clusters) * volume->cluster_size;
    if (position >= limit)
        return -ENOSPC;
    if (*count > limit - position)
        *count = limit - position;
    uint64_t needed = (position + *count - 1) / volume->cluster_size + 1;
    for (; clusters < needed && !error; clusters++)
        error = fat_chain_append(volume, chain);
    return error;
}

static int64_t fat_write(struct inode *inode, const void *buffer, size_t count,
                         uint64_t *offset, bool append)
{
    if (count == 0)
        return 0;
    struct node *file = to_node(inode);
    struct volume *volume = file->volume;

    begin(volume);
    uint32_t size = file->size;
    uint64_t position = append ? size : *offset;
    /* The end of `extended` moves away while making room; `chain` stays near the position. */
    struct chain chain = file->chain, extended = chain;
    int error = 0;
    if (volume->read_only)
        error = -EROFS;
    else if (position >= MAX_FILE_SIZE)
        error = -EFBIG;
    else if (count > MAX_FILE_SIZE - position)
        count = MAX_FILE_SIZE - position;

    uint64_t clusters = ((uint64_t)size + volume->cluster_size - 1) / volume->cluster_size;
    if (!error && position + count > clusters * volume->cluster_size)
        error = reserve(volume, &extended, position, &count);
    chain.first = extended.first;
    /* If the file has become shorter, there can be a gap. It must not show old data. */
    if (!error && position > size)
        error = write_contents(volume, &chain, size, NULL, position - size);
    if (!error)
        error = write_contents(volume, &chain, (uint32_t)position, buffer, count);
    if (!error && position + count > size)
        size = (uint32_t)(position + count);
    if (!error)
        error = update_entry(file, chain.first, size);
    error = commit(volume, error);
    if (!error) {
        file->chain = chain;
        file->size = size;
        *offset = position + count;
        if (!file->base.removed)
            set_changed(volume, file->base.position);
    }
    mutex_unlock(&volume->lock);
    return error ? error : (int64_t)count;
}

static int fat_truncate(struct inode *inode)
{
    struct node *file = to_node(inode);
    struct volume *volume = file->volume;
    begin(volume);
    int error = volume->read_only ? -EROFS : 0;
    if (!error && (file->size > 0 || file->chain.first)) {
        error = update_entry(file, 0, 0);
        if (!error)
            error = fat_free_chain(volume, file->chain.first);
        error = commit(volume, error);
        if (!error) {
            file->chain = (struct chain){ 0 };
            file->size = 0;
            if (!file->base.removed)
                set_changed(volume, file->base.position);
        }
    }
    mutex_unlock(&volume->lock);
    return error;
}

/* --- Directories ----------------------------------------------------------- */

static int fat_lookup(struct inode *inode, const char *name, struct inode **result)
{
    struct node *directory = to_node(inode);
    struct volume *volume = directory->volume;
    int error = 0;

    mutex_lock(&volume->lock);
    if (directory->base.removed) {
        error = -ENOENT;
    } else if (strcmp(name, ".") == 0 || (strcmp(name, "..") == 0 && !directory->base.parent)) {
        inode_get(inode);
        *result = inode;
    } else if (strcmp(name, "..") == 0) {
        *result = &directory->base.parent->inode;
        inode_get(*result);
    } else {
        struct entry entry;
        int found = fat_find_entry(volume, &directory->chain, name, &entry);
        if (found == 1)
            error = get_node(directory, &entry, result);
        else
            error = found < 0 ? found : -ENOENT;
    }
    mutex_unlock(&volume->lock);
    return error;
}

static int fat_read_directory(struct inode *inode, uint64_t *cursor,
                              struct directory_entry *result)
{
    struct node *directory = to_node(inode);
    struct entry entry;
    uint32_t offset = *cursor < MAX_DIRECTORY_SIZE ? (uint32_t)*cursor : MAX_DIRECTORY_SIZE;
    int found = 0;

    mutex_lock(&directory->volume->lock);
    if (!directory->base.removed)
        found = fat_read_entry(directory->volume, &directory->chain, &offset, &entry);
    mutex_unlock(&directory->volume->lock);
    if (found == 1) {
        strcpy(result->name, entry.name);
        result->type = is_directory(&entry.slot) ? INODE_DIRECTORY : INODE_FILE;
        result->size = is_directory(&entry.slot) ? 0 : entry.slot.size;
        *cursor = offset;
    }
    return found;
}

/* Create the contents of a new directory, which are entries for itself and its parent. */
static int create_contents(struct volume *volume, const struct node *parent,
                           struct short_slot *slot)
{
    struct chain chain = { 0 };
    int error = fat_extend_directory(volume, &chain);
    if (error)
        return error;
    fat_set_cluster(slot, chain.first);

    struct short_slot slots[2] = { *slot, *slot };
    memcpy(slots[0].name, ".          ", SHORT_NAME_LENGTH);
    memcpy(slots[1].name, "..         ", SHORT_NAME_LENGTH);
    fat_set_cluster(&slots[1], parent->base.parent ? parent->chain.first : 0); /* 0 is the root */
    return cache_write(volume->cache, fat_cluster_position(volume, chain.first), slots,
                       sizeof(slots));
}

static int fat_create(struct inode *inode, const char *name, enum inode_type type,
                      struct inode **result)
{
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
        return -EEXIST;
    struct node *directory = to_node(inode);
    struct volume *volume = directory->volume;
    struct node *node = kmalloc(sizeof(*node));
    if (!node)
        return -ENOMEM;

    begin(volume);
    struct chain chain = directory->chain;
    int error = check_directory(directory);
    if (!error) {
        struct entry entry;
        int found = fat_find_entry(volume, &chain, name, &entry);
        error = found == 1 ? -EEXIST : found;
    }
    struct short_slot slot =
        fat_new_slot(type == INODE_DIRECTORY ? ATTRIBUTE_DIRECTORY : ATTRIBUTE_ARCHIVE);
    uint64_t position = 0;
    if (!error && type == INODE_DIRECTORY)
        error = create_contents(volume, directory, &slot);
    if (!error)
        error = fat_add_entry(volume, &chain, name, &slot, &position);
    error = commit(volume, error);
    if (!error) {
        directory->chain = chain;
        set_changed(volume, position);
        initialise_node(node, volume, position, &slot);
        disk_nodes_add(&volume->nodes, &node->base, &directory->base);
        *result = &node->base.inode;
    }
    mutex_unlock(&volume->lock);
    if (error)
        kfree(node);
    return error;
}

/* --- Removing -------------------------------------------------------------- */

/* The first clusters of directories that are to be removed. */
struct tree {
    uint32_t *clusters;
    uint32_t count, capacity;
};

static int add_to_tree(struct volume *volume, struct tree *tree, uint32_t cluster)
{
    /* Damage can make a directory contain itself. */
    if (cluster == volume->root_cluster || tree->count >= volume->cluster_count)
        return fat_report_damage(volume);
    if (tree->count == tree->capacity) {
        uint32_t capacity = tree->capacity ? tree->capacity * 2 : 32;
        uint32_t *clusters = kmalloc(capacity * sizeof(*clusters));
        if (!clusters)
            return -ENOMEM;
        if (tree->count > 0)
            memcpy(clusters, tree->clusters, tree->count * sizeof(*clusters));
        kfree(tree->clusters);
        tree->clusters = clusters;
        tree->capacity = capacity;
    }
    tree->clusters[tree->count++] = cluster;
    return 0;
}

/* Find all directories below one, including itself. This does not change anything yet, so that
 * running out of memory does no harm. */
static int find_tree(struct volume *volume, struct tree *tree, uint32_t cluster)
{
    int error = add_to_tree(volume, tree, cluster);
    for (uint32_t i = 0; i < tree->count && !error; i++) {
        struct chain chain = { .first = tree->clusters[i] };
        struct entry entry;
        uint32_t offset = 0;
        int found = 1;
        while (!error && (found = fat_read_entry(volume, &chain, &offset, &entry)) == 1) {
            cluster = fat_get_cluster(volume, &entry.slot);
            if (is_directory(&entry.slot) && cluster)
                error = add_to_tree(volume, tree, cluster);
        }
        if (!error && found < 0)
            error = found;
    }
    return error;
}

/* Free the clusters of these directories and the files in them. Files that are open keep theirs
 * until they are closed. */
static int free_tree(struct volume *volume, const struct tree *tree)
{
    for (uint32_t i = 0; i < tree->count; i++) {
        struct chain chain = { .first = tree->clusters[i] };
        struct entry entry;
        uint32_t offset = 0;
        int found;
        while ((found = fat_read_entry(volume, &chain, &offset, &entry)) == 1) {
            bool open = disk_nodes_doom(&volume->nodes, entry.position);
            if (open || is_directory(&entry.slot))
                continue;
            int error = fat_free_chain(volume, fat_get_cluster(volume, &entry.slot));
            if (error)
                return error;
        }
        int error = found < 0 ? found : fat_free_chain(volume, tree->clusters[i]);
        if (error)
            return error;
    }
    return 0;
}

static int check_empty(struct volume *volume, const struct short_slot *slot)
{
    struct chain chain = { .first = fat_get_cluster(volume, slot) };
    struct entry entry;
    uint32_t offset = 0;
    int found = fat_read_entry(volume, &chain, &offset, &entry);
    return found == 1 ? -ENOTEMPTY : found;
}

/* Free what belongs to an entry that does not exist any more. For a directory, `tree` contains
 * it and those below. */
static int free_contents(struct volume *volume, const struct entry *entry,
                         const struct tree *tree)
{
    bool open = disk_nodes_doom(&volume->nodes, entry->position);
    if (is_directory(&entry->slot))
        return free_tree(volume, tree);
    return open ? 0 : fat_free_chain(volume, fat_get_cluster(volume, &entry->slot));
}

static int find_existing(struct volume *volume, struct chain *directory, const char *name,
                         struct entry *entry)
{
    int found = fat_find_entry(volume, directory, name, entry);
    return found == 1 ? 0 : found < 0 ? found : -ENOENT;
}

static int fat_remove(struct inode *inode, const char *name, bool with_contents)
{
    struct node *directory = to_node(inode);
    struct volume *volume = directory->volume;
    struct entry entry;
    struct tree tree = { 0 };

    begin(volume);
    int error = check_directory(directory);
    if (!error)
        error = find_existing(volume, &directory->chain, name, &entry);
    if (!error && is_directory(&entry.slot)) {
        uint32_t cluster = fat_get_cluster(volume, &entry.slot);
        if (!with_contents)
            error = check_empty(volume, &entry.slot);
        if (!error && cluster)
            error = find_tree(volume, &tree, cluster);
    }
    if (!error)
        error = fat_delete_entry(volume, &directory->chain, &entry);
    if (!error)
        error = free_contents(volume, &entry, &tree);
    error = commit(volume, error);
    mutex_unlock(&volume->lock);
    kfree(tree.clusters);
    return error;
}

/* --- Renaming -------------------------------------------------------------- */

/* Let the entry of what is replaced refer to the moved file or directory instead. */
static int replace_entry(struct volume *volume, const struct entry *old,
                         const struct entry *replaced)
{
    if (is_directory(&old->slot) && !is_directory(&replaced->slot))
        return -ENOTDIR;
    if (!is_directory(&old->slot) && is_directory(&replaced->slot))
        return -EISDIR;
    struct tree tree = { 0 };
    uint32_t cluster = fat_get_cluster(volume, &replaced->slot);
    int error = is_directory(&old->slot) ? check_empty(volume, &replaced->slot) : 0;
    if (!error && is_directory(&old->slot) && cluster)
        error = find_tree(volume, &tree, cluster);

    struct short_slot slot = old->slot;
    memcpy(slot.name, replaced->slot.name, sizeof(slot.name));
    slot.case_flags = replaced->slot.case_flags;
    if (!error)
        error = cache_write(volume->cache, replaced->position, &slot, sizeof(slot));
    if (!error)
        error = free_contents(volume, replaced, &tree);
    kfree(tree.clusters);
    return error;
}

/* Change the entry for the parent in a directory that has been moved. */
static int set_parent(struct volume *volume, const struct short_slot *slot,
                      const struct node *parent)
{
    uint32_t cluster = fat_get_cluster(volume, slot);
    if (!cluster)
        return fat_report_damage(volume);
    uint64_t position = fat_cluster_position(volume, cluster) + SLOT_SIZE;
    struct short_slot dot_dot;
    int error = cache_read(volume->cache, position, &dot_dot, sizeof(dot_dot));
    if (error)
        return error;
    if (memcmp(dot_dot.name, "..         ", SHORT_NAME_LENGTH) != 0)
        return fat_report_damage(volume);
    fat_set_cluster(&dot_dot, parent->base.parent ? parent->chain.first : 0);
    return cache_write(volume->cache, position, &dot_dot, sizeof(dot_dot));
}

/* Do the changes on the disk. Gives the new position of the entry, or 0 if there is nothing to
 * do. */
static int rename_entry(struct node *old_directory, const char *old_name, struct chain *old_chain,
                        struct node *new_directory, const char *new_name,
                        struct chain *new_chain, struct disk_node **moved, uint64_t *position)
{
    struct volume *volume = old_directory->volume;
    struct entry old, replaced;
    int error = check_directory(old_directory);
    if (!error)
        error = check_directory(new_directory);
    if (!error)
        error = find_existing(volume, old_chain, old_name, &old);
    if (error)
        return error;
    int found = fat_find_entry(volume, new_chain, new_name, &replaced);
    if (found < 0)
        return found;
    bool same = found == 1 && replaced.position == old.position;
    if (same && strcmp(old.name, new_name) == 0)
        return 0;

    *moved = disk_nodes_find(&volume->nodes, old.position);
    for (const struct disk_node *node = &new_directory->base; node; node = node->parent) {
        if (node == *moved) /* a directory cannot be moved into itself */
            return -EINVAL;
    }

    /* If only upper and lower case change, there are two entries for a moment. */
    if (found == 1 && !same) {
        error = replace_entry(volume, &old, &replaced);
        *position = replaced.position;
    } else {
        struct short_slot slot = old.slot;
        error = fat_add_entry(volume, new_chain, new_name, &slot, position);
    }
    if (!error)
        error = fat_delete_entry(volume, old_chain, &old);
    if (!error && is_directory(&old.slot) && old_directory != new_directory)
        error = set_parent(volume, &old.slot, new_directory);
    return error;
}

static int fat_rename(struct inode *old_inode, const char *old_name, struct inode *new_inode,
                      const char *new_name)
{
    struct node *old_directory = to_node(old_inode), *new_directory = to_node(new_inode);
    struct volume *volume = old_directory->volume;
    if (new_directory->volume != volume)
        return -EXDEV;

    struct disk_node *moved = NULL, *old_parent = NULL;
    uint64_t position = 0;
    begin(volume);
    struct chain old_chain = old_directory->chain, new_chain = new_directory->chain;
    int error = rename_entry(old_directory, old_name, &old_chain, new_directory, new_name,
                             &new_chain, &moved, &position);
    error = commit(volume, error);
    if (!error) {
        old_directory->chain = old_chain;
        new_directory->chain = new_chain;
        if (position)
            set_changed(volume, position);
        if (moved && position)
            old_parent = disk_nodes_move(&volume->nodes, moved, position, &new_directory->base);
    }
    mutex_unlock(&volume->lock);

    if (moved)
        inode_put(&moved->inode);
    if (old_parent)
        inode_put(&old_parent->inode);
    return error;
}

static const struct inode_operations operations = {
    .check_write = fat_check_write,
    .read = fat_read,
    .write = fat_write,
    .truncate = fat_truncate,
    .status = fat_status,
    .lookup = fat_lookup,
    .create = fat_create,
    .remove = fat_remove,
    .rename = fat_rename,
    .read_directory = fat_read_directory,
    .release = fat_release,
};

/* --- Mounting -------------------------------------------------------------- */

static bool is_power_of_two(uint32_t value)
{
    return value != 0 && (value & (value - 1)) == 0;
}

/* Work out where everything is. */
static int read_layout(struct volume *volume, const struct boot_sector *boot)
{
    const char *name = volume->device->name;
    if (boot->signature != BOOT_SIGNATURE || !is_power_of_two(boot->sector_size) ||
        boot->sector_size < 512 || boot->sector_size > 4096 ||
        !is_power_of_two(boot->sectors_per_cluster) || boot->reserved_sectors == 0 ||
        boot->fat_count == 0)
        return -EMEDIUMTYPE;
    if (boot->fat_sectors_16 != 0 || boot->root_entries != 0) {
        kprintf("fat32: %s has FAT12 or FAT16, which are not supported\n", name);
        return -EMEDIUMTYPE;
    }
    if (boot->fat_sectors == 0 || boot->version != 0)
        return -EMEDIUMTYPE;

    uint64_t sectors = boot->sectors_16 ? boot->sectors_16 : boot->sectors;
    uint64_t data = boot->reserved_sectors + (uint64_t)boot->fat_count * boot->fat_sectors;
    volume->cluster_size = (uint32_t)boot->sector_size * boot->sectors_per_cluster;
    if (sectors * boot->sector_size > block_size(volume->device)) {
        kprintf("fat32: the file system on %s is larger than the disk\n", name);
        return -EIO;
    }
    if (volume->cluster_size > MAX_CLUSTER_SIZE || data >= sectors)
        return fat_report_damage(volume);

    volume->fat_start = (uint64_t)boot->reserved_sectors * boot->sector_size;
    volume->fat_size = (uint64_t)boot->fat_sectors * boot->sector_size;
    volume->data_start = data * boot->sector_size;
    uint64_t clusters = (sectors - data) / boot->sectors_per_cluster;
    uint64_t entries = volume->fat_size / sizeof(uint32_t);
    if (clusters > MAX_CLUSTER_COUNT)
        clusters = MAX_CLUSTER_COUNT;
    if (entries <= FIRST_CLUSTER)
        return fat_report_damage(volume);
    if (clusters > entries - FIRST_CLUSTER)
        clusters = entries - FIRST_CLUSTER;
    volume->cluster_count = (uint32_t)clusters;
    volume->end_cluster = volume->cluster_count + FIRST_CLUSTER;

    volume->last_fat = boot->fat_count - 1u;
    if (boot->flags & FLAGS_ONE_FAT)
        volume->first_fat = volume->last_fat = boot->flags & FLAGS_ACTIVE_FAT;
    volume->root_cluster = boot->root_cluster;
    if (volume->last_fat >= boot->fat_count || !fat_is_cluster(volume, volume->root_cluster))
        return fat_report_damage(volume);
    return 0;
}

/* Find the FSInfo sector. It only serves to find free clusters faster, so it can be missing. */
static int read_info(struct volume *volume, const struct boot_sector *boot)
{
    volume->next_free = FIRST_CLUSTER;
    if (boot->info_sector == 0 || boot->info_sector >= boot->reserved_sectors)
        return 0;
    uint32_t info[128];
    uint64_t position = (uint64_t)boot->info_sector * boot->sector_size;
    int error = cache_read(volume->cache, position, info, sizeof(info));
    if (error)
        return error;
    if (info[0] != INFO_SIGNATURE ||
        info[INFO_SIGNATURE_2_OFFSET / sizeof(info[0])] != INFO_SIGNATURE_2)
        return 0;
    volume->info = position;
    uint32_t next_free = info[INFO_NEXT_FREE_OFFSET / sizeof(info[0])];
    if (fat_is_cluster(volume, next_free))
        volume->next_free = next_free;
    return 0;
}

/* Other systems leave a mark while they use the volume. We do not, because after each operation
 * everything is on the disk. */
static int check_state(struct volume *volume, const struct boot_sector *boot)
{
    uint32_t entry;
    int error = cache_read(volume->cache,
                           volume->fat_start + volume->first_fat * volume->fat_size +
                               sizeof(entry), &entry, sizeof(entry));
    if (!error && (boot->state & STATE_IN_USE || !(entry & FAT_NOT_IN_USE)))
        kprintf("fat32: %s has not been unmounted properly by another system, so it could be "
                "damaged\n", volume->device->name);
    return error;
}

static int read_volume(struct volume *volume, struct node *root)
{
    struct boot_sector boot;
    int error = cache_read(volume->cache, 0, &boot, sizeof(boot));
    if (!error)
        error = read_layout(volume, &boot);
    if (!error)
        error = read_info(volume, &boot);
    if (!error)
        error = check_state(volume, &boot);
    if (!error)
        error = fat_count_free(volume);
    if (error)
        return error;
    struct short_slot slot = { .attributes = ATTRIBUTE_DIRECTORY };
    fat_set_cluster(&slot, volume->root_cluster);
    initialise_node(root, volume, 0, &slot);
    return 0;
}

static int fat32_mount(struct block_device *device, uint64_t id, bool read_only,
                       struct inode **root)
{
    struct volume *volume = kmalloc(sizeof(*volume));
    struct node *node = kmalloc(sizeof(*node));
    struct cache *cache = cache_create(device);
    int error = -ENOMEM;
    if (volume && node && cache) {
        memset(volume, 0, sizeof(*volume));
        volume->device = device;
        volume->cache = cache;
        volume->id = id;
        volume->read_only = read_only;
        volume->other_version = vfs_new_version();
        error = read_volume(volume, node);
    }
    if (error) {
        if (cache)
            cache_destroy(cache);
        kfree(node);
        kfree(volume);
        return error;
    }
    *root = &node->base.inode;
    return 0;
}

static void fat32_get_state(struct inode *root, uint64_t *free_space, bool *read_only)
{
    struct volume *volume = to_node(root)->volume;
    mutex_lock(&volume->lock);
    *free_space = (uint64_t)volume->free_clusters * volume->cluster_size;
    *read_only = volume->read_only;
    mutex_unlock(&volume->lock);
}

const struct file_system fat32_file_system = {
    .name = "fat32",
    .mount = fat32_mount,
    .get_state = fat32_get_state,
};
