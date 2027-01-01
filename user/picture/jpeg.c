#include <picture_file.h>

/*
 * Reading JPEG files: https://www.w3.org/Graphics/JPEG/itu-t81.pdf. A picture consists of up to
 * four components, mostly brightness and two for the colour, which often have fewer pixels. Each is
 * split into blocks of 8x8 pixels, which are written as the frequencies in them.
 *
 * There are two ways to go through a file. If each block is there as a whole, the rows come out one
 * after the other. In others, all blocks have to be kept, as each part of the file adds something.
 */

#define BLOCK       64 /* values in it */
#define FAST_BITS   9
#define MAX_PARTS   4
#define MAX_CODES   4

struct codes {
    bool is_there;
    uint8_t symbols[256];
    int first[18], offset[17]; /* the first code of each length, and the place of its symbol */
    uint16_t fast[1 << FAST_BITS]; /* the length and symbol for what starts like this, or 0 */
};

struct component {
    int id, across, down; /* how many blocks there are in a unit */
    int quantization;
    int blocks_across, blocks_down; /* in the file if it is there alone */
    int all_across, all_down;       /* with those that fill up the last units */
    int last;                       /* the average of the block before */
    int direct, other;              /* which codes it uses in this scan */
    int16_t *blocks;                /* all of them, if they have to be kept */
    uint8_t *pixels;                /* for one row of units */
    int stride;
};

struct jpeg {
    const uint8_t *at, *end;
    struct sink *sink;

    int width, height, component_count;
    struct component components[MAX_PARTS];
    int most_across, most_down, units_across, units_down;
    bool is_progressive, has_frame;
    uint16_t quantization[MAX_PARTS][BLOCK];
    struct codes direct[MAX_CODES], other[MAX_CODES];
    int restart_interval;
    int transform; /* from the Adobe marker, or -1 */

    /* The scan that is being read. */
    struct component *parts[MAX_PARTS];
    int part_count;
    int first, last, high, low; /* which frequencies, and which bits of them */
    uint32_t bits;
    int bit_count;
    int missing;  /* how many bits have been added after the end */
    bool is_over; /* some of those have been used, or there was a code that does not exist */
    int empty_blocks; /* that follow and have nothing more in this scan */
    uint32_t *row;
};

/* Where the values go, as the file has the low frequencies first. */
static const uint8_t zigzag[BLOCK] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
    41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
    30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
};

static int read_16(const uint8_t *bytes)
{
    return bytes[0] << 8 | bytes[1];
}

/* --- Bits and codes ------------------------------------------------------------------ */

/* Have at least 16 bits ready, at the top of `bits`. After the end they are 0. */
static void fill_bits(struct jpeg *jpeg)
{
    jpeg->is_over |= jpeg->missing > jpeg->bit_count;
    while (jpeg->bit_count <= 24) {
        uint32_t byte = 0;
        if (jpeg->at < jpeg->end && *jpeg->at != 0xFF) {
            byte = *jpeg->at++;
        } else if (jpeg->end - jpeg->at >= 2 && jpeg->at[1] == 0) {
            byte = 0xFF;
            jpeg->at += 2;
        } else { /* there is a marker, or nothing more */
            jpeg->missing += 8;
        }
        jpeg->bits |= byte << (24 - jpeg->bit_count);
        jpeg->bit_count += 8;
    }
}

static int read_bits(struct jpeg *jpeg, int count)
{
    if (count == 0)
        return 0;
    if (jpeg->bit_count < count)
        fill_bits(jpeg);
    int result = (int)(jpeg->bits >> (32 - count));
    jpeg->bits <<= count;
    jpeg->bit_count -= count;
    return result;
}

/* A number of this many bits. Those that start with 0 are negative. */
static int read_number(struct jpeg *jpeg, int count)
{
    if (count == 0)
        return 0;
    int number = read_bits(jpeg, count);
    return number < 1 << (count - 1) ? number - (1 << count) + 1 : number;
}

