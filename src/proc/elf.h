#pragma once

#include <stdint.h>

struct address_space;
struct file;

/* Load a statically linked 64-bit ELF program into an empty address space. Returns 0, the entry
 * point and the first page above the program, or a negated error number. Nothing in the file is
 * trusted. */
int elf_load(struct file *file, struct address_space *space, uint64_t *entry, uint64_t *end);
