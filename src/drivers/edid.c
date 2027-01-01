#include "drivers/edid.h"

#include <stdbool.h>
#include <stddef.h>

#include "lib/string.h"

/* There are four descriptions of 18 bytes. The first one is a resolution, which is the best one,
 * and the others can be one as well, or start with zeros and have a number for what they are. */
#define DESCRIPTIONS     54
#define DESCRIPTION_SIZE 18
#define KIND             3
#define KIND_NAME        0xFC
#define TEXT             5
#define TEXT_LENGTH      (DESCRIPTION_SIZE - TEXT)
#define FLAGS            17
#define FLAG_INTERLACED  0x80

static bool is_valid(const uint8_t data[EDID_SIZE])
{
    static const uint8_t start[] = { 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };
    uint8_t sum = 0;
    for (size_t i = 0; i < EDID_SIZE; i++)
        sum += data[i];
    return sum == 0 && memcmp(data, start, sizeof(start)) == 0;
}

/* The text ends with a line feed if it is shorter, followed by blanks. */
static void read_name(const uint8_t *text, char *name)
{
    size_t length = 0;
    while (length < TEXT_LENGTH && text[length] >= ' ' && text[length] <= '~') {
        name[length] = (char)text[length];
        length++;
    }
    while (length > 0 && name[length - 1] == ' ')
        length--;
    name[length] = '\0';
}

void edid_read(const uint8_t data[EDID_SIZE], struct edid *result)
{
    _Static_assert(sizeof(result->name) == TEXT_LENGTH + 1, "size of the name of a monitor");
    memset(result, 0, sizeof(*result));
    if (!is_valid(data))
        return;
    for (size_t i = DESCRIPTIONS; i + DESCRIPTION_SIZE < EDID_SIZE; i += DESCRIPTION_SIZE) {
        const uint8_t *description = data + i;
        bool is_mode = description[0] != 0 || description[1] != 0;
        if (is_mode && i == DESCRIPTIONS && !(description[FLAGS] & FLAG_INTERLACED)) {
            result->best.width = description[2] | (description[4] & 0xF0) << 4;
            result->best.height = description[5] | (description[7] & 0xF0) << 4;
        } else if (!is_mode && description[KIND] == KIND_NAME) {
            read_name(description + TEXT, result->name);
        }
    }
    if (result->best.width == 0 || result->best.height == 0)
        result->best = (struct display_mode){ 0, 0 };
}
