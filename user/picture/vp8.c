#include "webp.h"

/*
 * The pictures with some loss in WebP files. They are like a single frame of a video in the format
 * VP8: https://www.rfc-editor.org/rfc/rfc6386. It consists of squares of 16 x 16 pixels, and each of
 * those of blocks of 4 x 4. They are predicted from what is above and to the left, and the file has
 * the differences to that.
 */

#define MAX_PARTS 8
#define SEGMENTS  4

/* A part of the file. Each bit in it takes the less room the more likely it is. */
struct bits {
    const uint8_t *at, *end;
    uint64_t value;
    uint32_t range;
    int count;   /* of the bits in `value` after the first eight */
    int missing; /* so many bytes were read after the end */
};

/* How a square or a small block is predicted. The order is that of the small ones in the file. */
enum mode {
    MODE_AVERAGE, MODE_SLOPE, MODE_ABOVE, MODE_LEFT,
    /* Only for small blocks: in the direction of a clock's hand, by the hour. */
    MODE_LEFT_DOWN, MODE_RIGHT_DOWN, MODE_RIGHT_DOWN_STEEP, MODE_LEFT_DOWN_STEEP,
    MODE_RIGHT_DOWN_FLAT, MODE_RIGHT_UP_FLAT,
};

/* What the differences are multiplied by: the average of a block, and all else in it. */
struct factors {
    int average, detail;
};

/* The kinds of blocks, in the order of the chances. */
enum { BLOCK_AFTER_AVERAGE, BLOCK_AVERAGES, BLOCK_COLOUR, BLOCK_WHOLE };

/* How much the edges of a square are smoothed. */
struct smoothing {
    uint8_t edge, limit, sharp; /* see below */
    bool has_inner;             /* also between its blocks */
};

struct square {
    enum mode mode, colour_mode;
    bool is_split; /* each block has a mode of its own */
    bool is_empty; /* there are no differences */
    uint8_t segment;
    uint8_t modes[16];
};

struct vp8 {
    struct bits header, parts[MAX_PARTS];
    int part_count;
    int across, down; /* the size in squares */
    struct vp8_picture *picture;

    /* A picture can have parts with other settings. */
    bool has_segments, sets_segments, is_absolute;
    int quality[SEGMENTS], strength[SEGMENTS];
    uint8_t segment_chances[3];

    bool is_simple;
    int level, sharpness, split_change, all_change;
    struct factors factors[SEGMENTS][4]; /* for each kind of block, but the first is unused */
    uint8_t chances[4][8][3][11];
    bool can_skip;
    int skip_chance;

    /* What is above and to the left: the modes of small blocks, and whether there were differences:
     * four for the brightness, two for each colour, and one for the averages. */
    uint8_t *modes_above, modes_left[4];
    uint8_t (*above)[9], left[9];
    struct smoothing *smoothing; /* for each square */
    int16_t coefficients[25][16];
};

/* --- Bits --------------------------------------------------------------------- */

static void bits_start(struct bits *bits, const uint8_t *data, size_t length)
{
    *bits = (struct bits){ .at = data, .end = data + length, .range = 255, .count = -8 };
}

static void fill_bits(struct bits *bits)
{
    while (bits->count < 0 || (bits->count <= 40 && bits->at < bits->end)) {
        bits->value <<= 8;
        if (bits->at < bits->end)
            bits->value |= *bits->at++;
        else if (bits->missing <= 2)
            bits->missing++;
        bits->count += 8;
    }
}

/* The last bits can be after the end, but not more. */
static bool is_over(const struct bits *bits)
{
    return bits->missing > 2;
}

/* Read a bit that is 0 with a chance of `chance` in 256. */
static inline bool read_bit(struct bits *bits, int chance)
{
    if (bits->count < 0)
        fill_bits(bits);
    uint32_t split = 1 + (((bits->range - 1) * (uint32_t)chance) >> 8);
    uint64_t border = (uint64_t)split << bits->count;
    bool result = bits->value >= border;
    if (result) {
        bits->range -= split;
        bits->value -= border;
    } else {
        bits->range = split;
    }
    int shift = __builtin_clz(bits->range) - 24;
    bits->range <<= shift;
    bits->count -= shift;
    return result;
}

static int read_number(struct bits *bits, int count)
{
    int number = 0;
    while (count-- > 0)
        number = number << 1 | read_bit(bits, 128);
    return number;
}

static bool read_flag(struct bits *bits)
{
    return read_bit(bits, 128);
}

static int read_signed(struct bits *bits, int count)
{
    int number = read_number(bits, count);
    return read_flag(bits) ? -number : number;
}

