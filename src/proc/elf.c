#include "proc/elf.h"

#include <stdbool.h>
#include <stddef.h>

#include "abi/errno.h"
#include "fs/vfs.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/memory.h"
#include "mm/pmm.h"
#include "mm/usercopy.h"
#include "mm/vmm.h"

struct elf_header {
    uint8_t magic[4];
    uint8_t class;
    uint8_t byte_order;
    uint8_t ident_version;
    uint8_t abi[9];
    uint16_t type;
    uint16_t machine;
    uint32_t version;
    uint64_t entry;
    uint64_t program_headers; /* file offset */
    uint64_t section_headers;
    uint32_t flags;
    uint16_t header_size;
    uint16_t program_header_size;
    uint16_t program_header_count;
    uint16_t section_header_size;
    uint16_t section_header_count;
    uint16_t section_names;
};

struct program_header {
    uint32_t type;
    uint32_t flags;
    uint64_t offset;
    uint64_t address;
    uint64_t physical_address;
    uint64_t file_size;
    uint64_t memory_size; /* what the file does not provide is zero */
    uint64_t alignment;
};

_Static_assert(sizeof(struct elf_header) == 64, "ELF header layout");
_Static_assert(sizeof(struct program_header) == 56, "ELF program header layout");

#define CLASS_64_BIT       2
#define BYTE_ORDER_LITTLE  1
#define TYPE_EXECUTABLE    2
#define MACHINE_X86_64     62
#define SEGMENT_LOAD       1
#define SEGMENT_EXECUTABLE 1
#define SEGMENT_WRITABLE   2

#define MAX_PROGRAM_HEADERS 16

static int read_exactly(struct file *file, void *buffer, size_t size, uint64_t offset)
{
    int64_t count = vfs_read_at(file, buffer, size, offset);
    if (count < 0)
        return (int)count;
    return (size_t)count == size ? 0 : -ENOEXEC;
}

static bool is_supported(const struct elf_header *header)
{
    return memcmp(header->magic, "\177ELF", 4) == 0 && header->class == CLASS_64_BIT &&
           header->byte_order == BYTE_ORDER_LITTLE && header->type == TYPE_EXECUTABLE &&
           header->machine == MACHINE_X86_64 &&
           header->program_header_size == sizeof(struct program_header) &&
           header->program_header_count <= MAX_PROGRAM_HEADERS;
}

static int load_segment(struct file *file, struct address_space *space,
                        const struct program_header *segment, uint8_t *buffer)
{
    /* In this order, none of the sums can overflow. */
    if (segment->file_size > segment->memory_size || segment->address < USER_BASE ||
        segment->address >= USER_PROGRAM_END ||
        segment->memory_size > USER_PROGRAM_END - segment->address)
        return -ENOEXEC;

    uint64_t start = align_down(segment->address, PAGE_SIZE);
    uint64_t end = align_up(segment->address + segment->memory_size, PAGE_SIZE);
    if (end - start > pmm_free_frames() * PAGE_SIZE)
        return -ENOMEM; /* saves trying */

    /* Segments that share a page would need different permissions on it. */
    for (uint64_t page = start; page < end; page += PAGE_SIZE) {
        uint64_t phys;
        if (paging_translate(space->root, page, &phys, NULL))
            return -ENOEXEC;
    }

    unsigned flags = PAGE_USER;
    if (segment->flags & SEGMENT_WRITABLE)
        flags |= PAGE_WRITE;
    if (!(segment->flags & SEGMENT_EXECUTABLE))
        flags |= PAGE_NOEXEC;
    if (!vmm_alloc(space, start, end - start, flags))
        return -ENOMEM;

    for (uint64_t done = 0; done < segment->file_size;) {
        uint64_t left = segment->file_size - done;
        size_t chunk = left < PAGE_SIZE ? left : PAGE_SIZE;
        int error = read_exactly(file, buffer, chunk, segment->offset + done);
        if (error)
            return error;
        if (!address_space_write(space, segment->address + done, buffer, chunk))
            return -ENOEXEC;
        done += chunk;
    }
    return 0;
}

int elf_load(struct file *file, struct address_space *space, uint64_t *entry, uint64_t *end)
{
    struct elf_header header;
    int error = read_exactly(file, &header, sizeof(header), 0);
    if (error)
        return error;
    if (!is_supported(&header) || header.entry >= USER_END)
        return -ENOEXEC;

    uint8_t *buffer = kmalloc(PAGE_SIZE);
    if (!buffer)
        return -ENOMEM;
    *end = USER_BASE;
    for (unsigned i = 0; i < header.program_header_count && !error; i++) {
        struct program_header segment;
        error = read_exactly(file, &segment, sizeof(segment),
                             header.program_headers + i * sizeof(segment));
        if (error || segment.type != SEGMENT_LOAD || segment.memory_size == 0)
            continue;
        error = load_segment(file, space, &segment, buffer);
        uint64_t segment_end = align_up(segment.address + segment.memory_size, PAGE_SIZE);
        if (*end < segment_end)
            *end = segment_end;
    }
    kfree(buffer);
    *entry = header.entry;
    return error;
}
