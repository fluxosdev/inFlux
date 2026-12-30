#include "drivers/partitions.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "drivers/block.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"

/* --- Structures on the disk ------------------------------------------------ */

struct mbr_entry {
    uint8_t status; /* 0x80 if the BIOS should boot from it, else 0 */
    uint8_t first_chs[3];
    uint8_t type; /* 0 if the entry is not used */
    uint8_t last_chs[3];
    uint32_t first_sector;
    uint32_t sectors;
} __attribute__((packed));

#define MBR_ENTRIES 4

struct mbr {
    uint8_t code[446];
    struct mbr_entry entries[MBR_ENTRIES];
    uint16_t signature;
} __attribute__((packed));

_Static_assert(sizeof(struct mbr) == 512, "MBR layout");

#define MBR_SIGNATURE 0xAA55

#define TYPE_EXTENDED     0x05
#define TYPE_EXTENDED_LBA 0x0F
#define TYPE_GPT          0xEE /* a placeholder for old software, covering the whole disk */

struct gpt_header {
    char signature[8];
    uint32_t revision;
    uint32_t header_size;
    uint32_t header_checksum;
    uint32_t reserved;
    uint64_t own_sector;
    uint64_t other_sector;
    uint64_t first_usable;
    uint64_t last_usable;
    uint8_t disk_id[16];
    uint64_t entries_sector;
    uint32_t entry_count;
    uint32_t entry_size;
    uint32_t entries_checksum;
} __attribute__((packed));

struct gpt_entry {
    uint8_t type[16]; /* all zero if the entry is not used */
    uint8_t id[16];
    uint64_t first_sector;
    uint64_t last_sector;
    uint64_t attributes;
    uint16_t name[36];
} __attribute__((packed));

_Static_assert(sizeof(struct gpt_entry) == 128, "GPT entry layout");

#define MAX_GPT_ENTRIES 128
#define MAX_LOGICAL     60 /* also ends chains that lead back to themselves */
#define FIRST_LOGICAL   5

#define MAX_PARTITIONS (MBR_ENTRIES + MAX_GPT_ENTRIES)

/* --- Search ---------------------------------------------------------------- */

struct search {
    struct block_device *disk;
    uint8_t *sector; /* a buffer for one */
    struct {
        uint64_t first, count;
    } found[MAX_PARTITIONS];
    unsigned found_count;
};

static bool read_sector(struct search *search, uint64_t sector)
{
    uint32_t size = search->disk->sector_size;
    return sector < search->disk->sectors &&
           block_read(search->disk, sector * size, search->sector, size) == 0;
}

/* Add a partition, unless it cannot be right: file systems rely on not getting in each other's
 * way. */
static void add(struct search *search, unsigned number, uint64_t first, uint64_t count)
{
    uint64_t sectors = search->disk->sectors;
    bool valid = first > 0 && count > 0 && first < sectors && count <= sectors - first &&
                 search->found_count < MAX_PARTITIONS;
    for (unsigned i = 0; i < search->found_count && valid; i++)
        valid = first + count <= search->found[i].first ||
                first >= search->found[i].first + search->found[i].count;
    if (!valid) {
        kprintf("block: ignoring partition %u of %s, which has an impossible place\n", number,
                search->disk->name);
        return;
    }
    search->found[search->found_count].first = first;
    search->found[search->found_count].count = count;
    search->found_count++;
    block_add_partition(search->disk, number, first, count);
}

static bool is_extended(uint8_t type)
{
    return type == TYPE_EXTENDED || type == TYPE_EXTENDED_LBA;
}

/* An extended partition contains a linked list of tables. The first entry in each is a logical
 * partition, relative to that table, and the second one leads to the next table, relative to
 * the extended partition. */
static void find_logical(struct search *search, uint64_t extended)
{
    uint64_t table = extended;
    unsigned number = FIRST_LOGICAL;
    for (int i = 0; i < MAX_LOGICAL; i++) {
        if (!read_sector(search, table))
            return;
        const struct mbr *mbr = (const struct mbr *)search->sector;
        if (mbr->signature != MBR_SIGNATURE)
            return;
        const struct mbr_entry logical = mbr->entries[0], next = mbr->entries[1];
        if (logical.type != 0)
            add(search, number++, table + logical.first_sector, logical.sectors);
        if (!is_extended(next.type) || next.first_sector == 0)
            return;
        table = extended + next.first_sector;
    }
}

/* Returns whether there is a usable table that starts with the header in the given sector. */
static bool find_gpt(struct search *search, uint64_t header_sector)
{
    if (!read_sector(search, header_sector))
        return false;
    const struct gpt_header header = *(const struct gpt_header *)search->sector;
    uint32_t sector_size = search->disk->sector_size;
    if (memcmp(header.signature, "EFI PART", 8) != 0 || header.own_sector != header_sector ||
        header.entry_size < sizeof(struct gpt_entry) || header.entry_size > sector_size ||
        sector_size % header.entry_size != 0)
        return false;

    static const uint8_t unused[16];
    uint32_t per_sector = sector_size / header.entry_size;
    for (unsigned i = 0; i < header.entry_count && i < MAX_GPT_ENTRIES; i++) {
        if (i % per_sector == 0 && !read_sector(search, header.entries_sector + i / per_sector))
            break;
        const struct gpt_entry *entry =
            (const struct gpt_entry *)(search->sector + i % per_sector * header.entry_size);
        if (memcmp(entry->type, unused, sizeof(unused)) != 0)
            add(search, i + 1, entry->first_sector, entry->last_sector - entry->first_sector + 1);
    }
    return true;
}

/* A file system that covers a whole disk usually has the same signature, but something else in
 * place of the table. */
static bool is_table(const struct mbr *mbr)
{
    if (mbr->signature != MBR_SIGNATURE)
        return false;
    for (int i = 0; i < MBR_ENTRIES; i++) {
        if (mbr->entries[i].status & 0x7F)
            return false;
    }
    return true;
}

static void find(struct search *search)
{
    if (!read_sector(search, 0))
        return;
    const struct mbr mbr = *(const struct mbr *)search->sector;
    if (!is_table(&mbr))
        return;
    for (int i = 0; i < MBR_ENTRIES; i++) {
        if (mbr.entries[i].type != TYPE_GPT)
            continue;
        /* The second one is a copy, in case the first is damaged. */
        if (!find_gpt(search, 1) && !find_gpt(search, search->disk->sectors - 1))
            kprintf("block: the partition table of %s is damaged\n", search->disk->name);
        return;
    }

    for (unsigned i = 0; i < MBR_ENTRIES; i++) {
        const struct mbr_entry *entry = &mbr.entries[i];
        /* One that starts with the table itself stands for the whole disk. */
        if (entry->type != 0 && entry->first_sector != 0 && !is_extended(entry->type))
            add(search, i + 1, entry->first_sector, entry->sectors);
    }
    for (unsigned i = 0; i < MBR_ENTRIES; i++) {
        if (is_extended(mbr.entries[i].type) && mbr.entries[i].first_sector != 0)
            find_logical(search, mbr.entries[i].first_sector);
    }
}

void partitions_find(struct block_device *disk)
{
    struct search *search = kmalloc(sizeof(*search));
    uint8_t *sector = kmalloc(disk->sector_size);
    if (search && sector) {
        search->disk = disk;
        search->sector = sector;
        search->found_count = 0;
        find(search);
    } else {
        kprintf("block: out of memory while looking for partitions of %s\n", disk->name);
    }
    kfree(sector);
    kfree(search);
}
