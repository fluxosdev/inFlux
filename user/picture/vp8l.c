#include "webp.h"

/* The pictures without loss in WebP files: https://www.rfc-editor.org/rfc/rfc9649, section 3. */

#define MAX_CODE_BITS 15
#define FAST_BITS     7
#define FAST_SIZE     (1 << FAST_BITS)

#define LENGTH_CODES   24 /* after the 256 for a colour */
#define DISTANCE_CODES 40
#define MAX_CACHE_BITS 11
#define MAX_SYMBOLS    (256 + LENGTH_CODES + (1 << MAX_CACHE_BITS))

/* Codes of different lengths for some numbers, called symbols. */
struct codes {
    uint16_t counts[MAX_CODE_BITS + 1]; /* of each length */
    size_t symbols;                     /* where they are, in the order of their codes */
    int only;                           /* if there is just one, which takes no bits, or -1 */
    uint16_t fast[FAST_SIZE]; /* for the next bits: the symbol * 16 + the length, or 0 */
};

/* One of them for each thing that there is to read. */
enum { CODES_GREEN, CODES_RED, CODES_BLUE, CODES_ALPHA, CODES_DISTANCE, CODES_COUNT };

enum transform_type { PREDICT, MIX_COLOURS, ADD_GREEN, LOOK_UP };

/* What has been done to the pixels, and so has to be undone. */
struct transform {
    enum transform_type type;
    int width;       /* of the picture at that time */
    int bits;        /* of the size of its squares, or for LOOK_UP, of how many pixels are in one */
    uint32_t *data;  /* a pixel for each square, or the colours */
};

struct reader {
    const uint8_t *at, *end;
    uint64_t bits;
    int bit_count;
    int missing; /* so many bits are not there */

    struct transform transforms[4];
    int transform_count;

    uint16_t *symbols; /* for all codes */
    size_t symbol_count, symbol_room;
};

/* --- Bits -------------------------------------------------------------------- */

static void fill_bits(struct reader *reader)
{
    while (reader->bit_count <= 56) {
        if (reader->at < reader->end)
            reader->bits |= (uint64_t)*reader->at++ << reader->bit_count;
        else
            reader->missing += 8;
        reader->bit_count += 8;
    }
}

static void skip_bits(struct reader *reader, int count)
{
    reader->bits >>= count;
    reader->bit_count -= count;
}

static bool is_over(const struct reader *reader)
{
    return reader->missing > reader->bit_count;
}

/* Up to 25 of them, the lowest one first. */
static int read_bits(struct reader *reader, int count)
{
    if (reader->bit_count < count)
        fill_bits(reader);
    int result = (int)(reader->bits & ((1u << count) - 1));
    skip_bits(reader, count);
    return result;
}

/* --- Codes ------------------------------------------------------------------- */

/* Make the codes from their lengths. Returns false if that is not possible. */
static bool make_codes(struct reader *reader, struct codes *codes, const uint8_t *lengths,
                       int count)
{
    memset(codes, 0, sizeof(*codes));
    int used = 0, last = 0;
    for (int i = 0; i < count; i++) {
        codes->counts[lengths[i]]++;
        if (lengths[i]) {
            used++;
            last = i;
        }
    }
    codes->counts[0] = 0;
    codes->only = used == 1 ? last : -1;
    if (used <= 1)
        return used == 1;
    if (reader->symbol_count + (size_t)used > reader->symbol_room) {
        size_t room = 2 * reader->symbol_room + MAX_SYMBOLS;
        uint16_t *larger = memory_get(room * sizeof(uint16_t), true);
        if (!larger)
            return false;
        if (reader->symbols)
            memcpy(larger, reader->symbols, reader->symbol_count * sizeof(uint16_t));
        free(reader->symbols);
        reader->symbols = larger;
        reader->symbol_room = room;
    }
    codes->symbols = reader->symbol_count;
    reader->symbol_count += (size_t)used;
    uint16_t *symbols = reader->symbols + codes->symbols;

    int starts[MAX_CODE_BITS + 2] = { 0 }, code = 0;
    for (int length = 1; length <= MAX_CODE_BITS; length++)
        starts[length + 1] = starts[length] + codes->counts[length];
    for (int i = 0; i < count; i++) {
        if (lengths[i])
            symbols[starts[lengths[i]]++] = (uint16_t)i;
    }
    for (int length = 1, index = 0; length <= MAX_CODE_BITS; length++) {
        code *= 2;
        for (int i = 0; i < codes->counts[length]; i++, code++, index++) {
            if (length > FAST_BITS)
                continue;
            int reversed = 0; /* the first bit is the highest one */
            for (int bit = 0; bit < length; bit++)
                reversed |= (code >> bit & 1) << (length - 1 - bit);
            for (int j = reversed; j < FAST_SIZE; j += 1 << length)
                codes->fast[j] = (uint16_t)(symbols[index] << 4 | length);
        }
        if (code > 1 << length)
            return false;
    }
    return code == 1 << MAX_CODE_BITS; /* all of them have to be used */
}

