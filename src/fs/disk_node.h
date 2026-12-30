#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "fs/vfs.h"
#include "proc/spinlock.h"

/*
 * What file systems on disks have in common: an inode only exists while somebody uses the file
 * or directory, and there is never more than one for the same. They are told apart by their
 * position, which is where on the disk their directory entry is, and 0 for the root directory.
 *
 * Every node has a reference to the directory it is in. So whoever uses one keeps the whole way
 * up to the root in memory, and once only the root is left, nobody uses the file system.
 */
struct disk_node {
    struct inode inode; /* must come first */
    uint64_t position;
    struct disk_node *parent; /* NULL for the root */
    struct disk_node *next;   /* in the table */
    bool doomed;  /* is just being removed; see disk_nodes_settle() */
    bool removed; /* its directory entry is gone, and the position has no meaning any more */
};

/* All nodes of a file system but the root. Zero-initialised is empty. */
struct disk_nodes {
    struct spinlock lock;
    struct disk_node *first;
};

/* Return a new reference to the node for a position, or NULL if there is none. */
struct disk_node *disk_nodes_find(struct disk_nodes *nodes, uint64_t position);

/* Add a new node, which gets a reference to its parent. The file system has to make sure that
 * nobody else adds the same. */
void disk_nodes_add(struct disk_nodes *nodes, struct disk_node *node, struct disk_node *parent);

/* Change where a node is. Returns its old parent, whose reference the caller has to put. */
struct disk_node *disk_nodes_move(struct disk_nodes *nodes, struct disk_node *node,
                                  uint64_t position, struct disk_node *parent);

/* Free a node that nobody refers to any more, and the directories above it for which that then
 * is true too. Returns true if this included the root. Otherwise the whole file system can be
 * gone when this returns, if somebody unmounts it. */
bool disk_nodes_release(struct disk_nodes *nodes, struct disk_node *node);

/* Removing something from the disk can still fail at the end. So mark a node that is affected,
 * if there is one, and then settle whether all that are marked are really removed. Returns
 * whether there is one. */
bool disk_nodes_doom(struct disk_nodes *nodes, uint64_t position);
void disk_nodes_settle(struct disk_nodes *nodes, bool removed);
