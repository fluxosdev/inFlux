#include "fs/iso9660.h"

#include <stddef.h>

#include "abi/errno.h"
#include "drivers/block.h"
#include "fs/cache.h"
#include "fs/disk_node.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "lib/unicode.h"
#include "mm/heap.h"
#include "proc/mutex.h"

/*
 * A directory is a list of records, each with the name, place and size of a file. The standard
 * only allows short names in upper case, but there are two extensions for others:
 *
 * - Rock Ridge adds fields to the end of the records. Besides names in any form, they can make a
 *   record a symbolic link.
 * - Joliet has a second tree of directories, with names in UTF-16.
 *
 * Rock Ridge is preferred. As the VFS does not know symbolic links, they are followed here and
 * look like what they lead to.
 */

#define SECTOR_SIZE 2048

/* --- Structures on the disc ------------------------------------------------ */

/* Numbers exist in both byte orders, one after the other. Here the little-endian one is used. */
struct record_header {
    uint8_t length; /* of the whole record; 0 if there are no more in this sector */
    uint8_t attribute_blocks; /* they are in front of the contents */
    uint32_t block, block_big;
    uint32_t size, size_big;
    uint8_t time[7];
    uint8_t flags;
    uint8_t interleave_unit, interleave_gap;
    uint16_t volume, volume_big;
    uint8_t name_length;
} __attribute__((packed));

_Static_assert(sizeof(struct record_header) == 33, "ISO 9660 record layout");

#define RECORD_DIRECTORY  0x02
#define RECORD_ASSOCIATED 0x04 /* extra data for the file with the same name */
#define RECORD_CONTINUED  0x80 /* the next record has another part of the same file */

#define MAX_RECORD_SIZE 255

/* The disc starts with a list of these, from sector 16 on. */
struct descriptor {
    uint8_t type;
    char magic[5];
    uint8_t version;
    uint8_t unused[81];
    char escape_sequences[32]; /* tell which characters names consist of */
    uint8_t unused2[8];
    uint16_t block_size, block_size_big;
    uint8_t unused3[24];
    struct record_header root;
    uint8_t unused4[SECTOR_SIZE - 189];
} __attribute__((packed));

_Static_assert(sizeof(struct descriptor) == SECTOR_SIZE, "ISO 9660 descriptor layout");
_Static_assert(offsetof(struct descriptor, block_size) == 128, "ISO 9660 descriptor layout");
_Static_assert(offsetof(struct descriptor, root) == 156, "ISO 9660 descriptor layout");

#define FIRST_DESCRIPTOR 16
#define MAX_DESCRIPTORS  64

#define DESCRIPTOR_PRIMARY       1
#define DESCRIPTOR_SUPPLEMENTARY 2 /* Joliet, for one */
#define DESCRIPTOR_END           255

/* A field of Rock Ridge, or the more general system that it is based on. */
struct field {
    char type[2];
    uint8_t length;
    uint8_t version;
    uint8_t data[];
};

#define FIELD_HEADER_SIZE 4

#define NAME_FLAG_CURRENT 0x02 /* these stand for "." and ".." */
#define NAME_FLAG_PARENT  0x04
#define NAME_FLAG_ROOT    0x08 /* "/", only in links */
#define NAME_FLAG_CONTINUED 0x01

#define MAX_CONTINUATIONS 32

/* --- In memory ------------------------------------------------------------- */

struct extent {
    uint64_t position, size; /* in bytes */
};

struct node {
    struct disk_node base; /* must come first */
    struct volume *volume;
    uint64_t size;
    size_t extent_count;
    struct extent extents[]; /* the contents; a directory has one */
};

enum record_kind { KIND_FILE, KIND_DIRECTORY, KIND_LINK };

/* What a record, or several for a file with several parts, say. */
struct record {
    char name[NAME_MAX + 1];
    enum record_kind kind;
    bool relocated;    /* a directory that really belongs somewhere else */
    uint64_t position; /* of the first record, on the disc */
    uint64_t offset;   /* the same within the directory */
    uint64_t size;
    size_t extent_count;
    uint32_t moved_to; /* the block with the contents of a relocated directory, or 0 */
    uint8_t raw[MAX_RECORD_SIZE + 1]; /* the first record as it is on the disc */
};

/* Goes through the fields of a record. */
struct field_reader {
    size_t offset, length; /* in the area */
    uint32_t next_block, next_offset, next_length; /* where more fields are, if any */
    int continuations;
    uint8_t area[SECTOR_SIZE];
};