static int read_symbol(struct reader *reader, const struct codes *codes)
{
    if (codes->only >= 0)
        return codes->only;
    if (reader->bit_count < MAX_CODE_BITS)
        fill_bits(reader);
    int fast = codes->fast[reader->bits & (FAST_SIZE - 1)];
    if (fast) {
        skip_bits(reader, fast & 15);
        return fast >> 4;
    }
    int code = 0, first = 0, index = 0;
    for (int length = 1; length <= MAX_CODE_BITS; length++) {
        code = code << 1 | (int)(reader->bits >> (length - 1) & 1);
        int count = codes->counts[length];
        if (code - first < count) {
            skip_bits(reader, length);
            return reader->symbols[codes->symbols + (size_t)(index + code - first)];
        }
        index += count;
        first = (first + count) << 1;
    }
    return 0; /* this cannot happen, as all codes are used */
}

/* The lengths are compressed themselves. */
static bool read_lengths(struct reader *reader, uint8_t *lengths, int count)
{
    static const uint8_t order[19] = { 17, 18, 0, 1, 2, 3, 4, 5, 16, 6, 7, 8, 9, 10, 11, 12, 13,
                                       14, 15 };
    uint8_t own[19] = { 0 };
    struct codes codes;
    int own_count = 4 + read_bits(reader, 4);
    for (int i = 0; i < own_count; i++)
        own[order[i]] = (uint8_t)read_bits(reader, 3);
    int most = count;
    if (read_bits(reader, 1)) {
        int bits = 2 + 2 * read_bits(reader, 3);
        most = 2 + read_bits(reader, bits);
        if (most > count)
            return false;
    }
    size_t before = reader->symbol_count;
    if (!make_codes(reader, &codes, own, 19))
        return false;
    uint8_t previous = 8;
    for (int i = 0; i < count && most > 0; most--) {
        int symbol = read_symbol(reader, &codes);
        if (symbol < 16) {
            lengths[i++] = (uint8_t)symbol;
            previous = symbol ? (uint8_t)symbol : previous;
            continue;
        }
        int times = symbol == 16 ? 3 + read_bits(reader, 2)
                  : symbol == 17 ? 3 + read_bits(reader, 3) : 11 + read_bits(reader, 7);
        if (times > count - i)
            return false;
        memset(lengths + i, symbol == 16 ? previous : 0, (size_t)times);
        i += times;
    }
    reader->symbol_count = before;
    return !is_over(reader);
}

static bool read_codes(struct reader *reader, struct codes *codes, int count)
{
    static uint8_t lengths[MAX_SYMBOLS];
    memset(lengths, 0, sizeof(lengths));
    if (read_bits(reader, 1)) { /* only one or two of them */
        bool has_two = read_bits(reader, 1);
        int first = read_bits(reader, read_bits(reader, 1) ? 8 : 1);
        int second = has_two ? read_bits(reader, 8) : first;
        if (first >= count || second >= count)
            return false;
        lengths[first] = lengths[second] = 1;
    } else if (!read_lengths(reader, lengths, count)) {
        return false;
    }
    return make_codes(reader, codes, lengths, count);
}

