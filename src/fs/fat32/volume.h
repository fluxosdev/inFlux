#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/files.h"
#include "fs/disk_node.h"
#include "proc/mutex.h"

/*
 * What the parts of the FAT32 code share.
 *
 * The disk is divided into clusters. For each one, the file allocation table (FAT) has a number
 * that leads to the next cluster of the same file or directory, so that they form a chain. A
 * directory is a list of slots of 32 bytes. Each file has one with its short name of at most
 * 8 + 3 characters, its size and its first cluster. Its long name is in more slots in front of
 * that one, disguised as something that old systems ignore.
 *
 * All functions need the lock of the volume. They return 0 or a negated error number, unless
 * noted otherwise.
 */

struct block_device;
struct cache;

/* --- Structures on the disk ------------------------------------------------ */

#define SHORT_NAME_LENGTH 11 /* 8 for the name and 3 for the extension, padded with blanks */

/* The first sector. */
struct boot_sector {
    uint8_t jump[3];
    char formatted_by[8];
    uint16_t sector_size;
    uint8_t sectors_per_cluster;
    uint16_t reserved_sectors; /* in front of the first FAT */
    uint8_t fat_count;
    uint16_t root_entries; /* this one and all others with _16 are only for older kinds of FAT */
    uint16_t sectors_16;
    uint8_t media;
    uint16_t fat_sectors_16;
    uint16_t sectors_per_track, heads;
    uint32_t hidden_sectors;
    uint32_t sectors;
    uint32_t fat_sectors;
    uint16_t flags;
    uint16_t version;
    uint32_t root_cluster;
    uint16_t info_sector;
    uint16_t backup_sector;
    uint8_t reserved[12];
    uint8_t drive;
    uint8_t state;
    uint8_t has_label; /* BOOT_HAS_LABEL if the next three are there */
    uint32_t volume_id;
    uint8_t label[SHORT_NAME_LENGTH];
    char type[8]; /* only for people to read */
    uint8_t code[420];
    uint16_t signature;
} __attribute__((packed));

_Static_assert(sizeof(struct boot_sector) == 512, "FAT32 boot sector layout");
_Static_assert(offsetof(struct boot_sector, code) == 90, "place of boot_code.asm");

#define BOOT_SIGNATURE 0xAA55
#define BOOT_HAS_LABEL 0x29

#define FLAGS_ACTIVE_FAT 0x000F
#define FLAGS_ONE_FAT    0x0080 /* only the active one is kept up to date */

#define STATE_IN_USE   0x01
#define FAT_NOT_IN_USE 0x08000000u /* flag in the second entry of the FAT */

/* The FSInfo sector has these at the given places, and also BOOT_SIGNATURE at the end. */
#define INFO_SIGNATURE            0x41615252u /* at the start */
#define INFO_SIGNATURE_2          0x61417272u
#define INFO_SIGNATURE_2_OFFSET   484
#define INFO_FREE_CLUSTERS_OFFSET 488
#define INFO_NEXT_FREE_OFFSET     492

/* Entries of the FAT. The upper four bits are reserved, and have to be kept as they are. */
#define ENTRY_MASK 0x0FFFFFFFu
#define ENTRY_FREE 0u
#define ENTRY_END  0x0FFFFFF8u /* or anything above */
#define ENTRY_LAST 0x0FFFFFFFu /* the value to write for that */

/* A slot in a directory. */
struct short_slot {
    uint8_t name[SHORT_NAME_LENGTH];
    uint8_t attributes;
    uint8_t case_flags;
    uint8_t created_hundredths; /* up to 199, because the time only counts every other second */
    uint16_t created_time, created_date;
    uint16_t accessed_date;
    uint16_t cluster_high;
    uint16_t modified_time, modified_date;
    uint16_t cluster_low;
    uint32_t size; /* 0 for a directory */
} __attribute__((packed));

#define UNITS_PER_SLOT 13 /* of UTF-16 */