struct volume {
    struct block_device *device;
    struct cache *cache;
    struct mutex lock; /* protects the cache and the buffers below */
    struct disk_nodes nodes;
    uint64_t id; /* added to positions to get file ids */
    uint32_t block_size;
    bool joliet, rock_ridge;
    uint8_t fields_to_skip; /* bytes in front of the fields in each record */
    bool damage_reported;

    /* Too large for the stack. */
    struct record record;
    struct field_reader fields;
    struct descriptor descriptor;
};

#define MAX_LINKS 10 /* how many are followed to find one file */

static const struct inode_operations operations;

static struct node *to_node(struct inode *inode)
{
    return (struct node *)inode;
}

static int report_damage(struct volume *volume)
{
    if (!volume->damage_reported)
        kprintf("iso9660: the file system on %s is damaged\n", volume->device->name);
    volume->damage_reported = true;
    return -EIO;
}

/* --- Fields ---------------------------------------------------------------- */

static uint32_t read_number(const uint8_t *bytes)
{
    uint32_t value;
    memcpy(&value, bytes, sizeof(value));
    return value;
}

static void start_fields(struct volume *volume, const uint8_t *record, size_t skip)
{
    const struct record_header *header = (const struct record_header *)record;
    struct field_reader *reader = &volume->fields;
    size_t start = sizeof(*header) + header->name_length;
    start += start % 2 + skip; /* fields begin at an even offset */
    reader->length = start < header->length ? header->length - start : 0;
    memcpy(reader->area, record + start, reader->length);
    reader->offset = 0;
    reader->next_length = 0;
    reader->continuations = 0;
}

/* Returns 1 and the next field, or 0 at the end. */
static int next_field(struct volume *volume, const struct field **result)
{
    struct field_reader *reader = &volume->fields;
    for (;;) {
        const struct field *field = (const struct field *)(reader->area + reader->offset);
        size_t left = reader->length - reader->offset;
        bool valid = left >= FIELD_HEADER_SIZE && field->length >= FIELD_HEADER_SIZE &&
                     field->length <= left;
        if (valid && memcmp(field->type, "ST", 2) != 0) {
            reader->offset += field->length;
            if (memcmp(field->type, "CE", 2) != 0) {
                *result = field;
                return 1;
            }
            if (field->length >= FIELD_HEADER_SIZE + 24) {
                reader->next_block = read_number(&field->data[0]);
                reader->next_offset = read_number(&field->data[8]);
                reader->next_length = read_number(&field->data[16]);
            }
            continue;
        }
        if (reader->next_length == 0)
            return 0;
        if (reader->next_length > sizeof(reader->area) ||
            ++reader->continuations > MAX_CONTINUATIONS)
            return report_damage(volume);
        int error = cache_read(volume->cache,
                               (uint64_t)reader->next_block * volume->block_size +
                                   reader->next_offset, reader->area, reader->next_length);
        if (error)
            return error;
        reader->offset = 0;
        reader->length = reader->next_length;
        reader->next_length = 0;
    }
}

/* Append characters to a string. Returns false if it gets too long. */
static bool append(char *text, size_t size, const void *characters, size_t count)
{
    size_t length = strlen(text);
    if (count >= size - length)
        return false;
    memcpy(text + length, characters, count);
    text[length + count] = '\0';
    return true;
}

/* Get the name and the kind of a file from the Rock Ridge fields. */
static int read_fields(struct volume *volume, struct record *record)
{
    char name[NAME_MAX + 1] = "";
    const struct field *field;
    int result;
    start_fields(volume, record->raw, volume->fields_to_skip);
    while ((result = next_field(volume, &field)) == 1) {
        size_t size = field->length - FIELD_HEADER_SIZE;
        if (memcmp(field->type, "NM", 2) == 0 && size >= 1) {
            if (!(field->data[0] & (NAME_FLAG_CURRENT | NAME_FLAG_PARENT)) &&
                !append(name, sizeof(name), &field->data[1], size - 1))
                return report_damage(volume);
        } else if (memcmp(field->type, "SL", 2) == 0) {
            record->kind = KIND_LINK;
        } else if (memcmp(field->type, "RE", 2) == 0) {
            record->relocated = true;
        } else if (memcmp(field->type, "CL", 2) == 0 && size >= 4) {
            record->kind = KIND_DIRECTORY;
            record->moved_to = read_number(field->data);
        }
    }
    if (name[0])
        strcpy(record->name, name);
    return result;
}

