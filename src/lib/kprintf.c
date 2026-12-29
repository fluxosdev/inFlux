#include "lib/kprintf.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "drivers/serial.h"
#include "drivers/terminal.h"
#include "lib/format.h"
#include "proc/spinlock.h"

static struct spinlock lock; /* keeps the output of one call together */
static bool in_panic;

static void write_out(const char *text, size_t length)
{
    for (size_t i = 0; i < length; i++)
        serial_putc(text[i]);
    terminal_write(text, length);
}

struct text_buffer {
    size_t length;
    char text[128];
};

static void put(char c, void *context)
{
    struct text_buffer *buffer = context;
    if (buffer->length == sizeof(buffer->text)) {
        write_out(buffer->text, buffer->length);
        buffer->length = 0;
    }
    buffer->text[buffer->length++] = c;
}

static void print(const char *format, va_list args)
{
    struct text_buffer buffer;
    buffer.length = 0;
    format_text(put, &buffer, format, args);
    write_out(buffer.text, buffer.length);
}

void kvprintf(const char *format, va_list args)
{
    if (in_panic) {
        print(format, args);
        return;
    }
    uint64_t flags = spin_lock(&lock);
    print(format, args);
    spin_unlock(&lock, flags);
}

void kprintf_enter_panic(void)
{
    in_panic = true;
    terminal_enter_panic();
}

void kprintf(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    kvprintf(format, args);
    va_end(args);
}

void kwrite(const char *text, size_t length)
{
    uint64_t flags = spin_lock(&lock);
    write_out(text, length);
    spin_unlock(&lock, flags);
}