/* One that is only there if it is not 0. */
static int read_optional(struct bits *bits, int count)
{
    return read_flag(bits) ? read_signed(bits, count) : 0;
}

/* --- The header ------------------------------------------------------------------ */

static void read_segments(struct vp8 *vp8)
{
    struct bits *bits = &vp8->header;
    vp8->has_segments = read_flag(bits);
    memset(vp8->segment_chances, 255, sizeof(vp8->segment_chances));
    if (!vp8->has_segments)
        return;
    vp8->sets_segments = read_flag(bits);
    if (read_flag(bits)) {
        vp8->is_absolute = read_flag(bits);
        for (int i = 0; i < SEGMENTS; i++)
            vp8->quality[i] = read_optional(bits, 7);
        for (int i = 0; i < SEGMENTS; i++)
            vp8->strength[i] = read_optional(bits, 6);
    }
    for (int i = 0; i < 3 && vp8->sets_segments; i++)
        vp8->segment_chances[i] = read_flag(bits) ? (uint8_t)read_number(bits, 8) : 255;
}

static void read_smoothing(struct vp8 *vp8)
{
    struct bits *bits = &vp8->header;
    vp8->is_simple = read_flag(bits);
    vp8->level = read_number(bits, 6);
    vp8->sharpness = read_number(bits, 3);
    int changes[8] = { 0 }; /* most of them only matter in videos */
    bool has_changes = read_flag(bits);
    if (has_changes && read_flag(bits)) {
        for (int i = 0; i < 8; i++)
            changes[i] = read_optional(bits, 6);
    }
    vp8->all_change = changes[0];
    vp8->split_change = changes[4];
}

static int limit_to(int value, int most)
{
    return value < 0 ? 0 : value > most ? most : value;
}

static void read_factors(struct vp8 *vp8)
{
    struct bits *bits = &vp8->header;
    int quality = read_number(bits, 7), changes[5];
    for (int i = 0; i < 5; i++)
        changes[i] = read_optional(bits, 4);
    for (int i = 0; i < SEGMENTS; i++) {
        int own = quality;
        if (vp8->has_segments)
            own = vp8->quality[i] + (vp8->is_absolute ? 0 : quality);
        struct factors *factors = vp8->factors[i];
        factors[BLOCK_WHOLE].average = vp8_average_factors[limit_to(own + changes[0], 127)];
        factors[BLOCK_WHOLE].detail = vp8_detail_factors[limit_to(own, 127)];
        factors[BLOCK_AFTER_AVERAGE] = factors[BLOCK_WHOLE];
        factors[BLOCK_AVERAGES].average = 2 * vp8_average_factors[limit_to(own + changes[1], 127)];
        int detail = vp8_detail_factors[limit_to(own + changes[2], 127)] * 155 / 100;
        factors[BLOCK_AVERAGES].detail = detail < 8 ? 8 : detail;
        factors[BLOCK_COLOUR].average = vp8_average_factors[limit_to(own + changes[3], 117)];
        factors[BLOCK_COLOUR].detail = vp8_detail_factors[limit_to(own + changes[4], 127)];
    }
}

static void read_chances(struct vp8 *vp8)
{
    struct bits *bits = &vp8->header;
    const uint8_t *usual = &vp8_usual_chances[0][0][0][0];
    const uint8_t *change = &vp8_change_chances[0][0][0][0];
    uint8_t *chances = &vp8->chances[0][0][0][0];
    for (size_t i = 0; i < sizeof(vp8->chances); i++)
        chances[i] = read_bit(bits, change[i]) ? (uint8_t)read_number(bits, 8) : usual[i];
    vp8->can_skip = read_flag(bits);
    vp8->skip_chance = vp8->can_skip ? read_number(bits, 8) : 0;
}

/* Find the parts with the differences. Returns false if none of them is there. */
static bool find_parts(struct vp8 *vp8, const uint8_t *data, size_t length)
{
    size_t sizes = 3 * (size_t)(vp8->part_count - 1);
    if (length <= sizes)
        return false;
    const uint8_t *at = data + sizes;
    size_t left = length - sizes;
    for (int i = 0; i < vp8->part_count; i++, data += 3) {
        size_t size = left;
        if (i < vp8->part_count - 1)
            size = (size_t)data[0] | (size_t)data[1] << 8 | (size_t)data[2] << 16;
        size = size < left ? size : left;
        bits_start(&vp8->parts[i], at, size);
        at += size;
        left -= size;
    }
    return true;
}