static int read_symbol(struct jpeg *jpeg, const struct codes *codes)
{
    if (jpeg->bit_count < 16)
        fill_bits(jpeg);
    uint16_t fast = codes->fast[jpeg->bits >> (32 - FAST_BITS)];
    if (fast) {
        jpeg->bits <<= fast >> 8;
        jpeg->bit_count -= fast >> 8;
        return fast & 0xFF;
    }
    for (int length = 1; length <= 16; length++) {
        int code = (int)(jpeg->bits >> (32 - length));
        if (code < codes->first[length + 1] >> 1) {
            jpeg->bits <<= length;
            jpeg->bit_count -= length;
            return codes->symbols[(codes->offset[length] + code - codes->first[length]) & 0xFF];
        }
    }
    jpeg->is_over = true; /* there is no such code */
    return 0;
}

static bool read_codes(struct jpeg *jpeg, const uint8_t *data, int length)
{
    while (length >= 17) {
        int type = data[0] >> 4, index = data[0] & 0xF, count = 0;
        if (type > 1 || index >= MAX_CODES)
            return false;
        struct codes *codes = type ? &jpeg->other[index] : &jpeg->direct[index];
        memset(codes, 0, sizeof(*codes));
        int code = 0;
        for (int i = 1; i <= 16; i++) {
            codes->first[i] = code;
            codes->offset[i] = count;
            code += data[i];
            count += data[i];
            if (code > 1 << i)
                return false;
            code <<= 1;
            codes->first[i + 1] = code;
        }
        if (count > 256 || length < 17 + count)
            return false;
        memcpy(codes->symbols, data + 17, (size_t)count);
        for (int i = 1; i <= FAST_BITS; i++) {
            for (int j = 0; j < data[i]; j++) {
                int start = (codes->first[i] + j) << (FAST_BITS - i);
                uint16_t value = (uint16_t)(i << 8 | codes->symbols[codes->offset[i] + j]);
                for (int k = 0; k < 1 << (FAST_BITS - i); k++)
                    codes->fast[start + k] = value;
            }
        }
        codes->is_there = true;
        data += 17 + count;
        length -= 17 + count;
    }
    return true;
}

/* --- Blocks ---------------------------------------------------------------------------- */

/* A block with all that belongs to it. */
static void read_block(struct jpeg *jpeg, struct component *component, int16_t *block)
{
    component->last += read_number(jpeg, read_symbol(jpeg, &jpeg->direct[component->direct]) & 15);
    block[0] = (int16_t)component->last;
    for (int i = 1; i < BLOCK; i++) {
        int symbol = read_symbol(jpeg, &jpeg->other[component->other]);
        int size = symbol & 15, zeros = symbol >> 4;
        if (size == 0 && zeros < 15)
            return;
        i += zeros;
        if (i >= BLOCK)
            return;
        block[zigzag[i]] = (int16_t)read_number(jpeg, size);
    }
}

/* The average, of which later scans add one bit each. */
static void read_average(struct jpeg *jpeg, struct component *component, int16_t *block)
{
    if (jpeg->high > 0) {
        block[0] = (int16_t)(block[0] | read_bits(jpeg, 1) << jpeg->low);
        return;
    }
    component->last += read_number(jpeg, read_symbol(jpeg, &jpeg->direct[component->direct]) & 15);
    block[0] = (int16_t)(component->last * (1 << jpeg->low));
}

/* Some of the frequencies, for the first time. */
static void read_first(struct jpeg *jpeg, const struct component *component, int16_t *block)
{
    if (jpeg->empty_blocks > 0) {
        jpeg->empty_blocks--;
        return;
    }
    for (int i = jpeg->first; i <= jpeg->last; i++) {
        int symbol = read_symbol(jpeg, &jpeg->other[component->other]);
        int size = symbol & 15, zeros = symbol >> 4;
        if (size == 0 && zeros < 15) {
            jpeg->empty_blocks = (1 << zeros) - 1 + read_bits(jpeg, zeros);
            return;
        }
        i += zeros;
        if (i > jpeg->last)
            return;
        block[zigzag[i]] = (int16_t)(read_number(jpeg, size) * (1 << jpeg->low));
    }
}