struct long_slot {
    uint8_t number; /* counts down to 1, which is right in front of the short name */
    uint16_t units1[5];
    uint8_t attributes; /* ATTRIBUTES_LONG_NAME */
    uint8_t type;
    uint8_t checksum; /* of the short name that this belongs to */
    uint16_t units2[6];
    uint16_t cluster; /* always 0 */
    uint16_t units3[2];
} __attribute__((packed));

#define SLOT_SIZE 32

_Static_assert(sizeof(struct short_slot) == SLOT_SIZE, "FAT32 slot layout");
_Static_assert(sizeof(struct long_slot) == SLOT_SIZE, "FAT32 long name slot layout");

#define ATTRIBUTE_READ_ONLY 0x01
#define ATTRIBUTE_LABEL     0x08 /* the name of the volume, not of a file */
#define ATTRIBUTE_DIRECTORY 0x10
#define ATTRIBUTE_ARCHIVE   0x20 /* changed since the last backup */
#define ATTRIBUTES_LONG_NAME 0x0F
#define ATTRIBUTES_MASK      0x3F

#define CASE_LOWER_NAME      0x08 /* show the name in lower case */
#define CASE_LOWER_EXTENSION 0x10

/* Special values of the first byte of a slot. */
#define SLOT_END     0x00 /* not used, and neither is anything after it */
#define SLOT_DELETED 0xE5
#define SLOT_KANJI   0x05 /* stands for a name that really starts with 0xE5 */

#define LAST_LONG_SLOT  0x40 /* flag in the number of the slot with the end of the name */
#define MAX_LONG_SLOTS  20
#define MAX_LONG_NAME   255 /* in units */

#define MAX_DIRECTORY_SIZE 0x200000u /* 65536 slots */
#define MAX_FILE_SIZE      0xFFFFFFFFu
#define FIRST_CLUSTER      2u /* the entries before that have other purposes */
#define MAX_CLUSTER_SIZE   0x10000u
#define MAX_CLUSTER_COUNT  0x0FFFFFF5u

/* --- In memory ------------------------------------------------------------- */

/* A chain of clusters. Getting somewhere takes following all links up to there, so remember the
 * last place. */
struct chain {
    uint32_t first;          /* 0 if there are no clusters */
    uint32_t index, cluster; /* the last place; the cluster is 0 if there is none */
};

/* What has been read of a long name. */
struct long_name {
    bool valid;         /* so far */
    unsigned remaining; /* slots to come */
    uint8_t checksum;
    uint32_t offset; /* of the first slot */
    uint16_t units[MAX_LONG_SLOTS * UNITS_PER_SLOT];
};

/* A file whose contents have changed. */
struct changed_file {
    uint64_t position; /* of its entry */
    uint64_t version;  /* or 0 if this is not used */
};

#define CHANGED_FILES 32 /* that are remembered */

#define MAX_TAIL 65536 /* no directory has room for so many files */

struct volume {
    struct block_device *device;
    struct cache *cache;
    struct mutex lock;
    struct disk_nodes nodes;
    uint64_t id; /* added to positions to get file ids */
    bool read_only;
    bool damage_reported;

    uint32_t cluster_size;
    uint32_t cluster_count;
    uint32_t end_cluster; /* one more than the last cluster */
    uint32_t root_cluster;
    uint64_t data_start;  /* positions on the volume, in bytes */
    uint64_t info;        /* of the FSInfo sector, or 0 */
    uint64_t fat_start, fat_size;
    unsigned first_fat, last_fat; /* the copies that are used; the first of them is read */

    uint32_t free_clusters;
    uint32_t next_free; /* where to start searching */
    uint32_t saved_free_clusters, saved_next_free; /* from before the current operation */

    /* Nodes do not stay in memory, so the versions of files are here. */
    struct changed_file changed_files[CHANGED_FILES];
    uint64_t other_version; /* of all others: the latest one that has been forgotten */