/* --- How each square is predicted ------------------------------------------------- */

static enum mode read_small_mode(struct bits *bits, const uint8_t *chances)
{
    if (!read_bit(bits, chances[0]))
        return MODE_AVERAGE;
    if (!read_bit(bits, chances[1]))
        return MODE_SLOPE;
    if (!read_bit(bits, chances[2]))
        return MODE_ABOVE;
    if (!read_bit(bits, chances[3])) {
        if (!read_bit(bits, chances[4]))
            return MODE_LEFT;
        return read_bit(bits, chances[5]) ? MODE_RIGHT_DOWN_STEEP : MODE_RIGHT_DOWN;
    }
    if (!read_bit(bits, chances[6]))
        return MODE_LEFT_DOWN;
    if (!read_bit(bits, chances[7]))
        return MODE_LEFT_DOWN_STEEP;
    return read_bit(bits, chances[8]) ? MODE_RIGHT_UP_FLAT : MODE_RIGHT_DOWN_FLAT;
}

static void read_square(struct vp8 *vp8, int column, struct square *square)
{
    struct bits *bits = &vp8->header;
    uint8_t *above = vp8->modes_above + 4 * column, *left = vp8->modes_left;
    *square = (struct square){ 0 };
    if (vp8->sets_segments)
        square->segment = !read_bit(bits, vp8->segment_chances[0])
                              ? read_bit(bits, vp8->segment_chances[1])
                              : 2 + read_bit(bits, vp8->segment_chances[2]);
    square->is_empty = vp8->can_skip && read_bit(bits, vp8->skip_chance);
    square->is_split = !read_bit(bits, 145);
    if (square->is_split) {
        for (int i = 0; i < 16; i++) {
            enum mode mode = read_small_mode(bits, vp8_mode_chances[above[i % 4]][left[i / 4]]);
            square->modes[i] = above[i % 4] = left[i / 4] = (uint8_t)mode;
        }
    } else {
        if (read_bit(bits, 156))
            square->mode = read_bit(bits, 128) ? MODE_SLOPE : MODE_LEFT;
        else
            square->mode = read_bit(bits, 163) ? MODE_ABOVE : MODE_AVERAGE;
        memset(above, square->mode, 4);
        memset(left, square->mode, 4);
    }
    square->colour_mode = !read_bit(bits, 142) ? MODE_AVERAGE
                        : !read_bit(bits, 114) ? MODE_ABOVE
                        : read_bit(bits, 183) ? MODE_SLOPE : MODE_LEFT;
}

/* --- The differences ---------------------------------------------------------------- */

/* Read a number that is larger than 4. There are six ranges for these. */
static int read_large(struct bits *bits, const uint8_t *chances)
{
    static const uint8_t extra[6][12] = {
        { 159 }, { 165, 145 }, { 173, 148, 140 }, { 176, 155, 140, 135 },
        { 180, 157, 141, 134, 130 },
        { 254, 254, 243, 230, 196, 177, 153, 140, 133, 130, 129 },
    };
    static const uint8_t starts[6] = { 5, 7, 11, 19, 35, 67 };
    int range;
    if (!read_bit(bits, chances[6]))
        range = read_bit(bits, chances[7]);
    else if (!read_bit(bits, chances[8]))
        range = 2 + read_bit(bits, chances[9]);
    else
        range = 4 + read_bit(bits, chances[10]);
    int number = 0;
    for (const uint8_t *chance = extra[range]; *chance; chance++)
        number = number << 1 | read_bit(bits, *chance);
    return starts[range] + number;
}

/* Read the coefficients of a block. `around` is how many of the blocks above and to the left have
 * some. Returns the position after the last one, which is `first` if there are none. */
static int read_block(struct bits *bits, const uint8_t chances[8][3][11], int around,
                      const struct factors *factors, int first, int16_t *coefficients)
{
    static const uint8_t order[16] = { 0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15 };
    static const uint8_t bands[17] = { 0, 1, 2, 3, 6, 4, 5, 6, 6, 6, 6, 6, 6, 6, 6, 7, 0 };
    const uint8_t *chance = chances[bands[first]][around];
    for (int i = first; i < 16; i++) {
        if (!read_bit(bits, chance[0]))
            return i; /* the last one has been the last */
        while (!read_bit(bits, chance[1])) {
            if (++i == 16)
                return 16;
            chance = chances[bands[i]][0];
        }
        int number = 1;
        if (read_bit(bits, chance[2])) {
            if (read_bit(bits, chance[3]))
                number = read_large(bits, chance);
            else
                number = !read_bit(bits, chance[4]) ? 2 : 3 + read_bit(bits, chance[5]);
        }
        chance = chances[bands[i + 1]][number > 1 ? 2 : 1];
        int factor = i > 0 ? factors->detail : factors->average;
        coefficients[order[i]] = (int16_t)(read_flag(bits) ? -number * factor : number * factor);
    }
    return 16;
}

