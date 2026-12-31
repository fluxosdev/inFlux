#include "drivers/partitions.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/errno.h"
#include "arch/x86_64/cpu.h"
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

#define TYPE_FAT32        0x0C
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

#define GPT_SECTOR      1       /* of the first header */
#define GPT_REVISION    0x10000
#define MAX_GPT_ENTRIES 128     /* that are looked at, and how many a new table has */
#define MAX_GPT_SIZE    0x20000 /* in bytes, of all entries */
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
static void add(struct search *search, unsigned number, uint64_t first, uint64_t count,
                const uint8_t *id)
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
    block_add_partition(search->disk, number, first, count, id);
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
            add(search, number++, table + logical.first_sector, logical.sectors, NULL);
        if (!is_extended(next.type) || next.first_sector == 0)
            return;
        table = extended + next.first_sector;
    }
}

/* A GPT in memory. */
struct gpt {
    struct gpt_header header;
    uint8_t *entries;
    size_t size; /* of the entries, in whole sectors */
};

static uint32_t checksum(const void *data, size_t size)
{
    const uint8_t *bytes = data;
    uint32_t value = 0xFFFFFFFF;
    for (size_t i = 0; i < size; i++) {
        value ^= bytes[i];
        for (int bit = 0; bit < 8; bit++)
            value = value >> 1 ^ (value & 1 ? 0xEDB88320 : 0);
    }
    return ~value;
}

static struct gpt_entry *entry_of(const struct gpt *gpt, unsigned index)
{
    return (struct gpt_entry *)(gpt->entries + index * gpt->header.entry_size);
}

static bool is_used(const struct gpt_entry *entry)
{
    static const uint8_t unused[16];
    return memcmp(entry->type, unused, sizeof(unused)) != 0;
}

/* Read the table whose header is in the given sector. Fails with -EIO if it is not a valid one.
 * The caller has to free the entries. */
static int read_gpt(struct block_device *disk, uint64_t header_sector, struct gpt *gpt)
{
    uint32_t sector_size = disk->sector_size;
    if (header_sector >= disk->sectors)
        return -EIO;
    uint8_t *sector = kmalloc(sector_size);
    if (!sector)
        return -ENOMEM;
    int error = block_read(disk, header_sector * sector_size, sector, sector_size);
    struct gpt_header *header = (struct gpt_header *)sector;
    gpt->header = *header;
    uint32_t expected = header->header_checksum;
    header->header_checksum = 0;
    if (!error && (memcmp(header->signature, "EFI PART", 8) != 0 ||
                   header->own_sector != header_sector || header->header_size < sizeof(*header) ||
                   header->header_size > sector_size ||
                   checksum(sector, header->header_size) != expected))
        error = -EIO;
    kfree(sector);
    if (error)
        return error;

    header = &gpt->header;
    uint64_t size = (uint64_t)header->entry_count * header->entry_size;
    if (header->entry_size < sizeof(struct gpt_entry) || header->entry_size > sector_size ||
        sector_size % header->entry_size != 0 || size == 0 || size > MAX_GPT_SIZE)
        return -EIO;
    gpt->size = (size + sector_size - 1) / sector_size * sector_size;
    if (header->entries_sector >= disk->sectors ||
        gpt->size / sector_size > disk->sectors - header->entries_sector)
        return -EIO;
    gpt->entries = kmalloc(gpt->size);
    if (!gpt->entries)
        return -ENOMEM;
    error = block_read(disk, header->entries_sector * sector_size, gpt->entries, gpt->size);
    if (!error && checksum(gpt->entries, size) != header->entries_checksum)
        error = -EIO;
    if (error)
        kfree(gpt->entries);
    return error;
}

/* Read the first table or, if it is damaged, its copy at the end of the disk. */
static int read_any_gpt(struct block_device *disk, struct gpt *gpt)
{
    int error = read_gpt(disk, GPT_SECTOR, gpt);
    return error == -EIO ? read_gpt(disk, disk->sectors - 1, gpt) : error;
}

