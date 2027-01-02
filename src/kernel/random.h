#pragma once

#include <stddef.h>
#include <stdint.h>

/* Numbers that nobody can guess. They can be used from any thread, but not in interrupt handlers,
 * except for random_add_time(). */
void random_init(void);

/* Fill a buffer with random bytes, which are also good enough for secret keys. */
void random_bytes(void *buffer, size_t size);

/* An interrupt has just happened, which nobody knows the exact time of. Interrupts must be
 * disabled. */
void random_add_time(void);

/* A single number, for what only has to be hard to guess for others on the network. */
uint32_t random_number(void);

/* A number that depends on some data, always the same for the same data until the next start. */
uint64_t random_hash(const void *data, size_t size);
