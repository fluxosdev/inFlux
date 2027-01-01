#include <inflate.h>

#define MAX_BITS  INFLATE_MAX_BITS
#define FAST_BITS INFLATE_FAST_BITS

/* --- Bits -------------------------------------------------------------------- */

/* Have this many bits ready, at the bottom of `bits`. After the end they are 0. */
static void fill_bits(struct inflate *inflate, int count)
{
    while (inflate->bit_count < count) {
        uint32_t byte = 0;
        if (inflate->missing == 0 &&
            (inflate->left > 0 ||
             inflate->more(inflate->context, &inflate->at, &inflate->left))) {
            byte = *inflate->at++;
            inflate->left--;
        } else {
            inflate->missing += 8;
        }
        inflate->bits |= byte << inflate->bit_count;
        inflate->bit_count += 8;
    }
}

static void skip_bits(struct inflate *inflate, int count)
{
    inflate->bits >>= count;
    inflate->bit_count -= count;
    inflate->is_over |= inflate->missing > inflate->bit_count;
}

/* Get some bits, the lowest one first. */
static uint32_t read_bits(struct inflate *inflate, int count)
{
    fill_bits(inflate, count);
    uint32_t result = inflate->bits & ((1u << count) - 1);
    skip_bits(inflate, count);
    return result;
}

/* --- Codes ------------------------------------------------------------------- */

/* Make the codes from their lengths. Returns false if that is not possible. */
static bool make_codes(struct inflate_codes *codes, const uint8_t *lengths, int count)
{
    uint16_t offsets[MAX_BITS + 2] = { 0 };
    memset(codes, 0, sizeof(*codes));
    for (int i = 0; i < count; i++)
        codes->counts[lengths[i]]++;
    codes->counts[0] = 0;
    int left = 1;
    for (int length = 1; length <= MAX_BITS; length++) {
        left = left * 2 - codes->counts[length];
        if (left < 0)
            return false;
        offsets[length + 1] = (uint16_t)(offsets[length] + codes->counts[length]);
    }
    for (int i = 0; i < count; i++) {
        if (lengths[i])
            codes->symbols[offsets[lengths[i]]++] = (uint16_t)i;
    }
    int code = 0, index = 0;
    for (int length = 1; length <= FAST_BITS; length++, code <<= 1) {
        for (int i = 0; i < codes->counts[length]; i++, code++) {
            int reversed = 0; /* as the first bit of a code is the lowest one that comes */
            for (int bit = 0; bit < length; bit++)
                reversed |= (code >> bit & 1) << (length - 1 - bit);
            for (int j = reversed; j < 1 << FAST_BITS; j += 1 << length)
                codes->fast[j] = (uint16_t)(length << 9 | codes->symbols[index]);
            index++;
        }
    }
    return true;
}

/* Read a code. Returns -1 if there is no such one. */
static int read_symbol(struct inflate *inflate, const struct inflate_codes *codes)
{
    fill_bits(inflate, MAX_BITS);
    uint16_t fast = codes->fast[inflate->bits & ((1 << FAST_BITS) - 1)];
    if (fast) {
        skip_bits(inflate, fast >> 9);
        return fast & 0x1FF;
    }
    int code = 0, first = 0, index = 0;
    for (int length = 1; length <= MAX_BITS; length++) {
        code |= (int)read_bits(inflate, 1);
        int count = codes->counts[length];
        if (code - first < count)
            return codes->symbols[index + code - first];
        index += count;
        first = (first + count) << 1;
        code <<= 1;
    }
    return -1;
}

/* Read the codes that a block has for itself. */
static bool read_codes(struct inflate *inflate)
{
    static const uint8_t order[] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1,
                                     15 };
    uint8_t lengths[320] = { 0 };
    int literal_count = (int)read_bits(inflate, 5) + 257;
    int distance_count = (int)read_bits(inflate, 5) + 1;
    int count = (int)read_bits(inflate, 4) + 4, all = literal_count + distance_count;
    if (literal_count > 286)
        return false;
    for (int i = 0; i < count; i++)
        lengths[order[i]] = (uint8_t)read_bits(inflate, 3);
    struct inflate_codes codes;
    if (!make_codes(&codes, lengths, 19))
        return false;
    memset(lengths, 0, sizeof(lengths));
    for (int i = 0; i < all;) {
        int symbol = read_symbol(inflate, &codes);
        if (symbol < 0 || inflate->is_over)
            return false;
        if (symbol < 16) {
            lengths[i++] = (uint8_t)symbol;
            continue;
        }
        if (symbol == 16 && i == 0)
            return false;
        uint8_t value = symbol == 16 ? lengths[i - 1] : 0;
        int repeats = symbol == 16 ? 3 + (int)read_bits(inflate, 2)
                    : symbol == 17 ? 3 + (int)read_bits(inflate, 3)
                                   : 11 + (int)read_bits(inflate, 7);
        if (repeats > all - i)
            return false;
        while (repeats-- > 0)
            lengths[i++] = value;
    }
    return make_codes(&inflate->literals, lengths, literal_count) &&
           make_codes(&inflate->distances, lengths + literal_count, distance_count);
}