/* Returns whether there is a usable table. */
static bool find_gpt(struct search *search)
{
    struct gpt gpt;
    if (read_any_gpt(search->disk, &gpt) != 0)
        return false;
    for (unsigned i = 0; i < gpt.header.entry_count && i < MAX_GPT_ENTRIES; i++) {
        const struct gpt_entry *entry = entry_of(&gpt, i);
        if (is_used(entry))
            add(search, i + 1, entry->first_sector, entry->last_sector - entry->first_sector + 1,
                entry->id);
    }
    kfree(gpt.entries);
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
        if (find_gpt(search))
            search->disk->table = TABLE_GPT;
        else
            kprintf("block: the partition table of %s is damaged\n", search->disk->name);
        return;
    }

    for (unsigned i = 0; i < MBR_ENTRIES; i++) {
        const struct mbr_entry *entry = &mbr.entries[i];
        if (entry->type != 0)
            search->disk->table = TABLE_MBR;
        /* One that starts with the table itself stands for the whole disk. */
        if (entry->type != 0 && entry->first_sector != 0 && !is_extended(entry->type))
            add(search, i + 1, entry->first_sector, entry->sectors, NULL);
    }
    for (unsigned i = 0; i < MBR_ENTRIES; i++) {
        if (is_extended(mbr.entries[i].type) && mbr.entries[i].first_sector != 0)
            find_logical(search, mbr.entries[i].first_sector);
    }
}