/* Find out the average of each block from a block with all of them. */
static void spread_averages(int16_t coefficients[25][16])
{
    const int16_t *from = coefficients[24];
    int middle[16];
    for (int i = 0; i < 4; i++) {
        int a = from[i] + from[12 + i], b = from[4 + i] + from[8 + i];
        int c = from[4 + i] - from[8 + i], d = from[i] - from[12 + i];
        middle[i] = a + b;
        middle[4 + i] = c + d;
        middle[8 + i] = a - b;
        middle[12 + i] = d - c;
    }
    for (int i = 0; i < 16; i += 4) {
        int a = middle[i] + middle[i + 3] + 3, b = middle[i + 1] + middle[i + 2];
        int c = middle[i + 1] - middle[i + 2], d = middle[i] - middle[i + 3] + 3;
        coefficients[i][0] = (int16_t)((a + b) >> 3);
        coefficients[i + 1][0] = (int16_t)((d + c) >> 3);
        coefficients[i + 2][0] = (int16_t)((a - b) >> 3);
        coefficients[i + 3][0] = (int16_t)((d - c) >> 3);
    }
}

/* Read all differences of a square. Returns whether there are any. */
static bool read_differences(struct vp8 *vp8, struct bits *bits, int column,
                             const struct square *square)
{
    uint8_t *above = vp8->above[column], *left = vp8->left;
    const struct factors *factors = vp8->factors[square->segment];
    int16_t (*coefficients)[16] = vp8->coefficients;
    memset(coefficients, 0, sizeof(vp8->coefficients));
    int kind = BLOCK_WHOLE, first = 0;
    bool has_some = false;
    if (!square->is_split) { /* the averages of all blocks are like a block of their own */
        int end = read_block(bits, vp8->chances[BLOCK_AVERAGES], above[8] + left[8],
                             &factors[BLOCK_AVERAGES], 0, coefficients[24]);
        above[8] = left[8] = end > 0;
        kind = BLOCK_AFTER_AVERAGE;
        first = 1;
        if (end > 0)
            spread_averages(coefficients);
    }
    for (int i = 0; i < 24; i++) {
        int x = i % 4, y = i / 4;
        if (i >= 16) { /* four of them for each colour */
            x = 4 + (i - 16) / 4 * 2 + i % 2;
            y = 4 + (i - 16) / 4 * 2 + i % 4 / 2;
            kind = BLOCK_COLOUR;
            first = 0;
        }
        int end = read_block(bits, vp8->chances[kind], above[x] + left[y], &factors[kind], first,
                             coefficients[i]);
        above[x] = left[y] = end > first;
        has_some |= end > 1 || coefficients[i][0] != 0;
    }
    return has_some;
}

/* --- Pixels --------------------------------------------------------------------------- */

static inline uint8_t limit(int value)
{
    return value < 0 ? 0 : value > 255 ? 255 : (uint8_t)value;
}

/* The differences of a block, from waves of different lengths. */
static void add_block(uint8_t *pixels, int stride, const int16_t *from)
{
    int middle[16];
    for (int i = 0; i < 4; i++) {
        int a = from[i] + from[8 + i], b = from[i] - from[8 + i];
        int c = (from[4 + i] * 35468 >> 16) - from[12 + i] - (from[12 + i] * 20091 >> 16);
        int d = from[4 + i] + (from[4 + i] * 20091 >> 16) + (from[12 + i] * 35468 >> 16);
        middle[i] = a + d;
        middle[4 + i] = b + c;
        middle[8 + i] = b - c;
        middle[12 + i] = a - d;
    }
    for (const int *m = middle; m < middle + 16; m += 4, pixels += stride) {
        int a = m[0] + m[2] + 4, b = m[0] - m[2] + 4;
        int c = (m[1] * 35468 >> 16) - m[3] - (m[3] * 20091 >> 16);
        int d = m[1] + (m[1] * 20091 >> 16) + (m[3] * 35468 >> 16);
        pixels[0] = limit(pixels[0] + ((a + d) >> 3));
        pixels[1] = limit(pixels[1] + ((b + c) >> 3));
        pixels[2] = limit(pixels[2] + ((b - c) >> 3));
        pixels[3] = limit(pixels[3] + ((a - d) >> 3));
    }
}