    /* Too large for the stack. */
    struct long_name long_name;
    uint16_t new_name[MAX_LONG_NAME];
    uint64_t used_tails[MAX_TAIL / 64]; /* a bitmap */
};

/* An entry of a directory. */
struct entry {
    char name[NAME_MAX + 1];
    char short_name[3 * SHORT_NAME_LENGTH + 2]; /* also in UTF-8 */
    struct short_slot slot;
    uint32_t first_offset, offset; /* of the first slot and that with the short name */
    uint64_t position;             /* of the latter on the volume */
};

/* --- fat32.c --------------------------------------------------------------- */

/* A slot with the current time, and with the name still missing. */
struct short_slot fat_new_slot(uint8_t attributes);

/* --- clusters.c ------------------------------------------------------------ */

/* Report once that the volume is damaged. Returns -EIO. */
int fat_report_damage(struct volume *volume);

bool fat_is_cluster(const struct volume *volume, uint32_t cluster);
uint64_t fat_cluster_position(const struct volume *volume, uint32_t cluster);

/* Find the cluster with an index, counted from 0. Gives 0 if the chain ends before. */
int fat_chain_find(struct volume *volume, struct chain *chain, uint32_t index,
                   uint32_t *cluster);

/* Make the last cluster, if there is one, the remembered place. */
int fat_chain_find_end(struct volume *volume, struct chain *chain);

/* Add a cluster at the end, and make it the remembered place. */
int fat_chain_append(struct volume *volume, struct chain *chain);

int fat_free_chain(struct volume *volume, uint32_t first);

/* Determine how many clusters are free. */
int fat_count_free(struct volume *volume);

/* Store that number in the FSInfo sector. */
int fat_write_info(struct volume *volume);

/* --- names.c --------------------------------------------------------------- */

enum short_name_fit {
    SHORT_NAME_EXACT, /* says it all */
    SHORT_NAME_FITS,  /* differs only in upper and lower case */
    SHORT_NAME_LOSSY, /* so it is not unique, and needs a tail */
};

/* Make a short name from a long one. */
enum short_name_fit fat_make_short_name(const uint16_t *units, size_t count,
                                        uint8_t name[SHORT_NAME_LENGTH]);

/* End it with a number, as in LONGNA~1.TXT. */
void fat_add_tail(uint8_t name[SHORT_NAME_LENGTH], unsigned tail);

/* The tail that would turn one name into the other, or 0. */
unsigned fat_find_tail(const uint8_t name[SHORT_NAME_LENGTH],
                       const uint8_t with_tail[SHORT_NAME_LENGTH]);

uint8_t fat_checksum(const uint8_t name[SHORT_NAME_LENGTH]);

/* Convert the name in a slot to text. */
void fat_show_short_name(const struct short_slot *slot, char *text, size_t size);

/* Whether a file can have this name. */
bool fat_is_valid_name(const uint16_t *units, size_t count);

/* --- directory.c ----------------------------------------------------------- */

uint32_t fat_get_cluster(const struct volume *volume, const struct short_slot *slot);
void fat_set_cluster(struct short_slot *slot, uint32_t cluster);

/* Read the entry at *offset, or the next one after it, and move *offset behind it. Returns 1,
 * or 0 at the end. "." and ".." are left out. */
int fat_read_entry(struct volume *volume, struct chain *directory, uint32_t *offset,
                   struct entry *entry);

/* Find an entry by its long or short name. Returns 1, or 0 if there is none. */
int fat_find_entry(struct volume *volume, struct chain *directory, const char *name,
                   struct entry *entry);

/* Add an entry for a name that does not exist yet. Everything in the slot but the name comes
 * from the caller. */
int fat_add_entry(struct volume *volume, struct chain *directory, const char *name,
                  struct short_slot *slot, uint64_t *position);

int fat_delete_entry(struct volume *volume, struct chain *directory, const struct entry *entry);

/* Append a cluster full of unused slots. */
int fat_extend_directory(struct volume *volume, struct chain *directory);
