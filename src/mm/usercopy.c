#include "mm/usercopy.h"

#include "abi/errno.h"
#include "lib/string.h"
#include "mm/memory.h"
#include "mm/vmm.h"
#include "proc/thread.h"

/* Returns the kernel's view of a user address, or NULL if the process may not access it in
 * the given way. */
static uint8_t *user_page(const struct address_space *space, uint64_t address, unsigned access)
{
    uint64_t phys;
    unsigned flags;
    if (address >= USER_END || !paging_translate(space->root, address, &phys, &flags))
        return NULL;
    if ((flags & access) != access)
        return NULL;
    return phys_to_virt(phys);
}

static size_t bytes_in_page(uint64_t address, size_t size)
{
    size_t left = PAGE_SIZE - address % PAGE_SIZE;
    return size < left ? size : left;
}

static bool range_valid(const struct address_space *space, uint64_t address, size_t size,
                        unsigned access)
{
    while (size > 0) {
        if (!user_page(space, address, access))
            return false;
        size_t chunk = bytes_in_page(address, size);
        address += chunk;
        size -= chunk;
    }
    return true;
}

bool user_range_valid(uint64_t address, size_t size, bool writable)
{
    return range_valid(thread_current()->space, address, size,
                       writable ? PAGE_USER | PAGE_WRITE : PAGE_USER);
}

bool copy_from_user(void *target, uint64_t source, size_t size)
{
    const struct address_space *space = thread_current()->space;
    uint8_t *bytes = target;
    while (size > 0) {
        const uint8_t *page = user_page(space, source, PAGE_USER);
        if (!page)
            return false;
        size_t chunk = bytes_in_page(source, size);
        memcpy(bytes, page, chunk);
        bytes += chunk;
        source += chunk;
        size -= chunk;
    }
    return true;
}

static bool write_range(const struct address_space *space, uint64_t target, const void *source,
                        size_t size, unsigned access)
{
    const uint8_t *bytes = source;
    while (size > 0) {
        uint8_t *page = user_page(space, target, access);
        if (!page)
            return false;
        size_t chunk = bytes_in_page(target, size);
        memcpy(page, bytes, chunk);
        bytes += chunk;
        target += chunk;
        size -= chunk;
    }
    return true;
}

bool copy_to_user(uint64_t target, const void *source, size_t size)
{
    return write_range(thread_current()->space, target, source, size, PAGE_USER | PAGE_WRITE);
}

bool address_space_write(struct address_space *space, uint64_t target, const void *source,
                         size_t size)
{
    return write_range(space, target, source, size, PAGE_USER);
}

int64_t copy_string_from_user(char *target, uint64_t source, size_t size)
{
    const struct address_space *space = thread_current()->space;
    size_t length = 0;
    while (length < size) {
        const uint8_t *page = user_page(space, source + length, PAGE_USER);
        if (!page)
            return -EFAULT;
        size_t chunk = bytes_in_page(source + length, size - length);
        for (size_t i = 0; i < chunk; i++) {
            target[length] = (char)page[i];
            if (page[i] == '\0')
                return (int64_t)length;
            length++;
        }
    }
    return -ENAMETOOLONG;
}