static void predict_slope(uint8_t *pixels, int stride, int size)
{
    const uint8_t *above = pixels - stride;
    for (int y = 0; y < size; y++, pixels += stride) {
        for (int x = 0; x < size; x++)
            pixels[x] = limit(pixels[-1] + above[x] - above[-1]);
    }
}

/* Predict a square of 16 pixels, or of 8 for the colours. */
static void predict_square(uint8_t *pixels, int stride, int size, enum mode mode, bool has_above,
                           bool has_left)
{
    const uint8_t *above = pixels - stride;
    if (mode == MODE_SLOPE) {
        predict_slope(pixels, stride, size);
        return;
    }
    int sum = 0, count = (has_above + has_left) * size;
    for (int i = 0; i < size; i++)
        sum += (has_above ? above[i] : 0) + (has_left ? pixels[i * stride - 1] : 0);
    int average = count ? (sum + count / 2) / count : 128;
    for (int y = 0; y < size; y++, pixels += stride) {
        if (mode == MODE_ABOVE)
            memcpy(pixels, above, (size_t)size);
        else
            memset(pixels, mode == MODE_LEFT ? pixels[-1] : average, (size_t)size);
    }
}

/* For the modes with a direction: how each pixel comes from those around the block, which are
 * counted from the one below on the left to the one on the right. An even number n stands for the
 * average of the two from n / 2 on, and an odd one for that of three. */
static const uint8_t directions[10][16] = {
    [MODE_ABOVE] = { 11, 13, 15, 17, 11, 13, 15, 17, 11, 13, 15, 17, 11, 13, 15, 17 },
    [MODE_LEFT] = { 7, 7, 7, 7, 5, 5, 5, 5, 3, 3, 3, 3, 1, 1, 1, 1 },
    [MODE_LEFT_DOWN] = { 13, 15, 17, 19, 15, 17, 19, 21, 17, 19, 21, 23, 19, 21, 23, 25 },
    [MODE_RIGHT_DOWN] = { 9, 11, 13, 15, 7, 9, 11, 13, 5, 7, 9, 11, 3, 5, 7, 9 },
    [MODE_RIGHT_DOWN_STEEP] = { 10, 12, 14, 16, 9, 11, 13, 15, 7, 10, 12, 14, 5, 9, 11, 13 },
    [MODE_LEFT_DOWN_STEEP] = { 12, 14, 16, 18, 13, 15, 17, 19, 14, 16, 18, 21, 15, 17, 19, 23 },
    [MODE_RIGHT_DOWN_FLAT] = { 8, 9, 11, 13, 6, 7, 8, 9, 4, 5, 6, 7, 2, 3, 4, 5 },
    [MODE_RIGHT_UP_FLAT] = { 6, 5, 4, 3, 4, 3, 2, 1, 2, 1, 0, 0, 0, 0, 0, 0 },
};

/* Predict a block. `right` are the four pixels above, on its right side. */
static void predict_block(uint8_t *pixels, int stride, enum mode mode, const uint8_t *right)
{
    if (mode == MODE_AVERAGE) {
        predict_square(pixels, stride, 4, mode, true, true);
        return;
    }
    if (mode == MODE_SLOPE) {
        predict_slope(pixels, stride, 4);
        return;
    }
    uint8_t around[15]; /* the first and the last one are there twice */
    for (int i = 0; i < 4; i++)
        around[4 - i] = pixels[i * stride - 1];
    around[0] = around[1];
    memcpy(around + 5, pixels - stride - 1, 5);
    memcpy(around + 10, right, 4);
    around[14] = around[13];
    for (int i = 0; i < 16; i++) {
        int direction = directions[mode][i];
        const uint8_t *from = around + direction / 2;
        pixels[i / 4 * stride + i % 4] =
            direction % 2 == 0 ? (uint8_t)((from[0] + from[1] + 1) >> 1)
                               : (uint8_t)((from[0] + 2 * from[1] + from[2] + 2) >> 2);
    }
}

