#include "lib/unicode.h"

#include "abi/errno.h"

#define FIRST_SURROGATE     0xD800 /* two of these units together stand for one character */
#define FIRST_LOW_SURROGATE 0xDC00
#define LAST_SURROGATE      0xDFFF
#define FIRST_SUPPLEMENTARY 0x10000 /* the characters that need them */
#define LAST_CHARACTER      0x10FFFF

uint32_t utf8_next(const char **text)
{
    static const uint32_t smallest[4] = { 0, 0x80, 0x800, FIRST_SUPPLEMENTARY };
    const uint8_t *bytes = (const uint8_t *)*text;
    unsigned further;
    uint32_t character;
    if (bytes[0] < 0x80) {
        further = 0;
        character = bytes[0];
    } else if ((bytes[0] & 0xE0) == 0xC0) {
        further = 1;
        character = bytes[0] & 0x1F;
    } else if ((bytes[0] & 0xF0) == 0xE0) {
        further = 2;
        character = bytes[0] & 0x0F;
    } else if ((bytes[0] & 0xF8) == 0xF0) {
        further = 3;
        character = bytes[0] & 0x07;
    } else {
        *text += 1;
        return REPLACEMENT_CHARACTER;
    }
    for (unsigned i = 1; i <= further; i++) {
        if ((bytes[i] & 0xC0) != 0x80) { /* also the case at the end of the string */
            *text += i;
            return REPLACEMENT_CHARACTER;
        }
        character = character << 6 | (bytes[i] & 0x3F);
    }
    *text += further + 1;
    if (character < smallest[further] || character > LAST_CHARACTER ||
        (character >= FIRST_SURROGATE && character <= LAST_SURROGATE))
        return REPLACEMENT_CHARACTER;
    return character;
}

static size_t encode(uint32_t character, char bytes[4])
{
    if (character < 0x80) {
        bytes[0] = (char)character;
        return 1;
    }
    size_t length = character < 0x800 ? 2 : character < FIRST_SUPPLEMENTARY ? 3 : 4;
    for (size_t i = length - 1; i > 0; i--) {
        bytes[i] = (char)(0x80 | (character & 0x3F));
        character >>= 6;
    }
    bytes[0] = (char)(0xF00 >> length | character);
    return length;
}

int utf8_to_utf16(const char *text, uint16_t *units, size_t size)
{
    size_t count = 0;
    while (*text) {
        const char *start = text;
        uint32_t character = utf8_next(&text);
        /* This character can also really be in the text, as three bytes. */
        if (character == REPLACEMENT_CHARACTER && (text - start != 3 || start[0] != '\xEF'))
            return -EINVAL;
        size_t needed = character < FIRST_SUPPLEMENTARY ? 1 : 2;
        if (needed > size - count)
            return -ENAMETOOLONG;
        if (needed == 1) {
            units[count++] = (uint16_t)character;
        } else {
            character -= FIRST_SUPPLEMENTARY;
            units[count++] = (uint16_t)(FIRST_SURROGATE | character >> 10);
            units[count++] = (uint16_t)(FIRST_LOW_SURROGATE | (character & 0x3FF));
        }
    }
    return (int)count;
}

bool utf16_to_utf8(const uint16_t *units, size_t count, char *text, size_t size)
{
    size_t length = 0;
    for (size_t i = 0; i < count; i++) {
        uint32_t character = units[i];
        if (character >= FIRST_SURROGATE && character <= LAST_SURROGATE) {
            bool paired = character < FIRST_LOW_SURROGATE && i + 1 < count &&
                          units[i + 1] >= FIRST_LOW_SURROGATE && units[i + 1] <= LAST_SURROGATE;
            if (paired)
                character = FIRST_SUPPLEMENTARY + ((character & 0x3FF) << 10) +
                            (units[++i] & 0x3FF);
            else
                character = REPLACEMENT_CHARACTER;
        }
        char bytes[4];
        size_t needed = encode(character, bytes);
        if (needed >= size - length) /* leaves room for the terminator */
            return false;
        for (size_t j = 0; j < needed; j++)
            text[length++] = bytes[j];
    }
    text[length] = '\0';
    return true;
}

static uint32_t to_lower(uint32_t c)
{
    if ((c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7) || /* Latin */
        (c >= 0x391 && c <= 0x3A9) || (c >= 0x410 && c <= 0x42F))          /* Greek, Cyrillic */
        return c + 0x20;
    if (c >= 0x400 && c <= 0x40F)
        return c + 0x50;
    if (c == 0x178)
        return 0xFF;
    /* Here upper and lower case alternate. In between are some characters without a partner. */
    if ((c >= 0x100 && c <= 0x12F) || (c >= 0x132 && c <= 0x137) || (c >= 0x14A && c <= 0x177))
        return c | 1;
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E))
        return c + (c & 1);
    return c;
}

bool utf8_equal_ignoring_case(const char *a, const char *b)
{
    while (*a && *b) {
        if (to_lower(utf8_next(&a)) != to_lower(utf8_next(&b)))
            return false;
    }
    return *a == *b;
}