/* --- Pixels -------------------------------------------------------------------- */

static int parts_of(int size, int bits)
{
    return (size + (1 << bits) - 1) >> bits;
}

/* Small codes of distances are for pixels that are close, also in the rows above: four bits for how
 * far up, and four for 8 - how far to the left. */
static const uint8_t close_pixels[120] = {
    0x18, 0x07, 0x17, 0x19, 0x28, 0x06, 0x27, 0x29, 0x16, 0x1A, 0x26, 0x2A, 0x38, 0x05, 0x37,
    0x39, 0x15, 0x1B, 0x36, 0x3A, 0x25, 0x2B, 0x48, 0x04, 0x47, 0x49, 0x14, 0x1C, 0x35, 0x3B,
    0x46, 0x4A, 0x24, 0x2C, 0x58, 0x45, 0x4B, 0x34, 0x3C, 0x03, 0x57, 0x59, 0x13, 0x1D, 0x56,
    0x5A, 0x23, 0x2D, 0x44, 0x4C, 0x55, 0x5B, 0x33, 0x3D, 0x68, 0x02, 0x67, 0x69, 0x12, 0x1E,
    0x66, 0x6A, 0x22, 0x2E, 0x54, 0x5C, 0x43, 0x4D, 0x65, 0x6B, 0x32, 0x3E, 0x78, 0x01, 0x77,
    0x79, 0x53, 0x5D, 0x11, 0x1F, 0x64, 0x6C, 0x42, 0x4E, 0x76, 0x7A, 0x21, 0x2F, 0x75, 0x7B,
    0x31, 0x3F, 0x63, 0x6D, 0x52, 0x5E, 0x00, 0x74, 0x7C, 0x41, 0x4F, 0x10, 0x20, 0x62, 0x6E,
    0x30, 0x73, 0x7D, 0x51, 0x5F, 0x40, 0x72, 0x7E, 0x61, 0x6F, 0x50, 0x71, 0x7F, 0x60, 0x70,
};

static int64_t read_distance(struct reader *reader, int symbol, int width)
{
    int code = symbol + 1;
    if (symbol >= 4) {
        int extra = (symbol - 2) >> 1;
        code = ((2 + (symbol & 1)) << extra) + read_bits(reader, extra) + 1;
    }
    if (code > 120)
        return code - 120;
    int close = close_pixels[code - 1];
    int64_t distance = (int64_t)(close >> 4) * width + 8 - (close & 15);
    return distance < 1 ? 1 : distance;
}

static int read_length(struct reader *reader, int symbol)
{
    if (symbol < 4)
        return symbol + 1;
    int extra = (symbol - 2) >> 1;
    return ((2 + (symbol & 1)) << extra) + read_bits(reader, extra) + 1;
}

static bool read_image(struct reader *reader, int width, int height, bool is_main,
                       uint32_t *pixels, size_t *read);

/* Read the pixels that say which codes are used where. Returns false if they are not valid. */
static bool read_choice(struct reader *reader, int width, int height, int *bits,
                        uint32_t **choice, size_t *groups)
{
    *bits = 2 + read_bits(reader, 3);
    int across = parts_of(width, *bits), down = parts_of(height, *bits);
    size_t count = (size_t)across * (size_t)down, read;
    *choice = memory_get(count * sizeof(uint32_t), true);
    if (!*choice || !read_image(reader, across, down, false, *choice, &read) || read < count)
        return false;
    for (size_t i = 0; i < count; i++) {
        uint32_t group = (*choice)[i] >> 8 & 0xFFFF;
        (*choice)[i] = group;
        if (group >= *groups)
            *groups = group + 1;
    }
    return true;
}

