#include "lib/format.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lib/string.h"

struct output {
    void (*put)(char c, void *context);
    void *context;
};

struct spec {
    bool left;      /* '-' */
    bool zero;      /* '0' */
    bool alternate; /* '#' */
    int width;
    int precision; /* -1 when absent */
};

enum length { LEN_INT, LEN_CHAR, LEN_SHORT, LEN_LONG };

static void put_char(const struct output *output, char c)
{
    output->put(c, output->context);
}

static void put_repeated(const struct output *output, char c, int count)
{
    while (count-- > 0)
        put_char(output, c);
}

static void put_string(const struct output *output, const struct spec *spec, const char *s)
{
    if (!s)
        s = "(null)";

    /* With a precision the string need not be terminated, so do not overrun it. */
    int length = 0;
    while ((spec->precision < 0 || length < spec->precision) && s[length])
        length++;

    if (!spec->left)
        put_repeated(output, ' ', spec->width - length);
    for (int i = 0; i < length; i++)
        put_char(output, s[i]);
    if (spec->left)
        put_repeated(output, ' ', spec->width - length);
}

static void put_number(const struct output *output, const struct spec *spec, uint64_t value,
                       unsigned base, bool uppercase, const char *prefix)
{
    const char *digits = uppercase ? "0123456789ABCDEF" : "0123456789abcdef";
    char buffer[20]; /* UINT64_MAX has 20 decimal digits */
    int count = 0;
    do {
        buffer[count++] = digits[value % base];
        value /= base;
    } while (value);

    int padding = spec->width - count - (int)strlen(prefix);
    bool zero = spec->zero && !spec->left;

    if (!spec->left && !zero)
        put_repeated(output, ' ', padding);
    while (*prefix)
        put_char(output, *prefix++);
    if (zero)
        put_repeated(output, '0', padding);
    while (count)
        put_char(output, buffer[--count]);
    if (spec->left)
        put_repeated(output, ' ', padding);
}

static int parse_number(const char **format)
{
    int value = 0;
    while (**format >= '0' && **format <= '9')
        value = value * 10 + (*(*format)++ - '0');
    return value;
}

static enum length parse_length(const char **format)
{
    switch (**format) {
    case 'h':
        (*format)++;
        if (**format != 'h')
            return LEN_SHORT;
        (*format)++;
        return LEN_CHAR;
    case 'l':
        (*format)++;
        if (**format == 'l')
            (*format)++;
        return LEN_LONG;
    case 'z':
    case 'j':
    case 't':
        (*format)++;
        return LEN_LONG; /* all 64-bit on x86-64 */
    default:
        return LEN_INT;
    }
}

void format_text(void (*put)(char c, void *context), void *context, const char *format,
                 va_list args)
{
    const struct output output = { put, context };

    while (*format) {
        if (*format != '%') {
            put_char(&output, *format++);
            continue;
        }

        const char *start = format++;
        struct spec spec = { .precision = -1 };

        for (;; format++) {
            if (*format == '-')
                spec.left = true;
            else if (*format == '0')
                spec.zero = true;
            else if (*format == '#')
                spec.alternate = true;
            else
                break;
        }

        if (*format == '*') {
            format++;
            spec.width = va_arg(args, int);
            if (spec.width < 0) {
                spec.left = true;
                spec.width = -spec.width;
            }
        } else {
            spec.width = parse_number(&format);
        }

        if (*format == '.') {
            format++;
            if (*format == '*') {
                format++;
                spec.precision = va_arg(args, int);
            } else {
                spec.precision = parse_number(&format);
            }
        }

        enum length length = parse_length(&format);

        char conversion = *format;
        if (conversion)
            format++;

        switch (conversion) {
        case '%':
            put_char(&output, '%');
            break;
        case 'c': {
            char text[2] = { (char)va_arg(args, int), '\0' };
            spec.precision = 1;
            put_string(&output, &spec, text);
            break;
        }
        case 's':
            put_string(&output, &spec, va_arg(args, const char *));
            break;
        case 'd':
        case 'i': {
            int64_t value = length == LEN_LONG ? va_arg(args, int64_t) : va_arg(args, int);
            if (length == LEN_SHORT)
                value = (short)value;
            else if (length == LEN_CHAR)
                value = (signed char)value;
            /* Negate as unsigned: -INT64_MIN does not fit in int64_t. */
            uint64_t magnitude = value < 0 ? -(uint64_t)value : (uint64_t)value;
            put_number(&output, &spec, magnitude, 10, false, value < 0 ? "-" : "");
            break;
        }
        case 'u':
        case 'x':
        case 'X': {
            uint64_t value = length == LEN_LONG ? va_arg(args, uint64_t)
                                                : va_arg(args, unsigned int);
            if (length == LEN_SHORT)
                value = (unsigned short)value;
            else if (length == LEN_CHAR)
                value = (unsigned char)value;
            if (conversion == 'u')
                put_number(&output, &spec, value, 10, false, "");
            else
                put_number(&output, &spec, value, 16, conversion == 'X',
                           spec.alternate && value ? "0x" : "");
            break;
        }
        case 'p':
            spec.zero = true;
            spec.width = 18;
            put_number(&output, &spec, (uint64_t)va_arg(args, void *), 16, false, "0x");
            break;
        default:
            /* Unsupported: echo the directive so the mistake is visible. */
            while (start < format)
                put_char(&output, *start++);
            break;
        }
    }
}
