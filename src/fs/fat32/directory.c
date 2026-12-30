#include "abi/errno.h"
#include "fs/cache.h"
#include "fs/fat32/volume.h"
#include "lib/string.h"
#include "lib/unicode.h"

/* --- Slots ----------------------------------------------------------------- */

/* Find out where on the volume a slot of a directory is. Returns 1, or 0 if the directory ends
 * before. */
static int find_slot(struct volume *volume, struct chain *directory, uint32_t offset,
                     uint64_t *position)
{
    *position = 0;
    if (offset >= MAX_DIRECTORY_SIZE)
        return 0;
    uint32_t cluster;
    int error = fat_chain_find(volume, directory, offset / volume->cluster_size, &cluster);
    if (error || !cluster)
        return error;
    *position = fat_cluster_position(volume, cluster) + offset % volume->cluster_size;
    return 1;
}

uint32_t fat_get_cluster(const struct volume *volume, const struct short_slot *slot)
{
    uint32_t cluster = ((uint32_t)slot->cluster_high << 16 | slot->cluster_low) & 0x0FFFFFFF;
    return fat_is_cluster(volume, cluster) ? cluster : 0;
}

void fat_set_cluster(struct short_slot *slot, uint32_t cluster)
{
    slot->cluster_high = (uint16_t)(cluster >> 16);
    slot->cluster_low = (uint16_t)cluster;
}

/* --- Reading --------------------------------------------------------------- */

/* Collect a part of a long name. */
static void take_long_slot(struct long_name *name, const struct long_slot *slot, uint32_t offset)
{
    unsigned number = slot->number & ~(unsigned)LAST_LONG_SLOT;
    if (slot->number & LAST_LONG_SLOT) {
        name->valid = number > 0 && number <= MAX_LONG_SLOTS;
        name->checksum = slot->checksum;
        name->offset = offset;
        memset(name->units, 0, sizeof(name->units));
    } else if (number == 0 || number != name->remaining || slot->checksum != name->checksum) {
        name->valid = false;
    }
    if (!name->valid)
        return;
    name->remaining = number - 1;
    uint16_t *units = name->units + (number - 1) * UNITS_PER_SLOT;
    memcpy(units, slot->units1, sizeof(slot->units1));
    memcpy(units + 5, slot->units2, sizeof(slot->units2));
    memcpy(units + 11, slot->units3, sizeof(slot->units3));
}

/* Convert the collected name to text. Returns false if it is not one that can be used. */
static bool show_long_name(const struct long_name *name, const struct short_slot *slot,
                           char *text, size_t size)
{
    if (!name->valid || name->remaining > 0 || name->checksum != fat_checksum(slot->name))
        return false;
    size_t count = 0;
    while (count < MAX_LONG_SLOTS * UNITS_PER_SLOT && name->units[count]) {
        if (name->units[count] == '/')
            return false;
        count++;
    }
    return count > 0 && utf16_to_utf8(name->units, count, text, size) &&
           strcmp(text, ".") != 0 && strcmp(text, "..") != 0;
}

int fat_read_entry(struct volume *volume, struct chain *directory, uint32_t *offset,
                   struct entry *entry)
{
    struct long_name *long_name = &volume->long_name;
    struct short_slot *slot = &entry->slot;
    long_name->valid = false;
    for (;; *offset += SLOT_SIZE) {
        int result = find_slot(volume, directory, *offset, &entry->position);
        if (result != 1)
            return result;
        int error = cache_read(volume->cache, entry->position, slot, sizeof(*slot));
        if (error)
            return error;
        if (slot->name[0] == SLOT_END)
            return 0;
        if (slot->name[0] != SLOT_DELETED &&
            (slot->attributes & ATTRIBUTES_MASK) == ATTRIBUTES_LONG_NAME) {
            take_long_slot(long_name, (const struct long_slot *)slot, *offset);
            continue;
        }
        /* The only short names that start with a dot are "." and "..". */
        if (slot->name[0] != SLOT_DELETED && slot->name[0] != '.' &&
            !(slot->attributes & ATTRIBUTE_LABEL))
            break;
        long_name->valid = false;
    }

    entry->offset = *offset;
    entry->first_offset = *offset;
    *offset += SLOT_SIZE;
    fat_show_short_name(slot, entry->short_name, sizeof(entry->short_name));
    if (long_name->valid && long_name->remaining == 0 &&
        long_name->checksum == fat_checksum(slot->name))
        entry->first_offset = long_name->offset; /* also if we cannot show it */
    if (!show_long_name(long_name, slot, entry->name, sizeof(entry->name)))
        strcpy(entry->name, entry->short_name);
    return 1;
}

int fat_find_entry(struct volume *volume, struct chain *directory, const char *name,
                   struct entry *entry)
{
    uint32_t offset = 0;
    int result;
    while ((result = fat_read_entry(volume, directory, &offset, entry)) == 1) {
        if (utf8_equal_ignoring_case(entry->name, name) ||
            utf8_equal_ignoring_case(entry->short_name, name))
            break;
    }
    return result;
}

/* --- Writing --------------------------------------------------------------- */

int fat_extend_directory(struct volume *volume, struct chain *directory)
{
    int error = fat_chain_append(volume, directory);
    if (error)
        return error;
    return cache_write_zeros(volume->cache, fat_cluster_position(volume, directory->cluster),
                             volume->cluster_size);
}

