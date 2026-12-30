#pragma once

struct block_device;

/* Look for partitions on a disk and add them with block_add_partition(). Both the tables of the
 * original PC, along with logical partitions, and GPT are understood. */
void partitions_find(struct block_device *disk);