/* The pixels, now that there are all codes. Returns how many of them there are. */
static size_t read_pixels(struct reader *reader, int width, int height, uint32_t *pixels,
                          const struct codes *groups, const uint32_t *choice, int choice_bits,
                          int cache_bits)
{
    static uint32_t cache[1 << MAX_CACHE_BITS];
    memset(cache, 0, sizeof(cache));
    size_t count = (size_t)width * (size_t)height, at = 0, cached = 0;
    int x = 0, y = 0, across = parts_of(width, choice_bits);
    const struct codes *codes = groups;
    while (at < count) {
        if (choice)
            codes = groups + CODES_COUNT * choice[(y >> choice_bits) * across +
                                                  (x >> choice_bits)];
        int symbol = read_symbol(reader, &codes[CODES_GREEN]), length = 1;
        if (symbol < 256) {
            uint32_t red = (uint32_t)read_symbol(reader, &codes[CODES_RED]);
            uint32_t blue = (uint32_t)read_symbol(reader, &codes[CODES_BLUE]);
            uint32_t alpha = (uint32_t)read_symbol(reader, &codes[CODES_ALPHA]);
            pixels[at] = alpha << 24 | red << 16 | (uint32_t)symbol << 8 | blue;
        } else if (symbol < 256 + LENGTH_CODES) { /* some that have been there before */
            length = read_length(reader, symbol - 256);
            int64_t distance = read_distance(reader,
                                             read_symbol(reader, &codes[CODES_DISTANCE]), width);
            if (distance > (int64_t)at || (size_t)length > count - at)
                return at;
            for (int i = 0; i < length; i++)
                pixels[at + (size_t)i] = pixels[(int64_t)at + i - distance];
        } else {
            for (; cached < at; cached++)
                cache[pixels[cached] * 0x1E35A7BD >> (32 - cache_bits)] = pixels[cached];
            pixels[at] = cache[symbol - 256 - LENGTH_CODES];
        }
        if (is_over(reader))
            return at;
        at += (size_t)length;
        x += length;
        while (x >= width) {
            x -= width;
            y++;
        }
        for (; cached < at && cache_bits > 0; cached++)
            cache[pixels[cached] * 0x1E35A7BD >> (32 - cache_bits)] = pixels[cached];
    }
    return at;
}

/* Read a picture, or something else that is stored as one. Returns false if it is not valid. */
static bool read_image(struct reader *reader, int width, int height, bool is_main,
                       uint32_t *pixels, size_t *read)
{
    uint32_t *choice = NULL;
    size_t count = 1, symbols = reader->symbol_count;
    int choice_bits = 0, cache_bits = 0;
    if (read_bits(reader, 1)) {
        cache_bits = read_bits(reader, 4);
        if (cache_bits < 1 || cache_bits > MAX_CACHE_BITS)
            return false;
    }
    bool is_valid = !is_main || !read_bits(reader, 1) ||
                    read_choice(reader, width, height, &choice_bits, &choice, &count);
    struct codes *groups = is_valid ? memory_get(count * CODES_COUNT * sizeof(*groups), true)
                                    : NULL;
    is_valid = groups;
    for (size_t i = 0; i < count * CODES_COUNT && is_valid; i++) {
        int type = (int)(i % CODES_COUNT);
        int size = type == CODES_DISTANCE ? DISTANCE_CODES : 256;
        if (type == CODES_GREEN)
            size += LENGTH_CODES + (cache_bits ? 1 << cache_bits : 0);
        is_valid = read_codes(reader, &groups[i], size);
    }
    if (is_valid)
        *read = read_pixels(reader, width, height, pixels, groups, choice, choice_bits,
                            cache_bits);
    free(groups);
    free(choice);
    reader->symbol_count = symbols;
    return is_valid;
}

/* --- What has been done to them --------------------------------------------------- */

/* Add all four parts of two colours. */
static uint32_t add(uint32_t a, uint32_t b)
{
    return (((a & 0xFF00FF00) + (b & 0xFF00FF00)) & 0xFF00FF00) |
           (((a & 0x00FF00FF) + (b & 0x00FF00FF)) & 0x00FF00FF);
}