/* One more bit for a value that is there already. */
static void read_more(struct jpeg *jpeg, int16_t *value)
{
    int bit = 1 << jpeg->low;
    if (read_bits(jpeg, 1) && !(*value & bit))
        *value = (int16_t)(*value + (*value > 0 ? bit : -bit));
}

/* One more bit for some of the frequencies, and those that are new with it. */
static void read_again(struct jpeg *jpeg, const struct component *component, int16_t *block)
{
    int i = jpeg->first;
    while (jpeg->empty_blocks == 0 && i <= jpeg->last) {
        int symbol = read_symbol(jpeg, &jpeg->other[component->other]);
        int size = symbol & 15, zeros = symbol >> 4, value = 0;
        if (size == 0 && zeros < 15) {
            jpeg->empty_blocks = (1 << zeros) + read_bits(jpeg, zeros);
            break;
        }
        if (size > 0)
            value = read_bits(jpeg, 1) ? 1 << jpeg->low : -(1 << jpeg->low);
        for (; i <= jpeg->last; i++) {
            int16_t *target = &block[zigzag[i]];
            if (*target) {
                read_more(jpeg, target);
            } else if (zeros-- == 0) {
                *target = (int16_t)value;
                i++;
                break;
            }
        }
        if (jpeg->is_over)
            return;
    }
    if (jpeg->empty_blocks == 0)
        return;
    for (; i <= jpeg->last; i++) {
        if (block[zigzag[i]])
            read_more(jpeg, &block[zigzag[i]]);
    }
    jpeg->empty_blocks--;
}

/* --- From frequencies to pixels ------------------------------------------------------------ */

/* The fast algorithm of Loeffler, Ligtenberg and Moschytz with 11 multiplications, for eight values
 * that are `step` apart. The factors have 12 bits after the point. */
static void transform(int32_t *values, int step, int shift)
{
    int32_t *v[8];
    for (int i = 0; i < 8; i++)
        v[i] = values + i * step;
    int32_t round = 1 << (shift - 1);

    int32_t middle = (*v[2] + *v[6]) * 2217; /* 0.541196100 */
    int32_t a2 = middle - *v[6] * 7567;      /* 1.847759065 */
    int32_t a3 = middle + *v[2] * 3135;      /* 0.765366865 */
    int32_t a0 = (*v[0] + *v[4]) * 4096, a1 = (*v[0] - *v[4]) * 4096;
    int32_t b0 = a0 + a3 + round, b3 = a0 - a3 + round, b1 = a1 + a2 + round, b2 = a1 - a2 + round;

    int32_t c0 = *v[7], c1 = *v[5], c2 = *v[3], c3 = *v[1];
    int32_t z1 = c0 + c3, z2 = c1 + c2, z3 = c0 + c2, z4 = c1 + c3;
    int32_t z5 = (z3 + z4) * 4816; /* 1.175875602 */
    c0 *= 1223;  /* 0.298631336 */
    c1 *= 8410;  /* 2.053119869 */
    c2 *= 12586; /* 3.072711026 */
    c3 *= 6149;  /* 1.501321110 */
    z1 *= -3685; /* 0.899976223 */
    z2 *= -10498; /* 2.562915447 */
    z3 = z3 * -8034 + z5; /* 1.961570560 */
    z4 = z4 * -1597 + z5; /* 0.390180644 */
    c0 += z1 + z3;
    c1 += z2 + z4;
    c2 += z2 + z3;
    c3 += z1 + z4;

    *v[0] = (b0 + c3) >> shift;
    *v[7] = (b0 - c3) >> shift;
    *v[1] = (b1 + c2) >> shift;
    *v[6] = (b1 - c2) >> shift;
    *v[2] = (b2 + c1) >> shift;
    *v[5] = (b2 - c1) >> shift;
    *v[3] = (b3 + c0) >> shift;
    *v[4] = (b3 - c0) >> shift;
}