/* Get the path that a symbolic link contains. */
static int read_link(struct volume *volume, const uint8_t *raw, char *target, size_t size)
{
    const struct field *field;
    int result;
    bool continued = true; /* the next component belongs to the previous one */
    target[0] = '\0';
    start_fields(volume, raw, volume->fields_to_skip);
    while ((result = next_field(volume, &field)) == 1) {
        if (memcmp(field->type, "SL", 2) != 0)
            continue;
        size_t field_size = field->length - FIELD_HEADER_SIZE;
        for (size_t i = 1; i + 2 <= field_size;) { /* the first byte has flags */
            uint8_t flags = field->data[i], length = field->data[i + 1];
            const uint8_t *text = &field->data[i + 2];
            i += 2 + length;
            if (i > field_size)
                return report_damage(volume);
            bool fits = continued || append(target, size, "/", 1);
            if (flags & NAME_FLAG_CURRENT)
                fits = fits && append(target, size, ".", 1);
            else if (flags & NAME_FLAG_PARENT)
                fits = fits && append(target, size, "..", 2);
            else if (flags & NAME_FLAG_ROOT)
                fits = fits && append(target, size, "/", 1);
            else
                fits = fits && append(target, size, text, length);
            if (!fits)
                return -ENAMETOOLONG;
            continued = flags & (NAME_FLAG_CONTINUED | NAME_FLAG_ROOT);
        }
    }
    return result;
}

/* --- Records --------------------------------------------------------------- */

/* Names in upper case, such as README.TXT;1, are shown as readme.txt. */
static void show_plain_name(const uint8_t *name, size_t length, char *text)
{
    size_t end = 0;
    for (; end < length && name[end] != ';'; end++) {
        char c = (char)name[end];
        text[end] = c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : c == '/' ? '_' : c;
    }
    while (end > 1 && text[end - 1] == '.')
        end--;
    text[end] = '\0';
}

static void show_joliet_name(const uint8_t *name, size_t length, char *text, size_t size)
{
    uint16_t units[MAX_RECORD_SIZE / 2];
    size_t count = length / 2;
    for (size_t i = 0; i < count; i++) {
        units[i] = (uint16_t)(name[2 * i] << 8 | name[2 * i + 1]);
        if (units[i] == '/')
            units[i] = '_';
    }
    if (count > 2 && units[count - 2] == ';' && units[count - 1] == '1')
        count -= 2;
    while (!utf16_to_utf8(units, count, text, size))
        count--; /* it gets longer than NAME_MAX, so cut it off */
}

/* Read the record at *offset in a directory, or the next one after it, and move *offset behind
 * it. Returns 1, or 0 at the end. */
static int read_raw(struct volume *volume, const struct extent *directory, uint64_t *offset,
                    uint8_t raw[MAX_RECORD_SIZE + 1])
{
    while (*offset < directory->size) {
        size_t left = SECTOR_SIZE - *offset % SECTOR_SIZE;
        uint64_t position = directory->position + *offset;
        int error = cache_read(volume->cache, position, raw, 1);
        if (error)
            return error;
        if (raw[0] == 0) {
            *offset += left;
            continue;
        }
        const struct record_header *header = (const struct record_header *)raw;
        if (header->length <= sizeof(*header) || header->length > left)
            return report_damage(volume);
        error = cache_read(volume->cache, position, raw, header->length);
        if (error)
            return error;
        if (header->name_length == 0 || header->name_length > header->length - sizeof(*header))
            return report_damage(volume);
        *offset += header->length;
        return 1;
    }
    return 0;
}

/* Interpret the record that is in `record->raw`. */
static int interpret(struct volume *volume, struct record *record)
{
    const struct record_header *header = (const struct record_header *)record->raw;
    const uint8_t *name = record->raw + sizeof(*header);
    record->kind = header->flags & RECORD_DIRECTORY ? KIND_DIRECTORY : KIND_FILE;
    record->relocated = false;
    record->moved_to = 0;
    if (volume->joliet)
        show_joliet_name(name, header->name_length, record->name, sizeof(record->name));
    else
        show_plain_name(name, header->name_length, record->name);
    return volume->rock_ridge ? read_fields(volume, record) : 0;
}

/* The same as read_raw() for everything that belongs to a file, and without what should not be
 * seen. The result is in `volume->record`. */