/* Find `count` unused slots in a row, and extend the directory if there are none. */
static int find_free_slots(struct volume *volume, struct chain *directory, unsigned count,
                           uint32_t *start)
{
    bool ended = false; /* from here on, nothing has been used yet */
    unsigned found = 0;
    uint32_t offset = 0;
    uint64_t position;
    while (found < count) {
        if (offset >= MAX_DIRECTORY_SIZE)
            return -ENOSPC;
        int result = find_slot(volume, directory, offset, &position);
        if (result < 0)
            return result;
        if (result == 0) {
            int error = fat_extend_directory(volume, directory);
            if (error)
                return error;
            ended = true;
            continue;
        }
        uint8_t first_byte = SLOT_END;
        if (!ended) {
            int error = cache_read(volume->cache, position, &first_byte, 1);
            if (error)
                return error;
            ended = first_byte == SLOT_END;
        }
        if (first_byte != SLOT_END && first_byte != SLOT_DELETED)
            found = 0;
        else if (found++ == 0)
            *start = offset;
        offset += SLOT_SIZE;
    }
    if (!ended)
        return 0;

    /* The new entry replaces the mark at the end, so make sure that there is another one. What
     * comes after the old one can be anything. */
    int result = find_slot(volume, directory, offset, &position);
    static const uint8_t end = SLOT_END;
    return result == 1 ? cache_write(volume->cache, position, &end, 1) : result;
}

/* Make a short name unique, by giving it the smallest number that no other one has. */
static int choose_tail(struct volume *volume, struct chain *directory,
                       uint8_t name[SHORT_NAME_LENGTH])
{
    memset(volume->used_tails, 0, sizeof(volume->used_tails));
    struct entry entry;
    uint32_t offset = 0;
    int result;
    while ((result = fat_read_entry(volume, directory, &offset, &entry)) == 1) {
        /* A long name must not look the same either. */
        uint8_t other[SHORT_NAME_LENGTH];
        int units = utf8_to_utf16(entry.name, volume->long_name.units, MAX_LONG_NAME);
        unsigned tails[2] = { fat_find_tail(name, entry.slot.name), 0 };
        if (units > 0 && fat_make_short_name(volume->long_name.units, (size_t)units, other) !=
                         SHORT_NAME_LOSSY)
            tails[1] = fat_find_tail(name, other);
        for (int i = 0; i < 2; i++) {
            if (tails[i] < MAX_TAIL)
                volume->used_tails[tails[i] / 64] |= 1ul << tails[i] % 64;
        }
    }
    if (result < 0)
        return result;
    for (unsigned tail = 1; tail < MAX_TAIL; tail++) {
        if (!(volume->used_tails[tail / 64] >> tail % 64 & 1)) {
            fat_add_tail(name, tail);
            return 0;
        }
    }
    return -ENOSPC;
}

/* Write part `number` of the name, counted from 1. */
static int write_long_slot(struct volume *volume, uint64_t position, unsigned number,
                           unsigned last, size_t count, uint8_t checksum)
{
    uint16_t units[UNITS_PER_SLOT];
    size_t start = (number - 1) * UNITS_PER_SLOT;
    for (size_t i = 0; i < UNITS_PER_SLOT; i++) /* a terminator, if there is room, then ones */
        units[i] = start + i < count ? volume->new_name[start + i]
                                     : start + i == count ? 0 : 0xFFFF;
    struct long_slot slot = {
        .number = (uint8_t)(number | (number == last ? LAST_LONG_SLOT : 0)),
        .attributes = ATTRIBUTES_LONG_NAME,
        .checksum = checksum,
    };
    memcpy(slot.units1, units, sizeof(slot.units1));
    memcpy(slot.units2, units + 5, sizeof(slot.units2));
    memcpy(slot.units3, units + 11, sizeof(slot.units3));
    return cache_write(volume->cache, position, &slot, sizeof(slot));
}

int fat_add_entry(struct volume *volume, struct chain *directory, const char *name,
                  struct short_slot *slot, uint64_t *position)
{
    int count = utf8_to_utf16(name, volume->new_name, MAX_LONG_NAME);
    if (count < 0)
        return count;
    if (!fat_is_valid_name(volume->new_name, (size_t)count))
        return -EINVAL;

    enum short_name_fit fit = fat_make_short_name(volume->new_name, (size_t)count, slot->name);
    int error = fit == SHORT_NAME_LOSSY ? choose_tail(volume, directory, slot->name) : 0;
    slot->case_flags = 0;
    unsigned long_slots =
        fit == SHORT_NAME_EXACT ? 0 : ((unsigned)count + UNITS_PER_SLOT - 1) / UNITS_PER_SLOT;
    uint32_t offset;
    if (!error)
        error = find_free_slots(volume, directory, long_slots + 1, &offset);

    for (unsigned number = long_slots; !error; number--, offset += SLOT_SIZE) {
        int result = find_slot(volume, directory, offset, position);
        if (result != 1)
            return result < 0 ? result : fat_report_damage(volume);
        if (number == 0)
            return cache_write(volume->cache, *position, slot, sizeof(*slot));
        error = write_long_slot(volume, *position, number, long_slots, (size_t)count,
                                fat_checksum(slot->name));
    }
    return error;
}

int fat_delete_entry(struct volume *volume, struct chain *directory, const struct entry *entry)
{
    static const uint8_t deleted = SLOT_DELETED;
    for (uint32_t offset = entry->first_offset; offset <= entry->offset; offset += SLOT_SIZE) {
        uint64_t position;
        int result = find_slot(volume, directory, offset, &position);
        if (result != 1)
            return result < 0 ? result : fat_report_damage(volume);
        int error = cache_write(volume->cache, position, &deleted, 1);
        if (error)
            return error;
    }
    return 0;
}
