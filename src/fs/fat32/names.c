#include "fs/fat32/volume.h"
#include "lib/string.h"
#include "lib/unicode.h"

#define NAME_LENGTH      8
#define EXTENSION_LENGTH (SHORT_NAME_LENGTH - NAME_LENGTH)

/* The upper half of code page 437, which most short names use that are not plain ASCII. */
static const uint16_t code_page[128] = {
    0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7,
    0x00EA, 0x00EB, 0x00E8, 0x00EF, 0x00EE, 0x00EC, 0x00C4, 0x00C5,
    0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9,
    0x00FF, 0x00D6, 0x00DC, 0x00A2, 0x00A3, 0x00A5, 0x20A7, 0x0192,
    0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA, 0x00BA,
    0x00BF, 0x2310, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB,
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556,
    0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B, 0x2510,
    0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F,
    0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567,
    0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256B,
    0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580,
    0x03B1, 0x00DF, 0x0393, 0x03C0, 0x03A3, 0x03C3, 0x00B5, 0x03C4,
    0x03A6, 0x0398, 0x03A9, 0x03B4, 0x221E, 0x03C6, 0x03B5, 0x2229,
    0x2261, 0x00B1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00F7, 0x2248,
    0x00B0, 0x2219, 0x00B7, 0x221A, 0x207F, 0x00B2, 0x25A0, 0x00A0,
};

static bool is_one_of(uint16_t c, const char *characters)
{
    while (*characters && (uint8_t)*characters != c)
        characters++;
    return *characters;
}

bool fat_is_valid_name(const uint16_t *units, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        if (units[i] < ' ' || is_one_of(units[i], "\"*/:<>?\\|"))
            return false;
    }
    /* Windows cannot open files whose name ends like this. */
    return count > 0 && units[count - 1] != '.' && units[count - 1] != ' ';
}

/* --- Making short names ---------------------------------------------------- */

static void lower_fit(enum short_name_fit *fit, enum short_name_fit limit)
{
    if (*fit < limit)
        *fit = limit;
}

/* Convert part of a name, up to `length` characters. */
static void convert(const uint16_t *units, size_t count, uint8_t *target, size_t length,
                    enum short_name_fit *fit)
{
    size_t done = 0;
    for (size_t i = 0; i < count; i++) {
        uint16_t c = units[i];
        if (c == ' ' || c == '.') {
            lower_fit(fit, SHORT_NAME_LOSSY);
            continue;
        }
        if (done == length) {
            lower_fit(fit, SHORT_NAME_LOSSY);
            return;
        }
        if (c >= 'a' && c <= 'z') {
            c -= 'a' - 'A';
            lower_fit(fit, SHORT_NAME_FITS);
        } else if (!(c >= 'A' && c <= 'Z') && !(c >= '0' && c <= '9') &&
                   !is_one_of(c, "$%'-_@~`!(){}^#&")) {
            c = '_';
            lower_fit(fit, SHORT_NAME_LOSSY);
        }
        target[done++] = (uint8_t)c;
    }
}

enum short_name_fit fat_make_short_name(const uint16_t *units, size_t count,
                                        uint8_t name[SHORT_NAME_LENGTH])
{
    enum short_name_fit fit = SHORT_NAME_EXACT;
    memset(name, ' ', SHORT_NAME_LENGTH);
    while (count > 0 && *units == '.') {
        units++;
        count--;
        lower_fit(&fit, SHORT_NAME_LOSSY);
    }
    size_t dot = count; /* the last one */
    for (size_t i = 0; i < count; i++) {
        if (units[i] == '.')
            dot = i;
    }
    convert(units, dot, name, NAME_LENGTH, &fit);
    if (dot < count)
        convert(units + dot + 1, count - dot - 1, name + NAME_LENGTH, EXTENSION_LENGTH, &fit);
    if (name[0] == ' ') { /* there were only blanks */
        name[0] = '_';
        lower_fit(&fit, SHORT_NAME_LOSSY);
    }
    return fit;
}

void fat_add_tail(uint8_t name[SHORT_NAME_LENGTH], unsigned tail)
{
    size_t size = 2; /* of the tail */
    for (unsigned rest = tail; rest >= 10; rest /= 10)
        size++;
    size_t end = 0;
    while (end < NAME_LENGTH - size && name[end] != ' ')
        end++;
    end += size;
    memset(name + end, ' ', NAME_LENGTH - end);
    while (--size > 0) {
        name[--end] = (uint8_t)('0' + tail % 10);
        tail /= 10;
    }
    name[--end] = '~';
}

unsigned fat_find_tail(const uint8_t name[SHORT_NAME_LENGTH],
                       const uint8_t with_tail[SHORT_NAME_LENGTH])
{
    size_t start = 0;
    while (start < NAME_LENGTH && with_tail[start] != '~')
        start++;
    unsigned tail = 0;
    for (size_t i = start + 1; i < NAME_LENGTH && with_tail[i] != ' '; i++) {
        if (with_tail[i] == '~') { /* the name itself has one too */
            tail = 0;
            continue;
        }
        if (with_tail[i] < '0' || with_tail[i] > '9')
            return 0;
        tail = tail * 10 + (with_tail[i] - '0');
    }
    if (tail == 0)
        return 0;
    /* That could mean something else, so see if it gives the same result. */
    uint8_t expected[SHORT_NAME_LENGTH];
    memcpy(expected, name, sizeof(expected));
    fat_add_tail(expected, tail);
    return memcmp(expected, with_tail, sizeof(expected)) == 0 ? tail : 0;
}

uint8_t fat_checksum(const uint8_t name[SHORT_NAME_LENGTH])
{
    uint8_t sum = 0;
    for (int i = 0; i < SHORT_NAME_LENGTH; i++)
        sum = (uint8_t)((sum >> 1 | sum << 7) + name[i]);
    return sum;
}

/* --- Showing them ---------------------------------------------------------- */

/* Append part of a name to the text, without the blanks at its end. */
static size_t show(const uint8_t *name, size_t length, bool lower, uint16_t *units)
{
    while (length > 0 && name[length - 1] == ' ')
        length--;
    for (size_t i = 0; i < length; i++) {
        uint8_t c = name[i];
        if (c >= 0x80)
            units[i] = code_page[c - 0x80];
        else if (c < ' ' || c == '/')
            units[i] = '_'; /* not allowed, and would only cause trouble */
        else if (lower && c >= 'A' && c <= 'Z')
            units[i] = c + ('a' - 'A');
        else
            units[i] = c;
    }
    return length;
}

void fat_show_short_name(const struct short_slot *slot, char *text, size_t size)
{
    uint8_t name[SHORT_NAME_LENGTH];
    uint16_t units[SHORT_NAME_LENGTH + 1];
    memcpy(name, slot->name, sizeof(name));
    if (name[0] == SLOT_KANJI)
        name[0] = SLOT_DELETED;
    size_t length = show(name, NAME_LENGTH, slot->case_flags & CASE_LOWER_NAME, units);
    size_t extension = show(name + NAME_LENGTH, EXTENSION_LENGTH,
                            slot->case_flags & CASE_LOWER_EXTENSION, units + length + 1);
    if (extension > 0) {
        units[length] = '.';
        length += 1 + extension;
    }
    utf16_to_utf8(units, length, text, size); /* always fits */
}