static int read_record(struct volume *volume, const struct extent *directory, uint64_t *offset)
{
    struct record *record = &volume->record;
    const struct record_header *header = (const struct record_header *)record->raw;
    int result;
    for (;;) {
        result = read_raw(volume, directory, offset, record->raw);
        if (result != 1)
            return result;
        record->offset = *offset - header->length;
        record->position = directory->position + record->offset;
        record->size = header->size;
        record->extent_count = 1;
        /* These names stand for "." and "..". */
        bool special = header->name_length == 1 && record->raw[sizeof(*header)] <= 1;
        if (special || header->flags & RECORD_ASSOCIATED)
            continue;
        int error = interpret(volume, record);
        if (error)
            return error;
        if (!record->relocated)
            break;
    }

    uint8_t flags = header->flags;
    while (flags & RECORD_CONTINUED) {
        uint8_t raw[MAX_RECORD_SIZE + 1];
        result = read_raw(volume, directory, offset, raw);
        if (result != 1)
            return result < 0 ? result : report_damage(volume);
        const struct record_header *next = (const struct record_header *)raw;
        flags = next->flags;
        record->size += next->size;
        record->extent_count++;
    }
    return 1;
}

static struct extent get_extent(const struct volume *volume, const uint8_t *raw)
{
    const struct record_header *header = (const struct record_header *)raw;
    uint64_t block = (uint64_t)header->block + header->attribute_blocks;
    return (struct extent){ block * volume->block_size, header->size };
}

/* --- Nodes ----------------------------------------------------------------- */

static struct node *allocate_node(struct volume *volume, enum inode_type type, uint64_t position,
                                  size_t extent_count)
{
    struct node *node = kmalloc(sizeof(*node) + extent_count * sizeof(node->extents[0]));
    if (!node)
        return NULL;
    *node = (struct node){
        .base = {
            .inode = { .operations = &operations, .type = type, .references = 1 },
            .position = position,
        },
        .volume = volume,
        .extent_count = extent_count,
    };
    return node;
}

/* Find the parts of a file or directory. */
static int read_extents(struct volume *volume, const struct extent *directory,
                        const struct record *record, struct node *node)
{
    uint8_t raw[MAX_RECORD_SIZE + 1];
    uint64_t offset = record->offset;
    if (record->moved_to) {
        /* The size is in the first record there, which describes the directory itself. */
        uint64_t moved_offset = 0;
        struct extent moved = { (uint64_t)record->moved_to * volume->block_size, SECTOR_SIZE };
        int result = read_raw(volume, &moved, &moved_offset, raw);
        if (result != 1)
            return result < 0 ? result : report_damage(volume);
        node->extents[0] = get_extent(volume, raw);
        return 0;
    }
    for (size_t i = 0; i < node->extent_count; i++) {
        int result = read_raw(volume, directory, &offset, raw);
        if (result != 1)
            return result < 0 ? result : report_damage(volume);
        if (((const struct record_header *)raw)->interleave_unit != 0) {
            kprintf("iso9660: interleaved files are not supported\n");
            return -EIO;
        }
        node->extents[i] = get_extent(volume, raw);
    }
    return 0;
}

/* Get a reference to the node for `volume->record`, which must not be a link. */
static int get_node(struct node *directory, struct inode **result)
{
    struct volume *volume = directory->volume;
    const struct record *record = &volume->record;
    struct disk_node *existing = disk_nodes_find(&volume->nodes, record->position);
    if (existing) {
        *result = &existing->inode;
        return 0;
    }
    bool is_directory = record->kind == KIND_DIRECTORY;
    struct node *node = allocate_node(volume, is_directory ? INODE_DIRECTORY : INODE_FILE,
                                      record->position, is_directory ? 1 : record->extent_count);
    if (!node)
        return -ENOMEM;
    node->size = is_directory ? 0 : record->size;
    int error = read_extents(volume, &directory->extents[0], record, node);
    if (error) {
        kfree(node);
        return error;
    }
    disk_nodes_add(&volume->nodes, &node->base, &directory->base);
    *result = &node->base.inode;
    return 0;
}

static void destroy_volume(struct volume *volume)
{
    cache_destroy(volume->cache);
    kfree(volume);
}

/* This does not take the lock, so references can also be put by who has it. */
static void iso_release(struct inode *inode)
{
    struct node *node = to_node(inode);
    struct volume *volume = node->volume;
    if (disk_nodes_release(&volume->nodes, &node->base))
        destroy_volume(volume);
}

