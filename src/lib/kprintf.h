#pragma once

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

/* Output to the serial port and the screen; see format.h for what is supported. The output of
 * one call is never interleaved with another's. */
void kprintf(const char *format, ...) __attribute__((format(printf, 1, 2)));
void kvprintf(const char *format, va_list args) __attribute__((format(printf, 1, 0)));

/* Get what kprintf() has printed since the start, from a position on that this moves on. The oldest
 * text is at 0, or later if it has been overwritten since. Returns the number of characters. */
size_t kprintf_read(uint64_t *position, char *buffer, size_t size);

/* Print text as it is. Interrupts are disabled meanwhile, so keep it short. */
void kwrite(const char *text, size_t length);

/* From now on, print without locking (the code that panicked may hold the lock) and draw on
 * the screen at once. */
void kprintf_enter_panic(void);