static void draw_square(struct vp8 *vp8, int column, int row, const struct square *square)
{
    const struct vp8_picture *picture = vp8->picture;
    int stride = picture->stride;
    uint8_t *pixels = picture->brightness + 16 * (row * stride + column);
    if (square->is_split) {
        uint8_t right[4]; /* also for the blocks further down, as the next square is not there yet */
        if (row > 0 && column == vp8->across - 1)
            memset(right, pixels[15 - stride], sizeof(right));
        else
            memcpy(right, pixels + 16 - stride, sizeof(right));
        for (int i = 0; i < 16; i++) {
            uint8_t *block = pixels + i / 4 * 4 * stride + i % 4 * 4;
            predict_block(block, stride, (enum mode)square->modes[i],
                          i % 4 == 3 ? right : block + 4 - stride);
            add_block(block, stride, vp8->coefficients[i]);
        }
    } else {
        predict_square(pixels, stride, 16, square->mode, row > 0, column > 0);
        for (int i = 0; i < 16 && !square->is_empty; i++)
            add_block(pixels + i / 4 * 4 * stride + i % 4 * 4, stride, vp8->coefficients[i]);
    }
    for (int colour = 0; colour < 2; colour++) {
        stride = picture->colour_stride;
        pixels = (colour == 0 ? picture->blue : picture->red) + 8 * (row * stride + column);
        predict_square(pixels, stride, 8, square->colour_mode, row > 0, column > 0);
        for (int i = 0; i < 4 && !square->is_empty; i++)
            add_block(pixels + i / 2 * 4 * stride + i % 2 * 4, stride,
                      vp8->coefficients[16 + 4 * colour + i]);
    }
}

/* --- Smoothing ------------------------------------------------------------------------- */

/* The edges between squares and blocks can often be seen, so they are smoothed if the difference is
 * not so large that it must be a part of the picture. */

static int distance(int a, int b)
{
    return a < b ? b - a : a - b;
}

static int limit_signed(int value)
{
    return value < -128 ? -128 : value > 127 ? 127 : value;
}

/* Change only the two pixels at the edge, which is before `p`. `step` leads over it. */
static void smooth_two(uint8_t *p, int step)
{
    int a = limit_signed(3 * (p[0] - p[-step]) + limit_signed(p[-2 * step] - p[step]));
    p[-step] = limit(p[-step] + (limit_signed(a + 3) >> 3));
    p[0] = limit(p[0] - (limit_signed(a + 4) >> 3));
}

static void smooth_four(uint8_t *p, int step)
{
    int a = limit_signed(3 * (p[0] - p[-step]));
    int back = limit_signed(a + 4) >> 3, more = (back + 1) >> 1;
    p[-2 * step] = limit(p[-2 * step] + more);
    p[-step] = limit(p[-step] + (limit_signed(a + 3) >> 3));
    p[0] = limit(p[0] - back);
    p[step] = limit(p[step] - more);
}

static void smooth_six(uint8_t *p, int step)
{
    int a = limit_signed(3 * (p[0] - p[-step]) + limit_signed(p[-2 * step] - p[step]));
    for (int i = 0, factor = 27; i < 3; i++, factor -= 9) {
        int change = (factor * a + 63) >> 7;
        p[-(i + 1) * step] = limit(p[-(i + 1) * step] + change);
        p[i * step] = limit(p[i * step] - change);
    }
}

static bool is_smooth(const uint8_t *p, int step, int most)
{
    return 4 * distance(p[-step], p[0]) + distance(p[-2 * step], p[step]) <= 2 * most + 1;
}

/* Smooth an edge of `length` pixels, which are `next` apart. `is_outer` is for one between two
 * squares. */
static void smooth_edge(uint8_t *p, int step, int next, int length,
                        const struct smoothing *smoothing, bool is_outer)
{
    int most = smoothing->edge + (is_outer ? 4 : 0), limit = smoothing->limit;
    for (int i = 0; i < length; i++, p += next) {
        if (!is_smooth(p, step, most))
            continue;
        bool is_even = true;
        for (int j = 1; j < 4; j++)
            is_even &= distance(p[j * step], p[(j - 1) * step]) <= limit &&
                       distance(p[-(j + 1) * step], p[-j * step]) <= limit;
        if (!is_even)
            continue;
        if (distance(p[-2 * step], p[-step]) > smoothing->sharp ||
            distance(p[step], p[0]) > smoothing->sharp)
            smooth_two(p, step);
        else if (is_outer)
            smooth_six(p, step);
        else
            smooth_four(p, step);
    }
}

static void smooth_edge_simply(uint8_t *p, int step, int next, int most)
{
    for (int i = 0; i < 16; i++, p += next) {
        if (is_smooth(p, step, most))
            smooth_two(p, step);
    }
}