static bool start_block(struct inflate *inflate)
{
    if (inflate->is_last) {
        inflate->state = INFLATE_DONE;
        return true;
    }
    inflate->is_last = read_bits(inflate, 1);
    uint32_t type = read_bits(inflate, 2);
    if (type == 0) {
        read_bits(inflate, inflate->bit_count % 8);
        inflate->stored = read_bits(inflate, 16);
        inflate->state = INFLATE_STORED;
        return inflate->stored == (read_bits(inflate, 16) ^ 0xFFFF);
    }
    inflate->state = INFLATE_CODES;
    if (type == 1) {
        uint8_t lengths[288];
        memset(lengths, 8, 144);
        memset(lengths + 144, 9, 112);
        memset(lengths + 256, 7, 24);
        memset(lengths + 280, 8, 8);
        make_codes(&inflate->literals, lengths, 288);
        memset(lengths, 5, 30);
        return make_codes(&inflate->distances, lengths, 30);
    }
    return type == 2 && read_codes(inflate);
}

/* --- What comes out ---------------------------------------------------------- */

void inflate_start(struct inflate *inflate,
                   bool (*more)(void *context, const uint8_t **data, size_t *size), void *context)
{
    memset(inflate, 0, sizeof(*inflate));
    inflate->more = more;
    inflate->context = context;
}

void inflate_skip_zlib_header(struct inflate *inflate)
{
    read_bits(inflate, 16); /* the size of the window and the like */
}

bool inflate_skip_gzip_header(struct inflate *inflate)
{
    enum { HAS_CHECKSUM = 2, HAS_EXTRA = 4, HAS_NAME = 8, HAS_COMMENT = 16 };
    bool is_valid = read_bits(inflate, 16) == 0x8B1F && read_bits(inflate, 8) == 8;
    uint32_t flags = read_bits(inflate, 8);
    for (int i = 0; i < 6; i++) /* the time and where it is from */
        read_bits(inflate, 8);
    if (!is_valid)
        return false;
    if (flags & HAS_EXTRA) {
        for (uint32_t size = read_bits(inflate, 16); size > 0 && !inflate->is_over; size--)
            read_bits(inflate, 8);
    }
    for (uint32_t text = HAS_NAME; text <= HAS_COMMENT; text <<= 1) {
        while (flags & text && read_bits(inflate, 8) && !inflate->is_over)
            ;
    }
    if (flags & HAS_CHECKSUM)
        read_bits(inflate, 16);
    return !inflate->is_over;
}

/* Read a code, and what it says to repeat if it is not for a byte. Returns -1 if it is not, or if
 * something is wrong, which the state tells. */
static int read_code(struct inflate *inflate)
{
    static const uint16_t length_bases[] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115,
        131, 163, 195, 227, 258,
    };
    static const uint8_t length_bits[] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0,
    };
    static const uint16_t distance_bases[] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537,
        2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577,
    };
    int symbol = read_symbol(inflate, &inflate->literals);
    if (symbol >= 0 && symbol < 256)
        return symbol;
    if (symbol == 256) {
        inflate->state = INFLATE_START;
        return -1;
    }
    if (symbol < 0 || symbol > 285) {
        inflate->state = INFLATE_BROKEN;
        return -1;
    }
    inflate->length = length_bases[symbol - 257] + read_bits(inflate, length_bits[symbol - 257]);
    symbol = read_symbol(inflate, &inflate->distances);
    if (symbol >= 0 && symbol < 30)
        inflate->distance = distance_bases[symbol] +
                            read_bits(inflate, symbol < 4 ? 0 : symbol / 2 - 1);
    if (symbol < 0 || symbol > 29 || inflate->distance > inflate->written) {
        inflate->length = 0;
        inflate->state = INFLATE_BROKEN;
    }
    return -1;
}

size_t inflate_read(struct inflate *inflate, uint8_t *buffer, size_t size)
{
    size_t count = 0;
    while (count < size && inflate->state < INFLATE_DONE) {
        int byte = -1;
        if (inflate->length > 0) {
            byte = inflate->window[(inflate->written - inflate->distance) % INFLATE_WINDOW];
            inflate->length--;
        } else if (inflate->state == INFLATE_START) {
            if (!start_block(inflate))
                inflate->state = INFLATE_BROKEN;
        } else if (inflate->state == INFLATE_CODES) {
            byte = read_code(inflate);
        } else if (inflate->stored > 0) {
            byte = (int)read_bits(inflate, 8);
            inflate->stored--;
        } else {
            inflate->state = INFLATE_START;
        }
        if (inflate->is_over)
            inflate->state = INFLATE_BROKEN;
        else if (byte >= 0)
            inflate->window[inflate->written++ % INFLATE_WINDOW] = buffer[count++] = (uint8_t)byte;
    }
    return count;
}

bool inflate_is_done(const struct inflate *inflate)
{
    return inflate->state == INFLATE_DONE;
}