/* Returns false if there is something wrong. */
static bool read_transforms(struct reader *reader, int *width, int height)
{
    int used = 0;
    while (read_bits(reader, 1)) {
        enum transform_type type = (enum transform_type)read_bits(reader, 2);
        if (used & 1 << type)
            return false;
        used |= 1 << type;
        struct transform *transform = &reader->transforms[reader->transform_count++];
        *transform = (struct transform){ .type = type, .width = *width };
        if (type == ADD_GREEN)
            continue;
        int across, down = 1;
        size_t read, room;
        if (type == LOOK_UP) {
            across = read_bits(reader, 8) + 1;
            transform->bits = across <= 2 ? 3 : across <= 4 ? 2 : across <= 16 ? 1 : 0;
            room = 256;
            *width = parts_of(*width, transform->bits);
        } else {
            transform->bits = read_bits(reader, 3) + 2;
            across = parts_of(*width, transform->bits);
            down = parts_of(height, transform->bits);
            room = (size_t)across * (size_t)down;
        }
        transform->data = memory_get(room * sizeof(uint32_t), true);
        if (!transform->data)
            return false;
        memset(transform->data, 0, room * sizeof(uint32_t));
        if (!read_image(reader, across, down, false, transform->data, &read) ||
            read < (size_t)across * (size_t)down)
            return false;
        for (int i = 1; i < across && type == LOOK_UP; i++) /* they are stored as differences */
            transform->data[i] = add(transform->data[i], transform->data[i - 1]);
    }
    return !is_over(reader);
}

static uint32_t average(uint32_t a, uint32_t b)
{
    return ((a ^ b) >> 1 & 0x7F7F7F7F) + (a & b);
}

static int part_of(uint32_t colour, int part)
{
    return (int)(colour >> (8 * part) & 0xFF);
}

static uint32_t limit(int value)
{
    return value < 0 ? 0 : value > 255 ? 255 : (uint32_t)value;
}

/* The one that is closer to left + above - corner. */
static uint32_t closer(uint32_t left, uint32_t above, uint32_t corner)
{
    int to_left = 0, to_above = 0;
    for (int i = 0; i < 4; i++) {
        int from_above = part_of(above, i) - part_of(corner, i);
        int from_left = part_of(left, i) - part_of(corner, i);
        to_left += from_above < 0 ? -from_above : from_above;
        to_above += from_left < 0 ? -from_left : from_left;
    }
    return to_left < to_above ? left : above;
}

static uint32_t add_difference(uint32_t left, uint32_t above, uint32_t corner)
{
    uint32_t result = 0;
    for (int i = 0; i < 4; i++)
        result |= limit(part_of(left, i) + part_of(above, i) - part_of(corner, i)) << (8 * i);
    return result;
}

static uint32_t add_half(uint32_t middle, uint32_t corner)
{
    uint32_t result = 0;
    for (int i = 0; i < 4; i++) {
        int value = part_of(middle, i);
        result |= limit(value + (value - part_of(corner, i)) / 2) << (8 * i);
    }
    return result;
}

/* What a pixel would be according to those around it. `above` is the row above, from there on. */
static uint32_t predict(int mode, uint32_t left, const uint32_t *above)
{
    uint32_t corner = above[-1];
    switch (mode) {
    case 1:  return left;
    case 2:  return above[0];
    case 3:  return above[1];
    case 4:  return corner;
    case 5:  return average(average(left, above[1]), above[0]);
    case 6:  return average(left, corner);
    case 7:  return average(left, above[0]);
    case 8:  return average(corner, above[0]);
    case 9:  return average(above[0], above[1]);
    case 10: return average(average(left, corner), average(above[0], above[1]));
    case 11: return closer(left, above[0], corner);
    case 12: return add_difference(left, above[0], corner);
    case 13: return add_half(average(left, above[0]), corner);
    default: return 0xFF000000;
    }
}

static void undo_prediction(const struct transform *transform, uint32_t *pixels, int rows)
{
    int width = transform->width, bits = transform->bits, across = parts_of(width, bits);
    for (int y = 0; y < rows; y++) {
        uint32_t *row = pixels + (size_t)y * (size_t)width;
        const uint32_t *modes = transform->data + (size_t)(y >> bits) * (size_t)across;
        row[0] = add(row[0], y == 0 ? 0xFF000000 : row[-width]);
        for (int x = 1; x < width; x++)
            row[x] = add(row[x], y == 0 ? row[x - 1]
                                        : predict(modes[x >> bits] >> 8 & 15, row[x - 1],
                                                  row + x - width));
    }
}