static int limit(int value, int least, int most)
{
    return value < least ? least : value > most ? most : value;
}

static void make_pixels(const int16_t *block, const uint16_t *quantization, uint8_t *target,
                        int stride)
{
    int32_t values[BLOCK];
    int32_t others = 0;
    for (int i = 0; i < BLOCK; i++) {
        /* Broken files can have values that are too large. */
        values[i] = limit(block[i] * quantization[i], -16384, 16383);
        others |= i > 0 ? values[i] : 0;
    }
    if (!others) { /* all pixels are the same, which is so in many blocks */
        uint8_t pixel = (uint8_t)limit(((values[0] + 4) >> 3) + 128, 0, 255);
        for (int y = 0; y < 8; y++)
            memset(target + y * stride, pixel, 8);
        return;
    }
    for (int i = 0; i < 8; i++)
        transform(values + i, 8, 10); /* two more bits are kept */
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 8; x++)
            values[8 * y + x] = limit(values[8 * y + x], -32768, 32767);
        transform(values + 8 * y, 1, 17);
        for (int x = 0; x < 8; x++)
            target[y * stride + x] = (uint8_t)limit(values[8 * y + x] + 128, 0, 255);
    }
}

/* Between brightness, blue, red and the colours of the screen. */
static uint32_t make_colour(int y, int blue, int red)
{
    blue -= 128;
    red -= 128;
    int r = y + ((91881 * red + 32768) >> 16);
    int g = y - ((22554 * blue + 46802 * red + 32768) >> 16);
    int b = y + ((116130 * blue + 32768) >> 16);
    return 0xFF000000 | (uint32_t)limit(r, 0, 255) << 16 | (uint32_t)limit(g, 0, 255) << 8 |
           (uint32_t)limit(b, 0, 255);
}

/* The colour of a pixel from its components. */
static uint32_t join(const struct jpeg *jpeg, const int values[MAX_PARTS])
{
    const struct component *components = jpeg->components;
    if (jpeg->component_count < 3)
        return 0xFF000000 | (uint32_t)values[0] * 0x010101;
    bool is_rgb = jpeg->transform == 0 ||
                  (jpeg->transform < 0 && components[0].id == 'R' && components[1].id == 'G' &&
                   components[2].id == 'B');
    if (jpeg->component_count == 4)
        is_rgb = jpeg->transform != 2;
    uint32_t colour = is_rgb ? 0xFF000000 | (uint32_t)values[0] << 16 | (uint32_t)values[1] << 8 |
                                   (uint32_t)values[2]
                             : make_colour(values[0], values[1], values[2]);
    if (jpeg->component_count < 4)
        return colour;
    /* Colours for printing, which are all inverted in files from Adobe programs. */
    uint32_t result = 0xFF000000, black = (uint32_t)values[3];
    for (int shift = 0; shift < 24; shift += 8) {
        uint32_t part = colour >> shift & 0xFF;
        if (jpeg->transform < 0)
            black = 255 - (uint32_t)values[3];
        if (jpeg->transform < 0 || jpeg->transform == 2)
            part = 255 - part;
        part = part * black / 255;
        result |= part << shift;
    }
    return result;
}

/* Give the rows of a line of units away. Where a component has half as many pixels in a row, those
 * between are made of both beside them, so that edges look smooth. */