void partitions_find(struct block_device *disk)
{
    disk->table = TABLE_NONE;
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

/* --- Changing a GPT -------------------------------------------------------- */

static int write_sector(struct block_device *disk, uint64_t sector, const void *data, size_t size)
{
    uint8_t *buffer = kmalloc(disk->sector_size);
    if (!buffer)
        return -ENOMEM;
    memset(buffer, 0, disk->sector_size);
    memcpy(buffer, data, size);
    int error = block_write(disk, sector * disk->sector_size, buffer, disk->sector_size);
    kfree(buffer);
    return error;
}

/* Write one of the two tables, and make sure that it is there. */
static int write_one_gpt(struct block_device *disk, const struct gpt *gpt, uint64_t own_sector,
                         uint64_t other_sector, uint64_t entries_sector)
{
    struct gpt_header header = gpt->header;
    header.header_size = sizeof(header);
    header.own_sector = own_sector;
    header.other_sector = other_sector;
    header.entries_sector = entries_sector;
    header.entries_checksum =
        checksum(gpt->entries, (size_t)header.entry_count * header.entry_size);
    header.header_checksum = 0;
    header.header_checksum = checksum(&header, sizeof(header));
    int error = block_write(disk, entries_sector * disk->sector_size, gpt->entries, gpt->size);
    if (!error)
        error = write_sector(disk, own_sector, &header, sizeof(header));
    return error ? error : block_flush(disk);
}

/* Write both tables. The one that this has been read from comes last, so that there is a valid one
 * at any time, even if the power fails. */
static int write_gpt(struct block_device *disk, const struct gpt *gpt)
{
    const struct gpt_header *header = &gpt->header;
    uint64_t length = gpt->size / disk->sector_size;
    bool is_first = header->own_sector == GPT_SECTOR;
    uint64_t last = is_first ? header->other_sector : header->own_sector;
    uint64_t first_entries = is_first ? header->entries_sector : GPT_SECTOR + 1;
    uint64_t last_entries = is_first ? last - length : header->entries_sector;

    /* Nothing of this may be where partitions can be. */
    if (header->first_usable > header->last_usable || last >= disk->sectors || last < length ||
        first_entries <= GPT_SECTOR || first_entries > header->first_usable ||
        length > header->first_usable - first_entries || last_entries <= header->last_usable ||
        last_entries > last - length)
        return -EIO;

    int error = 0;
    for (int i = 0; i < 2 && !error; i++) {
        if ((i == 0) == is_first)
            error = write_one_gpt(disk, gpt, last, GPT_SECTOR, last_entries);
        else
            error = write_one_gpt(disk, gpt, GPT_SECTOR, last, first_entries);
    }
    return error;
}

/* Make an id that no other disk or partition has. */
static void make_id(uint8_t id[16])
{
    static uint64_t state;
    for (int i = 0; i < 16; i += 8) {
        state += read_tsc() + 0x9E3779B97F4A7C15;
        uint64_t value = state;
        value = (value ^ value >> 30) * 0xBF58476D1CE4E5B9;
        value = (value ^ value >> 27) * 0x94D049BB133111EB;
        value ^= value >> 31;
        memcpy(id + i, &value, 8);
    }
    id[7] = (uint8_t)((id[7] & 0x0F) | 0x40); /* the kind of id that is random */
    id[8] = (uint8_t)((id[8] & 0x3F) | 0x80);
}

/* The types of partitions. */
static const uint8_t gpt_types[][16] = {
    /* "Basic data", which is what FAT32 is used with. */
    [KIND_FILES] = { 0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44,
                          0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7 },
    /* The "BIOS boot partition". */
    [KIND_BOOT_CODE] = { 'H', 'a', 'h', '!', 'I', 'd', 'o', 'n',
                                   't', 'N', 'e', 'e', 'd', 'E', 'F', 'I' },
    /* The "EFI system partition". */
    [KIND_SYSTEM] = { 0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
                                0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B },
};

static int add_to_gpt(struct block_device *disk, uint64_t first, uint64_t count,
                      enum partition_kind kind)
{
    struct gpt gpt;
    int error = read_any_gpt(disk, &gpt);
    if (error)
        return error;
    uint64_t last = first + count - 1;
    struct gpt_entry *free_entry = NULL;
    for (unsigned i = 0; i < gpt.header.entry_count; i++) {
        struct gpt_entry *entry = entry_of(&gpt, i);
        if (!is_used(entry) && !free_entry && i < MAX_GPT_ENTRIES)
            free_entry = entry;
        else if (is_used(entry) && first <= entry->last_sector && last >= entry->first_sector)
            error = -EEXIST;
    }
    if (!error &&
        (!free_entry || first < gpt.header.first_usable || last > gpt.header.last_usable))
        error = -ENOSPC;
    if (!error) {
        memset(free_entry, 0, gpt.header.entry_size);
        memcpy(free_entry->type, gpt_types[kind], sizeof(free_entry->type));
        make_id(free_entry->id);
        free_entry->first_sector = first;
        free_entry->last_sector = last;
        error = write_gpt(disk, &gpt);
    }
    kfree(gpt.entries);
    return error;
}

static int remove_from_gpt(struct block_device *disk, unsigned number)
{
    struct gpt gpt;
    int error = read_any_gpt(disk, &gpt);
    if (error)
        return error;
    if (number == 0 || number > gpt.header.entry_count || number > MAX_GPT_ENTRIES ||
        !is_used(entry_of(&gpt, number - 1))) {
        error = -ENODEV;
    } else {
        memset(entry_of(&gpt, number - 1), 0, gpt.header.entry_size);
        error = write_gpt(disk, &gpt);
    }
    kfree(gpt.entries);
    return error;
}

int partitions_find_boot_code(struct block_device *disk, uint64_t *first, uint64_t *count)
{
    if (disk->table != TABLE_GPT)
        return -ENODEV;
    struct gpt gpt;
    int error = read_any_gpt(disk, &gpt);
    if (error)
        return error;
    error = -ENODEV;
    for (unsigned i = 0; i < gpt.header.entry_count && i < MAX_GPT_ENTRIES && error; i++) {
        const struct gpt_entry *entry = entry_of(&gpt, i);
        if (memcmp(entry->type, gpt_types[KIND_BOOT_CODE], sizeof(entry->type)) != 0 ||
            entry->first_sector < gpt.header.first_usable ||
            entry->last_sector > gpt.header.last_usable ||
            entry->first_sector > entry->last_sector)
            continue;
        *first = entry->first_sector;
        *count = entry->last_sector - entry->first_sector + 1;
        error = 0;
    }
    kfree(gpt.entries);
    return error;
}

/* The place of a new table: how many sectors its entries need at both ends. */
static uint64_t new_gpt_length(const struct block_device *disk)
{
    uint64_t size = MAX_GPT_ENTRIES * sizeof(struct gpt_entry);
    return (size + disk->sector_size - 1) / disk->sector_size;
}

int partitions_check_new(struct block_device *disk, uint64_t first, uint64_t count)
{
    uint64_t length = new_gpt_length(disk), sectors = disk->sectors;
    if (count == 0)
        return -EINVAL;
    if (sectors < 2 * length + 4 || first < length + 2 || first >= sectors - length - 1 ||
        count > sectors - length - 1 - first)
        return -ENOSPC;
    return 0;
}

int partitions_create_table(struct block_device *disk)
{
    uint64_t length = new_gpt_length(disk), last = disk->sectors - 1;
    struct gpt gpt = {
        .header = {
            .signature = { 'E', 'F', 'I', ' ', 'P', 'A', 'R', 'T' },
            .revision = GPT_REVISION,
            .own_sector = GPT_SECTOR,
            .other_sector = last,
            .first_usable = GPT_SECTOR + 1 + length,
            .last_usable = last - length - 1,
            .entries_sector = GPT_SECTOR + 1,
            .entry_count = MAX_GPT_ENTRIES,
            .entry_size = sizeof(struct gpt_entry),
        },
        .size = length * disk->sector_size,
    };
    make_id(gpt.header.disk_id);
    gpt.entries = kmalloc(gpt.size);
    if (!gpt.entries)
        return -ENOMEM;
    memset(gpt.entries, 0, gpt.size);
    int error = write_gpt(disk, &gpt);
    kfree(gpt.entries);
    if (error)
        return error;

    const struct mbr mbr = {
        .entries = { {
            .first_chs = { 0x00, 0x02, 0x00 },
            .type = TYPE_GPT,
            .last_chs = { 0xFF, 0xFF, 0xFF },
            .first_sector = GPT_SECTOR,
            .sectors = last > UINT32_MAX ? UINT32_MAX : (uint32_t)last,
        } },
        .signature = MBR_SIGNATURE,
    };
    error = write_sector(disk, 0, &mbr, sizeof(mbr));
    if (!error)
        error = block_flush(disk);
    if (!error)
        disk->table = TABLE_GPT;
    return error;
}

/* --- Changing the table of a PC -------------------------------------------- */

static int write_table(struct search *search, uint64_t sector)
{
    uint32_t size = search->disk->sector_size;
    int error = block_write(search->disk, sector * size, search->sector, size);
    return error ? error : block_flush(search->disk);
}

static int add_to_mbr(struct search *search, uint64_t first, uint64_t count)
{
    if (!read_sector(search, 0))
        return -EIO;
    struct mbr *mbr = (struct mbr *)search->sector;
    struct mbr_entry *free_entry = NULL;
    for (int i = MBR_ENTRIES - 1; i >= 0; i--) {
        struct mbr_entry *entry = &mbr->entries[i];
        if (entry->type == 0)
            free_entry = entry;
        else if (first < (uint64_t)entry->first_sector + entry->sectors &&
                 first + count > entry->first_sector)
            return -EEXIST;
    }
    if (!free_entry || first + count > UINT32_MAX)
        return -ENOSPC;
    *free_entry = (struct mbr_entry){
        .first_chs = { 0xFE, 0xFF, 0xFF }, /* that is, only the numbers of the sectors count */
        .type = TYPE_FAT32,
        .last_chs = { 0xFE, 0xFF, 0xFF },
        .first_sector = (uint32_t)first,
        .sectors = (uint32_t)count,
    };
    return write_table(search, 0);
}

/* Remove a logical partition by marking its table as empty, which stays in the list. The numbers of
 * those after it change. Without any left, the extended partition goes away as well. */
static int remove_logical(struct search *search, unsigned number, int extended_entry)
{
    struct mbr *mbr = (struct mbr *)search->sector;
    uint64_t extended = mbr->entries[extended_entry].first_sector, table = extended, found = 0;
    unsigned count = 0;
    for (int i = 0; i < MAX_LOGICAL; i++) {
        if (!read_sector(search, table))
            return -EIO;
        if (mbr->signature != MBR_SIGNATURE)
            break;
        if (mbr->entries[0].type != 0 && FIRST_LOGICAL + count++ == number)
            found = table;
        if (!is_extended(mbr->entries[1].type) || mbr->entries[1].first_sector == 0)
            break;
        table = extended + mbr->entries[1].first_sector;
    }
    if (!found)
        return -ENODEV;
    uint64_t changed = count == 1 ? 0 : found;
    if (!read_sector(search, changed))
        return -EIO;
    memset(&mbr->entries[count == 1 ? extended_entry : 0], 0, sizeof(mbr->entries[0]));
    return write_table(search, changed);
}

static int remove_from_mbr(struct search *search, unsigned number)
{
    if (!read_sector(search, 0))
        return -EIO;
    struct mbr *mbr = (struct mbr *)search->sector;
    int extended_entry = -1;
    for (int i = 0; i < MBR_ENTRIES; i++) {
        if (!is_extended(mbr->entries[i].type))
            continue;
        if (extended_entry >= 0 && number >= FIRST_LOGICAL)
            return -EINVAL; /* with two of them, it is not clear which partition is meant */
        extended_entry = i;
    }
    if (number >= FIRST_LOGICAL)
        return extended_entry >= 0 ? remove_logical(search, number, extended_entry) : -ENODEV;
    if (number == 0 || mbr->entries[number - 1].type == 0 ||
        is_extended(mbr->entries[number - 1].type))
        return -ENODEV;
    memset(&mbr->entries[number - 1], 0, sizeof(mbr->entries[0]));
    return write_table(search, 0);
}

/* --- Both ------------------------------------------------------------------ */

/* Change a table of a PC: add a partition, or remove one if `number` is not 0. */
static int change_mbr(struct block_device *disk, uint64_t first, uint64_t count, unsigned number)
{
    struct search *search = kmalloc(sizeof(*search));
    uint8_t *sector = kmalloc(disk->sector_size);
    int error = -ENOMEM;
    if (search && sector) {
        search->disk = disk;
        search->sector = sector;
        error = number ? remove_from_mbr(search, number) : add_to_mbr(search, first, count);
    }
    kfree(sector);
    kfree(search);
    return error;
}

int partitions_add(struct block_device *disk, uint64_t first, uint64_t count,
                   enum partition_kind kind)
{
    if (first == 0 || count == 0)
        return -EINVAL;
    if (first >= disk->sectors || count > disk->sectors - first)
        return -ENOSPC;
    switch (disk->table) {
    case TABLE_GPT: return add_to_gpt(disk, first, count, kind);
    case TABLE_MBR: return kind == KIND_FILES ? change_mbr(disk, first, count, 0) : -EINVAL;
    default:        return -EINVAL;
    }
}

int partitions_remove(struct block_device *disk, unsigned number)
{
    if (number == 0)
        return -ENODEV;
    switch (disk->table) {
    case TABLE_GPT: return remove_from_gpt(disk, number);
    case TABLE_MBR: return change_mbr(disk, 0, 0, number);
    default:        return -ENODEV;
    }
}
