#include "fs/disk_node.h"

#include <stddef.h>

#include "mm/heap.h"

/* Add a reference, but only if there still is one. Otherwise the node is about to be freed. */
static bool try_get(struct disk_node *node)
{
    unsigned references = __atomic_load_n(&node->inode.references, __ATOMIC_RELAXED);
    while (references > 0) {
        if (__atomic_compare_exchange_n(&node->inode.references, &references, references + 1,
                                        false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
            return true;
    }
    return false;
}

struct disk_node *disk_nodes_find(struct disk_nodes *nodes, uint64_t position)
{
    uint64_t flags = spin_lock(&nodes->lock);
    struct disk_node *node = nodes->first;
    while (node && (node->position != position || node->removed || !try_get(node)))
        node = node->next;
    spin_unlock(&nodes->lock, flags);
    return node;
}

void disk_nodes_add(struct disk_nodes *nodes, struct disk_node *node, struct disk_node *parent)
{
    inode_get(&parent->inode);
    node->parent = parent;
    uint64_t flags = spin_lock(&nodes->lock);
    node->next = nodes->first;
    nodes->first = node;
    spin_unlock(&nodes->lock, flags);
}

struct disk_node *disk_nodes_move(struct disk_nodes *nodes, struct disk_node *node,
                                  uint64_t position, struct disk_node *parent)
{
    inode_get(&parent->inode);
    uint64_t flags = spin_lock(&nodes->lock);
    struct disk_node *old_parent = node->parent;
    node->position = position;
    node->parent = parent;
    spin_unlock(&nodes->lock, flags);
    return old_parent;
}

/* This is a loop, and does not use inode_put() for the parent, because with recursion a deep
 * tree would need too much stack. */
bool disk_nodes_release(struct disk_nodes *nodes, struct disk_node *node)
{
    for (;;) {
        struct disk_node *parent = node->parent;
        if (parent) {
            uint64_t flags = spin_lock(&nodes->lock);
            struct disk_node **link = &nodes->first;
            while (*link != node)
                link = &(*link)->next;
            *link = node->next;
            spin_unlock(&nodes->lock, flags);
        }
        kfree(node);
        if (!parent)
            return true;
        if (__atomic_sub_fetch(&parent->inode.references, 1, __ATOMIC_ACQ_REL) > 0)
            return false;
        node = parent;
    }
}

bool disk_nodes_doom(struct disk_nodes *nodes, uint64_t position)
{
    bool found = false;
    uint64_t flags = spin_lock(&nodes->lock);
    for (struct disk_node *node = nodes->first; node && !found; node = node->next) {
        found = node->position == position && !node->removed &&
                __atomic_load_n(&node->inode.references, __ATOMIC_RELAXED) > 0;
        if (found)
            node->doomed = true;
    }
    spin_unlock(&nodes->lock, flags);
    return found;
}

void disk_nodes_settle(struct disk_nodes *nodes, bool removed)
{
    uint64_t flags = spin_lock(&nodes->lock);
    for (struct disk_node *node = nodes->first; node; node = node->next) {
        node->removed |= node->doomed && removed;
        node->doomed = false;
    }
    spin_unlock(&nodes->lock, flags);
}