static void write_rows(struct jpeg *jpeg)
{
    int rows = 8 * jpeg->most_down;
    for (int y = 0; y < rows; y++) {
        const uint8_t *sources[MAX_PARTS] = { NULL };
        for (int c = 0; c < jpeg->component_count; c++) {
            const struct component *component = &jpeg->components[c];
            sources[c] = component->pixels +
                         y * component->down / jpeg->most_down * component->stride;
        }
        for (int x = 0; x < jpeg->width; x++) {
            int values[MAX_PARTS] = { 0 };
            for (int c = 0; c < jpeg->component_count; c++) {
                const struct component *component = &jpeg->components[c];
                if (component->across == jpeg->most_across) {
                    values[c] = sources[c][x];
                } else if (2 * component->across == jpeg->most_across) {
                    int at = x / 2, other = x & 1 ? at + 1 : at - 1;
                    other = limit(other, 0, (jpeg->width - 1) / 2);
                    values[c] = (3 * sources[c][at] + sources[c][other] + 1 + (x & 1)) >> 2;
                } else {
                    values[c] = sources[c][x * component->across / jpeg->most_across];
                }
            }
            jpeg->row[x] = join(jpeg, values);
        }
        sink_row(jpeg->sink, jpeg->row);
    }
}

/* --- Scans ----------------------------------------------------------------------------- */

static void reset(struct jpeg *jpeg)
{
    jpeg->bits = 0;
    jpeg->bit_count = jpeg->missing = 0;
    jpeg->empty_blocks = 0;
    jpeg->is_over = false;
    for (int i = 0; i < jpeg->component_count; i++)
        jpeg->components[i].last = 0;
}

/* Go to the next marker after which the data starts again. Returns false if there is none. */
static bool find_restart(struct jpeg *jpeg)
{
    while (jpeg->end - jpeg->at >= 2) {
        if (jpeg->at[0] == 0xFF && jpeg->at[1] >= 0xD0 && jpeg->at[1] <= 0xD7) {
            jpeg->at += 2;
            reset(jpeg);
            return true;
        }
        if (jpeg->at[0] == 0xFF && jpeg->at[1] != 0 && jpeg->at[1] != 0xFF)
            return false;
        jpeg->at++;
    }
    return false;
}

static void read_kept_block(struct jpeg *jpeg, struct component *component, int x, int y)
{
    int16_t *block = component->blocks +
                     ((size_t)y * (size_t)component->all_across + (size_t)x) * BLOCK;
    if (!jpeg->is_progressive)
        read_block(jpeg, component, block);
    else if (jpeg->first == 0)
        read_average(jpeg, component, block);
    else if (jpeg->high == 0)
        read_first(jpeg, component, block);
    else
        read_again(jpeg, component, block);
}

/* A part of the file with one component, or with units that have blocks of several. */
static void read_kept_scan(struct jpeg *jpeg)
{
    struct component *only = jpeg->part_count == 1 ? jpeg->parts[0] : NULL;
    int across = only ? only->blocks_across : jpeg->units_across;
    int down = only ? only->blocks_down : jpeg->units_down;
    int left = jpeg->restart_interval;
    for (int64_t i = 0; i < (int64_t)across * down; i++) {
        int x = (int)(i % across), y = (int)(i / across);
        if (jpeg->restart_interval > 0 && left-- == 0) {
            if (!find_restart(jpeg))
                return;
            left = jpeg->restart_interval - 1;
        }
        if (only) {
            read_kept_block(jpeg, only, x, y);
        } else {
            for (int p = 0; p < jpeg->part_count; p++) {
                struct component *part = jpeg->parts[p];
                for (int b = 0; b < part->across * part->down; b++)
                    read_kept_block(jpeg, part, x * part->across + b % part->across,
                                    y * part->down + b / part->across);
            }
        }
        if (jpeg->is_over && jpeg->restart_interval == 0)
            return;
    }
}