/* --- Lookup ---------------------------------------------------------------- */

static int find(struct node *directory, const char *name, int *links, struct inode **result);

/* Follow a path from a directory. `links` is how many more links may be followed. */
static int follow(struct node *directory, char *path, int *links, struct inode **result)
{
    if (*path == '/') /* on the system where the disc was made */
        return -ENOENT;
    struct inode *current = &directory->base.inode;
    inode_get(current);
    while (*path) {
        const char *name = path;
        while (*path && *path != '/')
            path++;
        while (*path == '/')
            *path++ = '\0';
        struct inode *next;
        int error = current->type == INODE_DIRECTORY ? find(to_node(current), name, links, &next)
                                                     : -ENOTDIR;
        inode_put(current);
        if (error)
            return error;
        current = next;
    }
    *result = current;
    return 0;
}

/* Get the node for `volume->record`, or for what it leads to if it is a link. */
static int resolve(struct node *directory, int *links, struct inode **result)
{
    struct volume *volume = directory->volume;
    if (volume->record.kind != KIND_LINK)
        return get_node(directory, result);
    if ((*links)-- == 0)
        return -ELOOP;
    char *target = kmalloc(PATH_MAX);
    if (!target)
        return -ENOMEM;
    int error = read_link(volume, volume->record.raw, target, PATH_MAX);
    if (!error)
        error = follow(directory, target, links, result);
    kfree(target);
    return error;
}

static int find(struct node *directory, const char *name, int *links, struct inode **result)
{
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        struct disk_node *parent = name[1] ? directory->base.parent : NULL;
        *result = parent ? &parent->inode : &directory->base.inode;
        inode_get(*result);
        return 0;
    }
    struct volume *volume = directory->volume;
    uint64_t offset = 0;
    int found;
    while ((found = read_record(volume, &directory->extents[0], &offset)) == 1) {
        if (strcmp(volume->record.name, name) == 0)
            return resolve(directory, links, result);
    }
    return found < 0 ? found : -ENOENT;
}

static int iso_lookup(struct inode *inode, const char *name, struct inode **result)
{
    struct volume *volume = to_node(inode)->volume;
    int links = MAX_LINKS;
    mutex_lock(&volume->lock);
    int error = find(to_node(inode), name, &links, result);
    mutex_unlock(&volume->lock);
    return error;
}

/* --- The other operations -------------------------------------------------- */

static int iso_read_directory(struct inode *inode, uint64_t *cursor,
                              struct directory_entry *entry)
{
    struct node *directory = to_node(inode);
    struct volume *volume = directory->volume;
    const struct record *record = &volume->record;

    mutex_lock(&volume->lock);
    int found = read_record(volume, &directory->extents[0], cursor);
    if (found == 1) {
        bool is_link = record->kind == KIND_LINK;
        strcpy(entry->name, record->name);
        entry->type = record->kind == KIND_DIRECTORY ? INODE_DIRECTORY : INODE_FILE;
        entry->size = record->kind == KIND_FILE ? record->size : 0;
        struct inode *target;
        int links = MAX_LINKS;
        /* If it leads nowhere, it still is there. */
        if (is_link && resolve(directory, &links, &target) == 0) {
            entry->type = target->type;
            entry->size = to_node(target)->size;
            inode_put(target);
        }
    }
    mutex_unlock(&volume->lock);
    return found;
}

static int64_t iso_read(struct inode *inode, void *buffer, size_t count, uint64_t *offset)
{
    const struct node *file = to_node(inode);
    struct volume *volume = file->volume;
    if (*offset >= file->size)
        return 0;
    if (count > file->size - *offset)
        count = file->size - *offset;

    size_t done = 0;
    int error = 0;
    uint64_t start = 0; /* of the extent, in the file */
    mutex_lock(&volume->lock);
    for (size_t i = 0; i < file->extent_count && done < count && !error; i++) {
        const struct extent *extent = &file->extents[i];
        uint64_t position = *offset + done;
        if (position < start + extent->size) {
            uint64_t left = start + extent->size - position;
            size_t chunk = count - done < left ? count - done : left;
            error = cache_read(volume->cache, extent->position + (position - start),
                               (uint8_t *)buffer + done, chunk);
            if (!error)
                done += chunk;
        }
        start += extent->size;
    }
    mutex_unlock(&volume->lock);
    *offset += done;
    return done > 0 ? (int64_t)done : error;
}