static void smooth_square(const struct vp8 *vp8, int column, int row)
{
    const struct smoothing *smoothing = &vp8->smoothing[row * vp8->across + column];
    const struct vp8_picture *picture = vp8->picture;
    if (!smoothing->edge)
        return;
    for (int down = 0; down < 2; down++) { /* first the edges from top to bottom */
        bool has_outer = (down ? row : column) > 0;
        int stride = picture->stride, step = down ? stride : 1, next = down ? 1 : stride;
        uint8_t *pixels = picture->brightness + 16 * (row * stride + column);
        for (int i = has_outer ? 0 : 4; i < (smoothing->has_inner ? 16 : 1); i += 4) {
            if (vp8->is_simple)
                smooth_edge_simply(pixels + i * step, step, next,
                                   smoothing->edge + (i == 0 ? 4 : 0));
            else
                smooth_edge(pixels + i * step, step, next, 16, smoothing, i == 0);
        }
        stride = picture->colour_stride;
        step = down ? stride : 1;
        next = down ? 1 : stride;
        int offset = 8 * (row * stride + column);
        for (int i = has_outer ? 0 : 4; i < (smoothing->has_inner ? 8 : 1) && !vp8->is_simple;
             i += 4) {
            smooth_edge(picture->blue + offset + i * step, step, next, 8, smoothing, i == 0);
            smooth_edge(picture->red + offset + i * step, step, next, 8, smoothing, i == 0);
        }
    }
}

/* Find out how much to smooth a square. */
static struct smoothing find_smoothing(const struct vp8 *vp8, const struct square *square)
{
    int level = vp8->level;
    if (vp8->level == 0)
        return (struct smoothing){ 0 };
    if (vp8->has_segments)
        level = vp8->strength[square->segment] + (vp8->is_absolute ? 0 : level);
    level += vp8->all_change + (square->is_split ? vp8->split_change : 0);
    level = limit_to(level, 63);
    if (level == 0)
        return (struct smoothing){ 0 };
    int limit = level;
    if (vp8->sharpness > 0) {
        limit >>= vp8->sharpness > 4 ? 2 : 1;
        if (limit > 9 - vp8->sharpness)
            limit = 9 - vp8->sharpness;
    }
    if (limit < 1)
        limit = 1;
    return (struct smoothing){ (uint8_t)(2 * level + limit), (uint8_t)limit,
                               level >= 40 ? 2 : level >= 15 ? 1 : 0,
                               square->is_split || !square->is_empty };
}

/* --- All of it ------------------------------------------------------------------------------ */

/* Get the memory, and set what is around the picture for the squares at its edges. */
static bool get_memory(struct vp8 *vp8)
{
    struct vp8_picture *picture = vp8->picture;
    size_t across = (size_t)vp8->across, down = (size_t)vp8->down;
    size_t stride = 16 * across + 8, colour_stride = 8 * across + 8;
    size_t size = stride * (16 * down + 1), colour_size = colour_stride * (8 * down + 1);
    uint8_t *memory = memory_get(size + 2 * colour_size, true);
    vp8->modes_above = malloc(4 * across);
    vp8->above = malloc(across * sizeof(*vp8->above));
    vp8->smoothing = memory_get(across * down * sizeof(*vp8->smoothing), true);
    picture->memory = memory;
    if (!memory || !vp8->modes_above || !vp8->above || !vp8->smoothing)
        return false;
    memset(vp8->modes_above, MODE_AVERAGE, 4 * across);
    memset(vp8->above, 0, across * sizeof(*vp8->above));
    memset(memory, 129, size + 2 * colour_size);
    memset(memory, 127, stride);
    memset(memory + size, 127, colour_stride);
    memset(memory + size + colour_size, 127, colour_stride);
    picture->stride = (int)stride;
    picture->colour_stride = (int)colour_stride;
    picture->brightness = memory + stride + 4;
    picture->blue = memory + size + colour_stride + 4;
    picture->red = picture->blue + colour_size;
    return true;
}

/* Returns false if the file ends in this row. */
static bool read_row(struct vp8 *vp8, int row)
{
    struct bits *bits = &vp8->parts[row % vp8->part_count];
    memset(vp8->modes_left, MODE_AVERAGE, sizeof(vp8->modes_left));
    memset(vp8->left, 0, sizeof(vp8->left));
    for (int column = 0; column < vp8->across; column++) {
        struct square square;
        read_square(vp8, column, &square);
        if (!square.is_empty) {
            square.is_empty = !read_differences(vp8, bits, column, &square);
        } else {
            /* If it is split, there are no averages, so what is known about those stays. */
            memset(vp8->coefficients, 0, sizeof(vp8->coefficients));
            memset(vp8->left, 0, square.is_split ? 8 : 9);
            memset(vp8->above[column], 0, square.is_split ? 8 : 9);
        }
        if (is_over(&vp8->header) || is_over(bits))
            return false;
        draw_square(vp8, column, row, &square);
        vp8->smoothing[row * vp8->across + column] = find_smoothing(vp8, &square);
    }
    return true;
}