/* All of the picture in one part. Each line of units is written as soon as it is there. */
static void read_whole_scan(struct jpeg *jpeg)
{
    int left = jpeg->restart_interval;
    for (int y = 0; y < jpeg->units_down; y++) {
        for (int x = 0; x < jpeg->units_across; x++) {
            if (jpeg->restart_interval > 0 && left-- == 0) {
                if (!find_restart(jpeg))
                    return;
                left = jpeg->restart_interval - 1;
            }
            for (int p = 0; p < jpeg->part_count; p++) {
                struct component *part = jpeg->parts[p];
                for (int b = 0; b < part->across * part->down; b++) {
                    int16_t block[BLOCK] = { 0 };
                    read_block(jpeg, part, block);
                    int column = x * part->across + b % part->across, row = b / part->across;
                    make_pixels(block, jpeg->quantization[part->quantization],
                                part->pixels + 8 * row * part->stride + 8 * column, part->stride);
                }
            }
            if (jpeg->is_over && jpeg->restart_interval == 0)
                return;
        }
        write_rows(jpeg);
    }
}

/* Now that all blocks are there, make the picture. */
static void write_kept(struct jpeg *jpeg)
{
    for (int y = 0; y < jpeg->units_down; y++) {
        for (int c = 0; c < jpeg->component_count; c++) {
            struct component *component = &jpeg->components[c];
            for (int row = 0; row < component->down; row++) {
                const int16_t *blocks = component->blocks +
                                        ((size_t)(y * component->down + row) *
                                         (size_t)component->all_across) * BLOCK;
                for (int x = 0; x < component->all_across; x++)
                    make_pixels(blocks + x * BLOCK, jpeg->quantization[component->quantization],
                                component->pixels + 8 * row * component->stride + 8 * x,
                                component->stride);
            }
        }
        write_rows(jpeg);
    }
}

/* --- The file ------------------------------------------------------------------------------- */

static const char broken[] = "The file is broken.";
static const char no_memory[] = "There is not enough memory for the picture.";

static const char *read_frame(struct jpeg *jpeg, const uint8_t *data, int length)
{
    if (length < 6 || jpeg->has_frame)
        return broken;
    if (data[0] != 8)
        return "The file has more than 8 bits for each colour.";
    int count = data[5];
    jpeg->height = read_16(data + 1);
    jpeg->width = read_16(data + 3);
    if (length < 6 + 3 * count || (count != 1 && count != 3 && count != 4) || !jpeg->width ||
        !jpeg->height)
        return broken;
    jpeg->component_count = count;
    jpeg->most_across = jpeg->most_down = 1;
    for (int i = 0; i < count; i++) {
        struct component *component = &jpeg->components[i];
        const uint8_t *entry = data + 6 + 3 * i;
        component->id = entry[0];
        component->across = count == 1 ? 1 : entry[1] >> 4;
        component->down = count == 1 ? 1 : entry[1] & 0xF;
        component->quantization = entry[2];
        if (component->across < 1 || component->across > 4 || component->down < 1 ||
            component->down > 4 || component->quantization >= MAX_PARTS)
            return broken;
        jpeg->most_across = component->across > jpeg->most_across ? component->across
                                                                  : jpeg->most_across;
        jpeg->most_down = component->down > jpeg->most_down ? component->down : jpeg->most_down;
    }
    if (!sink_start(jpeg->sink, jpeg->width, jpeg->height))
        return "The picture is too large.";
    int unit_width = 8 * jpeg->most_across, unit_height = 8 * jpeg->most_down;
    jpeg->units_across = (jpeg->width + unit_width - 1) / unit_width;
    jpeg->units_down = (jpeg->height + unit_height - 1) / unit_height;
    for (int i = 0; i < count; i++) {
        struct component *component = &jpeg->components[i];
        int width = (jpeg->width * component->across + jpeg->most_across - 1) / jpeg->most_across;
        int height = (jpeg->height * component->down + jpeg->most_down - 1) / jpeg->most_down;
        component->blocks_across = (width + 7) / 8;
        component->blocks_down = (height + 7) / 8;
        component->all_across = jpeg->units_across * component->across;
        component->all_down = jpeg->units_down * component->down;
        component->stride = 8 * component->all_across;
        size_t size = (size_t)component->stride * (size_t)(8 * component->down);
        component->pixels = malloc(size);
        if (!component->pixels)
            return no_memory;
        memset(component->pixels, 0x80, size);
    }
    jpeg->row = malloc((size_t)jpeg->width * sizeof(uint32_t));
    if (!jpeg->row)
        return no_memory;
    jpeg->has_frame = true;
    return NULL;
}

