#include "lib/kprintf.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "drivers/screen.h"
#include "drivers/serial.h"
#include "lib/format.h"
#include "proc/spinlock.h"

static struct spinlock lock; /* keeps the output of one call together */
static bool in_panic;

/* The latest messages, for those who could not see them on the screen. */
#define MESSAGES_SIZE 32768

static char messages[MESSAGES_SIZE]; /* each character is at its position modulo the size */
static uint64_t messages_end;        /* the position after the last one */

static void write_out(const char *text, size_t length)
{
    for (size_t i = 0; i < length; i++)
        serial_putc(text[i]);
    screen_write(text, length);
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
    messages[messages_end++ % MESSAGES_SIZE] = c;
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
    screen_enter_panic();
}

void kprintf(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    kvprintf(format, args);
    va_end(args);
}

size_t kprintf_read(uint64_t *position, char *buffer, size_t size)
{
    uint64_t flags = spin_lock(&lock);
    if (*position > messages_end)
        *position = messages_end;
    if (messages_end - *position > MESSAGES_SIZE)
        *position = messages_end - MESSAGES_SIZE;
    size_t count = 0;
    while (count < size && *position < messages_end)
        buffer[count++] = messages[(*position)++ % MESSAGES_SIZE];
    spin_unlock(&lock, flags);
    return count;
}

void kwrite(const char *text, size_t length)
{
    uint64_t flags = spin_lock(&lock);
    write_out(text, length);
    spin_unlock(&lock, flags);
}
