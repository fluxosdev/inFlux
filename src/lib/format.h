#pragma once

#include <stdarg.h>

/*
 * printf-style formatting, shared by the kernel and user programs. Supports %c %s %d %i
 * %u %x %X %p %%, the flags `-`, `0` and `#`, field width and string precision (both also
 * as `*`), and the length modifiers hh h l ll z j t.
 *
 * Calls put(c, context) for every character of the result.
 */
void format_text(void (*put)(char c, void *context), void *context, const char *format,
                 va_list args) __attribute__((format(printf, 3, 0)));
