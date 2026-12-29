#include "fs/initramfs.h"

#include <stdbool.h>
#include <stdint.h>

#include "fs/vfs.h"
#include "abi/errno.h"
#include "kernel/panic.h"
#include "lib/kprintf.h"
#include "lib/string.h"

#define BLOCK_SIZE 512

/* Each member is one header block followed by its contents, padded to whole blocks.
 * Numbers are octal text. Text fields are only terminated if they are not full. */
struct tar_header {
    char name[100];
    char mode[8];
    char uid[8];
    char gid[8];
    char size[12];
    char mtime[12];
    char checksum[8];
    char type;
    char link_name[100];
    char magic[6];
    char version[2];
    char user_name[32];
    char group_name[32];
    char device_major[8];
    char device_minor[8];
    char prefix[155]; /* goes in front of the name, if not empty */
    char padding[12];
};

_Static_assert(sizeof(struct tar_header) == BLOCK_SIZE, "tar header layout");

#define TYPE_FILE      '0'
#define TYPE_FILE_OLD  '\0'
#define TYPE_DIRECTORY '5'

/* Every checksum byte counts as a space while summing up. */
static bool checksum_matches(const struct tar_header *header, uint64_t expected)
{
    const uint8_t *bytes = (const uint8_t *)header;
    const size_t start = __builtin_offsetof(struct tar_header, checksum);
    uint64_t sum = 0;
    for (size_t i = 0; i < BLOCK_SIZE; i++)
        sum += i >= start && i < start + sizeof(header->checksum) ? ' ' : bytes[i];
    return sum == expected;
}

static bool parse_octal(const char *field, size_t length, uint64_t *value)
{
    size_t i = 0;
    while (i < length && field[i] == ' ')
        i++;
    size_t first_digit = i;
    *value = 0;
    for (; i < length && field[i] >= '0' && field[i] <= '7'; i++)
        *value = *value * 8 + (uint64_t)(field[i] - '0');
    return i > first_digit && (i == length || field[i] == ' ' || field[i] == '\0');
}

static char *append_field(char *target, const char *field, size_t length)
{
    for (size_t i = 0; i < length && field[i]; i++)
        *target++ = field[i];
    return target;
}

static void unpack_file(const char *path, const uint8_t *contents, uint64_t size)
{
    struct file *file;
    int error = vfs_open(path, O_WRONLY | O_CREAT | O_TRUNC, &file);
    if (error)
        panic("initramfs: cannot create %s (error %d)", path, -error);
    int64_t written = vfs_write(file, contents, size);
    if (written != (int64_t)size)
        panic("initramfs: cannot write %s (%ld of %lu bytes)", path, written, size);
    vfs_close(file);
}

void initramfs_unpack(const void *archive, size_t size)
{
    const uint8_t *bytes = archive;
    size_t offset = 0;
    int files = 0;

    while (size - offset >= BLOCK_SIZE) {
        const struct tar_header *header = (const struct tar_header *)(bytes + offset);
        if (header->name[0] == '\0') /* zero blocks mark the end */
            break;

        uint64_t checksum, contents_size;
        if (memcmp(header->magic, "ustar", 5) != 0 ||
            !parse_octal(header->checksum, sizeof(header->checksum), &checksum) ||
            !checksum_matches(header, checksum) ||
            !parse_octal(header->size, sizeof(header->size), &contents_size))
            panic("initramfs: damaged header at offset %lu", offset);
        offset += BLOCK_SIZE;
        if (contents_size > size - offset)
            panic("initramfs: truncated at offset %lu", offset);

        /* '/' + prefix + '/' + name + terminator. Extra slashes do no harm. */
        char path[1 + sizeof(header->prefix) + 1 + sizeof(header->name) + 1];
        char *end = path;
        *end++ = '/';
        end = append_field(end, header->prefix, sizeof(header->prefix));
        *end++ = '/';
        end = append_field(end, header->name, sizeof(header->name));
        *end = '\0';

        if (header->type == TYPE_DIRECTORY) {
            int error = vfs_mkdir(path);
            if (error && error != -EEXIST)
                panic("initramfs: cannot create %s (error %d)", path, -error);
        } else if (header->type == TYPE_FILE || header->type == TYPE_FILE_OLD) {
            unpack_file(path, bytes + offset, contents_size);
            files++;
        } else {
            kprintf("initramfs: skipping %s, which is no file or directory\n", path);
        }

        uint64_t padded_size = (contents_size + BLOCK_SIZE - 1) / BLOCK_SIZE * BLOCK_SIZE;
        if (padded_size > size - offset)
            break;
        offset += padded_size;
    }
    kprintf("initramfs: unpacked %d files\n", files);
}
