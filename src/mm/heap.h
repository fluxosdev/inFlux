#pragma once

#include <stddef.h>

/* Allocate `size` bytes aligned to 16, with undefined contents. Returns NULL if
 * memory is exhausted. */
void *kmalloc(size_t size);

/* Release memory from kmalloc(). NULL is ignored; anything else that is not a live
 * allocation panics. */
void kfree(void *pointer);

/* Verify the heap's internal consistency, panicking if it is damaged. Returns the
 * number of bytes currently allocated. */
size_t heap_check(void);

/* How much memory the heap takes up, whether it is allocated or not. This never shrinks. */
size_t heap_size(void);