/* Get the memory for all blocks. */
static bool keep_blocks(struct jpeg *jpeg)
{
    for (int i = 0; i < jpeg->component_count; i++) {
        struct component *component = &jpeg->components[i];
        size_t size = (size_t)component->all_across * (size_t)component->all_down * BLOCK *
                      sizeof(int16_t);
        if (component->blocks)
            continue;
        component->blocks = memory_get(size, true);
        if (!component->blocks) {
            jpeg->sink->lacks_memory = true;
            return false;
        }
        memset(component->blocks, 0, size);
    }
    return true;
}

/* Returns NULL if the scan has been read. Then `is_done` is set if there is nothing more to do. */
static const char *read_scan(struct jpeg *jpeg, const uint8_t *data, int length, bool *is_done)
{
    int count = length > 0 ? data[0] : 0, blocks = 0;
    if (!jpeg->has_frame || count < 1 || count > jpeg->component_count || length < 4 + 2 * count)
        return broken;
    for (int i = 0; i < count; i++) {
        struct component *found = NULL;
        for (int c = 0; c < jpeg->component_count; c++) {
            if (jpeg->components[c].id == data[1 + 2 * i])
                found = &jpeg->components[c];
        }
        for (int j = 0; j < i; j++)
            found = found == jpeg->parts[j] ? NULL : found;
        if (!found)
            return broken;
        found->direct = data[2 + 2 * i] >> 4;
        found->other = data[2 + 2 * i] & 0xF;
        blocks += found->across * found->down;
        if (found->direct >= MAX_CODES || found->other >= MAX_CODES || blocks > 16)
            return broken;
        jpeg->parts[i] = found;
    }
    jpeg->part_count = count;
    const uint8_t *rest = data + 1 + 2 * count;
    jpeg->first = jpeg->is_progressive ? rest[0] : 0;
    jpeg->last = jpeg->is_progressive ? rest[1] : BLOCK - 1;
    jpeg->high = rest[2] >> 4;
    jpeg->low = rest[2] & 0xF;
    if (jpeg->first > jpeg->last || jpeg->last >= BLOCK || jpeg->low > 13 ||
        (jpeg->is_progressive && ((jpeg->first == 0) != (jpeg->last == 0) ||
                                  (jpeg->first > 0 && count > 1))))
        return broken;
    for (int i = 0; i < count; i++) { /* only those that are used have to be there */
        bool needs_direct = jpeg->first == 0 && !(jpeg->is_progressive && jpeg->high > 0);
        if ((needs_direct && !jpeg->direct[jpeg->parts[i]->direct].is_there) ||
            (jpeg->last > 0 && !jpeg->other[jpeg->parts[i]->other].is_there))
            return broken;
    }
    reset(jpeg);
    if (!jpeg->is_progressive && count == jpeg->component_count) {
        read_whole_scan(jpeg);
        *is_done = true;
        return NULL;
    }
    if (!keep_blocks(jpeg))
        return no_memory;
    read_kept_scan(jpeg);
    return NULL;
}

static bool read_quantization(struct jpeg *jpeg, const uint8_t *data, int length)
{
    while (length > 0) {
        int size = data[0] >> 4 ? 2 : 1, index = data[0] & 0xF;
        if (index >= MAX_PARTS || length < 1 + size * BLOCK)
            return false;
        for (int i = 0; i < BLOCK; i++)
            jpeg->quantization[index][zigzag[i]] =
                (uint16_t)(size == 2 ? read_16(data + 1 + 2 * i) : data[1 + i]);
        data += 1 + size * BLOCK;
        length -= 1 + size * BLOCK;
    }
    return true;
}