static void iso_status(struct inode *inode, struct file_status *status)
{
    const struct node *node = to_node(inode);
    *status = (struct file_status){
        .type = inode->type,
        .size = node->size,
        .id = node->volume->id + node->base.position,
    };
}

/* Without those that change something, the VFS knows that this is not possible. */
static const struct inode_operations operations = {
    .read = iso_read,
    .status = iso_status,
    .lookup = iso_lookup,
    .read_directory = iso_read_directory,
    .release = iso_release,
};

/* --- Mounting -------------------------------------------------------------- */

static bool is_joliet(const struct descriptor *descriptor)
{
    const char *sequence = descriptor->escape_sequences;
    return sequence[0] == '%' && sequence[1] == '/' &&
           (sequence[2] == '@' || sequence[2] == 'C' || sequence[2] == 'E');
}

/* See whether the root directory has Rock Ridge fields. */
static int check_rock_ridge(struct volume *volume, const struct extent *root)
{
    uint8_t raw[MAX_RECORD_SIZE + 1];
    uint64_t offset = 0;
    int result = read_raw(volume, root, &offset, raw);
    if (result != 1)
        return result < 0 ? result : report_damage(volume);
    start_fields(volume, raw, 0);
    const struct field *field;
    result = next_field(volume, &field);
    if (result != 1 || memcmp(field->type, "SP", 2) != 0 || field->length < 7 ||
        field->data[0] != 0xBE || field->data[1] != 0xEF)
        return result < 0 ? result : 0;
    volume->fields_to_skip = field->data[2];
    while ((result = next_field(volume, &field)) == 1) {
        if (memcmp(field->type, "RR", 2) == 0 || memcmp(field->type, "PX", 2) == 0)
            volume->rock_ridge = true;
    }
    return result;
}

static int read_descriptors(struct volume *volume, struct extent *root)
{
    const struct descriptor *descriptor = &volume->descriptor;
    struct extent joliet_root = { 0 };
    bool found = false;
    for (uint64_t i = FIRST_DESCRIPTOR; i < FIRST_DESCRIPTOR + MAX_DESCRIPTORS; i++) {
        if ((i + 1) * SECTOR_SIZE > block_size(volume->device))
            break;
        int error = cache_read(volume->cache, i * SECTOR_SIZE, &volume->descriptor, SECTOR_SIZE);
        if (error)
            return error;
        if (memcmp(descriptor->magic, "CD001", 5) != 0 || descriptor->type == DESCRIPTOR_END)
            break;
        uint32_t size = descriptor->block_size;
        const uint8_t *record = (const uint8_t *)&descriptor->root;
        if (descriptor->type == DESCRIPTOR_PRIMARY && !found) {
            if (size != 512 && size != 1024 && size != 2048)
                return report_damage(volume);
            volume->block_size = size;
            *root = get_extent(volume, record);
            found = true;
        } else if (descriptor->type == DESCRIPTOR_SUPPLEMENTARY && is_joliet(descriptor) &&
                   found && size == volume->block_size) {
            joliet_root = get_extent(volume, record);
        }
    }
    if (!found)
        return -EMEDIUMTYPE;
    int error = check_rock_ridge(volume, root);
    if (!error && !volume->rock_ridge && joliet_root.size > 0) {
        volume->joliet = true;
        *root = joliet_root;
    }
    return error;
}

static int iso9660_mount(struct block_device *device, uint64_t id, bool read_only,
                         struct inode **root)
{
    (void)read_only; /* always */
    struct volume *volume = kmalloc(sizeof(*volume));
    struct cache *cache = cache_create(device);
    struct node *node = NULL;
    int error = -ENOMEM;
    if (volume && cache) {
        memset(volume, 0, sizeof(*volume));
        volume->device = device;
        volume->cache = cache;
        volume->id = id;
        node = allocate_node(volume, INODE_DIRECTORY, 0, 1);
    }
    if (node)
        error = read_descriptors(volume, &node->extents[0]);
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

static void iso9660_get_state(struct inode *root, uint64_t *free_space, bool *read_only)
{
    (void)root;
    *free_space = 0;
    *read_only = true;
}

const struct file_system iso9660_file_system = {
    .name = "iso9660",
    .mount = iso9660_mount,
    .get_state = iso9660_get_state,
};