static const char *read_picture(struct vp8 *vp8, const uint8_t *data, size_t length,
                                bool *lacks_memory)
{
    static const uint8_t start[] = { 0x9D, 0x01, 0x2A };
    static const char broken[] = "The file is broken.";
    struct vp8_picture *picture = vp8->picture;
    if (length < 10 || data[0] & 1 || memcmp(data + 3, start, sizeof(start)) != 0)
        return broken;
    size_t size = (size_t)(data[0] | data[1] << 8 | data[2] << 16) >> 5;
    picture->width = (data[6] | data[7] << 8) & 0x3FFF;
    picture->height = (data[8] | data[9] << 8) & 0x3FFF;
    data += 10;
    length -= 10;
    if (picture->width == 0 || picture->height == 0 || size > length)
        return broken;
    vp8->across = (picture->width + 15) / 16;
    vp8->down = (picture->height + 15) / 16;
    bits_start(&vp8->header, data, size);
    read_number(&vp8->header, 2); /* they say nothing that matters here */
    read_segments(vp8);
    read_smoothing(vp8);
    vp8->part_count = 1 << read_number(&vp8->header, 2);
    read_factors(vp8);
    read_flag(&vp8->header); /* only for videos */
    read_chances(vp8);
    if (!find_parts(vp8, data + size, length - size))
        return broken;
    if (!get_memory(vp8)) {
        *lacks_memory = true;
        return "There is not enough memory for the picture.";
    }
    int rows = 0;
    while (rows < vp8->down && read_row(vp8, rows))
        rows++;
    for (int i = 0; i < rows * vp8->across; i++)
        smooth_square(vp8, i % vp8->across, i / vp8->across);
    picture->rows = 16 * rows < picture->height ? 16 * rows : picture->height;
    return rows > 0 ? NULL : broken;
}

const char *vp8_decode(const uint8_t *data, size_t length, struct vp8_picture *picture,
                       bool *lacks_memory)
{
    static struct vp8 vp8; /* there is not enough room for it on the stack */
    memset(&vp8, 0, sizeof(vp8));
    *picture = (struct vp8_picture){ 0 };
    vp8.picture = picture;
    const char *problem = read_picture(&vp8, data, length, lacks_memory);
    free(vp8.modes_above);
    free(vp8.above);
    free(vp8.smoothing);
    return problem;
}

/* --- Colours ---------------------------------------------------------------------------------- */

static uint32_t colour_part(int value)
{
    return value < 0 ? 0 : value >= 256 << 6 ? 255 : (uint32_t)value >> 6;
}

static uint32_t make_colour(int brightness, int blue, int red)
{
    int base = brightness * 19077 >> 8;
    return 0xFF000000 | colour_part(base + (red * 26149 >> 8) - 14234) << 16 |
           colour_part(base - (blue * 6419 >> 8) - (red * 13320 >> 8) + 8708) << 8 |
           colour_part(base + (blue * 33050 >> 8) - 17685);
}

/* The pixels between those that the colours are for get something in between: most of it from the
 * closest one, and the least from the one that is furthest away. */
static int mix(int closest, int beside, int above, int far)
{
    int sum = closest + beside + above + far + 8;
    return (((sum + 2 * (beside + above)) >> 3) + closest) >> 1;
}

void vp8_row(const struct vp8_picture *picture, int y, uint32_t *row)
{
    int last = (picture->rows - 1) / 2, closest = y / 2, other = closest + (y % 2 ? 1 : -1);
    other = other < 0 ? 0 : other > last ? last : other;
    const uint8_t *brightness = picture->brightness + y * picture->stride;
    int near = closest * picture->colour_stride, far = other * picture->colour_stride;
    const uint8_t *blue = picture->blue, *red = picture->red;
    for (int x = 0; x < picture->width; x++) {
        int i = near + x / 2, j = far + x / 2, side = x % 2 ? 1 : -1;
        if (x == 0 || (x == picture->width - 1 && x % 2))
            row[x] = make_colour(brightness[x], (3 * blue[i] + blue[j] + 2) >> 2,
                                 (3 * red[i] + red[j] + 2) >> 2);
        else
            row[x] = make_colour(brightness[x], mix(blue[i], blue[i + side], blue[j], blue[j + side]),
                                 mix(red[i], red[i + side], red[j], red[j + side]));
    }
}