static uint32_t colour_step(uint32_t factor, uint32_t colour)
{
    return (uint32_t)((int8_t)factor * (int8_t)colour >> 5);
}

static void undo_mixing(const struct transform *transform, uint32_t *pixels, int rows)
{
    int width = transform->width, bits = transform->bits, across = parts_of(width, bits);
    for (int y = 0; y < rows; y++) {
        uint32_t *row = pixels + (size_t)y * (size_t)width;
        const uint32_t *factors = transform->data + (size_t)(y >> bits) * (size_t)across;
        for (int x = 0; x < width; x++) {
            uint32_t factor = factors[x >> bits], green = row[x] >> 8;
            uint32_t red = (row[x] >> 16) + colour_step(factor, green);
            uint32_t blue = row[x] + colour_step(factor >> 8, green) +
                            colour_step(factor >> 16, red);
            row[x] = (row[x] & 0xFF00FF00) | (red & 0xFF) << 16 | (blue & 0xFF);
        }
    }
}

/* Put the colours in the place of their numbers. There can be several of those in one pixel, so the
 * picture gets wider, which is done from its end to its start. */
static void undo_numbers(const struct transform *transform, uint32_t *pixels, int rows)
{
    int width = transform->width, bits = transform->bits, across = parts_of(width, bits);
    int number_bits = 8 >> bits, mask = (1 << bits) - 1;
    for (int y = rows - 1; y >= 0; y--) {
        const uint32_t *source = pixels + (size_t)y * (size_t)across;
        uint32_t *row = pixels + (size_t)y * (size_t)width, numbers = 0;
        for (int x = width - 1; x >= 0; x--) {
            if (x == width - 1 || (x & mask) == mask)
                numbers = source[x >> bits] >> 8 & 0xFF;
            row[x] = transform->data[numbers >> ((x & mask) * number_bits) &
                                     ((1u << number_bits) - 1)];
        }
    }
}

static void undo(const struct transform *transform, uint32_t *pixels, int rows)
{
    size_t count = (size_t)transform->width * (size_t)rows;
    switch (transform->type) {
    case PREDICT:
        undo_prediction(transform, pixels, rows);
        break;
    case MIX_COLOURS:
        undo_mixing(transform, pixels, rows);
        break;
    case ADD_GREEN:
        for (size_t i = 0; i < count; i++) {
            uint32_t green = pixels[i] >> 8 & 0xFF;
            pixels[i] = add(pixels[i], green << 16 | green);
        }
        break;
    case LOOK_UP:
        undo_numbers(transform, pixels, rows);
        break;
    }
}

/* --- All of it --------------------------------------------------------------------- */

bool vp8l_size(const uint8_t *data, size_t length, int *width, int *height)
{
    if (length < 5 || data[0] != 0x2F || data[4] >> 5 != 0)
        return false;
    uint32_t bits = (uint32_t)data[4] << 24 | (uint32_t)data[3] << 16 | (uint32_t)data[2] << 8 |
                    data[1];
    *width = (int)(bits & 0x3FFF) + 1;
    *height = (int)(bits >> 14 & 0x3FFF) + 1;
    return true;
}

int vp8l_decode(const uint8_t *data, size_t length, bool has_header, int width, int height,
                uint32_t *pixels)
{
    struct reader reader = { .at = data, .end = data + length };
    size_t read = 0;
    if (has_header)
        reader.at += 5;
    int stored_width = width, rows = 0;
    if (read_transforms(&reader, &stored_width, height) &&
        read_image(&reader, stored_width, height, true, pixels, &read)) {
        rows = (int)(read / (size_t)stored_width);
        for (int i = reader.transform_count - 1; i >= 0; i--)
            undo(&reader.transforms[i], pixels, rows);
    }
    for (int i = 0; i < reader.transform_count; i++)
        free(reader.transforms[i].data);
    free(reader.symbols);
    return rows;
}