/* A number in the information from a camera, with the lowest byte first or last. */
static uint32_t exif_number(const uint8_t *data, int size, bool is_little)
{
    uint32_t number = 0;
    for (int i = 0; i < size; i++)
        number |= (uint32_t)data[i] << 8 * (is_little ? i : size - 1 - i);
    return number;
}

/* Find out how the camera has been held. */
static void read_exif(struct jpeg *jpeg, const uint8_t *data, int length)
{
    if (length < 14 || memcmp(data, "Exif\0", 6) != 0)
        return;
    data += 6, length -= 6;
    bool is_little = data[0] == 'I';
    uint32_t start = exif_number(data + 4, 4, is_little), size = (uint32_t)length;
    if (start > size - 2)
        return;
    uint32_t count = exif_number(data + start, 2, is_little);
    for (uint32_t i = 0; i < count && start + 2 + 12 * (i + 1) <= size; i++) {
        const uint8_t *entry = data + start + 2 + 12 * i;
        if (exif_number(entry, 2, is_little) == 0x0112)
            jpeg->sink->orientation = (int)exif_number(entry + 8, 2, is_little);
    }
}

static const char *read_file(struct jpeg *jpeg)
{
    bool has_scan = false, is_done = false;
    while (!is_done) {
        while (jpeg->end - jpeg->at >= 2 &&
               (jpeg->at[0] != 0xFF || jpeg->at[1] == 0 || jpeg->at[1] == 0xFF))
            jpeg->at++;
        if (jpeg->end - jpeg->at < 4 || jpeg->at[1] == 0xD9)
            break;
        int marker = jpeg->at[1];
        jpeg->at += 2;
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD8))
            continue; /* there is nothing after it */
        int length = read_16(jpeg->at) - 2;
        const uint8_t *data = jpeg->at + 2;
        if (length < 0 || length > jpeg->end - data)
            break;
        jpeg->at = data + length;
        const char *problem = NULL;
        if (marker == 0xC4) {
            problem = read_codes(jpeg, data, length) ? NULL : broken;
        } else if (marker == 0xDB) {
            problem = read_quantization(jpeg, data, length) ? NULL : broken;
        } else if (marker >= 0xC0 && marker <= 0xC2) {
            jpeg->is_progressive = marker == 0xC2;
            problem = read_frame(jpeg, data, length);
        } else if (marker > 0xC2 && marker <= 0xCF && marker != 0xC8 && marker != 0xCC) {
            problem = "This kind of JPEG file is too rare to be supported.";
        } else if (marker == 0xDD && length >= 2) {
            jpeg->restart_interval = read_16(data);
        } else if (marker == 0xEE && length >= 12 && memcmp(data, "Adobe", 5) == 0) {
            jpeg->transform = data[11];
        } else if (marker == 0xE1) {
            read_exif(jpeg, data, length);
        } else if (marker == 0xDA) {
            problem = read_scan(jpeg, data, length, &is_done);
            has_scan |= !problem;
        }
        if (problem && !has_scan)
            return problem;
        if (problem)
            break;
    }
    if (!has_scan)
        return broken;
    if (!is_done)
        write_kept(jpeg);
    return NULL;
}

const char *jpeg_decode(const uint8_t *data, size_t length, struct sink *sink)
{
    static struct jpeg jpeg; /* there is not enough room for it on the stack */
    memset(&jpeg, 0, sizeof(jpeg));
    jpeg.at = data;
    jpeg.end = data + length;
    jpeg.sink = sink;
    jpeg.transform = -1;
    const char *problem = read_file(&jpeg);
    for (int i = 0; i < jpeg.component_count; i++) {
        free(jpeg.components[i].blocks);
        free(jpeg.components[i].pixels);
    }
    free(jpeg.row);
    return problem;
}
