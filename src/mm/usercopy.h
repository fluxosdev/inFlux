#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct address_space;

/*
 * Access to the memory of user programs. The kernel keeps user addresses as plain integers
 * and never dereferences them: these functions check them page by page and go through the
 * direct map. A bad address therefore gives an error, never a page fault.
 *
 * The first four work on the running process.
 */
bool user_range_valid(uint64_t address, size_t size, bool writable);
bool copy_from_user(void *target, uint64_t source, size_t size);
bool copy_to_user(uint64_t target, const void *source, size_t size);

/* Copy a string of less than `size` characters. Returns its length, -EFAULT, or
 * -ENAMETOOLONG. */
int64_t copy_string_from_user(char *target, uint64_t source, size_t size);

/* Fill in the memory of a process that is being created, even where it is read-only to the
 * process. Returns false if part of the range is not mapped. */
bool address_space_write(struct address_space *space, uint64_t target, const void *source,
                         size_t size);
