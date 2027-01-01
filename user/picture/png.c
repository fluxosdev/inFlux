#include <picture_file.h>

/* Reading PNG files: https://www.w3.org/TR/png-3/. Their data is compressed as in RFC 1951. */

#define WINDOW_SIZE 0x8000 /* how far back something can be that is repeated */
#define MAX_BITS    15     /* of a code */
#define FAST_BITS   9

enum colour_type { GREY = 0, RGB = 2, PALETTE = 3, GREY_ALPHA = 4, RGB_ALPHA = 6 };

struct codes {
    uint16_t counts[MAX_BITS + 1]; /* how many there are of each length */
    uint16_t symbols[288];         /* in the order of their codes */
    uint16_t fast[1 << FAST_BITS]; /* for the bits that come next: the length of the code times 512
                                    * and its symbol, or 0 if it is longer */
};

struct png {
    const uint8_t *at, *end;
    struct sink *sink;

    int width, height, depth, channels;
    enum colour_type type;
    bool is_interlaced;
    uint32_t palette[256];
    bool has_key; /* one colour is transparent */
    uint16_t key[3];

    /* The compressed data, which is in several parts of the file. */
    size_t left; /* of the current one */
    uint32_t bits;
    int bit_count;
    int missing;  /* how many bits have been added after the end */
    bool is_over; /* some of those have been used */

    /* What comes out of it, for the next row. */
    uint8_t window[WINDOW_SIZE];
    size_t written;
    uint8_t *row, *before; /* each with the type of the filter at the start */
    size_t row_size, row_used;
    int y, pass;
    int pass_width, pass_height;
    uint32_t *colours; /* for one row */
    uint32_t *whole;   /* all of it if it is interlaced */
};

static uint32_t read_32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16 | (uint32_t)bytes[2] << 8 | bytes[3];
}

/* --- The compressed data ----------------------------------------------------------- */

/* Go to the next part of the data. Returns false if there is none. */
static bool next_part(struct png *png)
{
    while (png->left == 0) {
        if ((size_t)(png->end - png->at) < 12 + 8) /* the end of this part and the start of one */
            return false;
        const uint8_t *next = png->at + 4;
        uint32_t length = read_32(next);
        if (memcmp(next + 4, "IDAT", 4) != 0)
            return false;
        png->at = next + 8;
        png->left = length < (size_t)(png->end - png->at) ? length : (size_t)(png->end - png->at);
        if (png->left == 0 && length > 0)
            return false;
    }
    return true;
}

/* Have this many bits ready, at the bottom of `bits`. After the end they are 0. */
static void fill_bits(struct png *png, int count)
{
    while (png->bit_count < count) {
        uint32_t byte = 0;
        if (png->left > 0 || next_part(png)) {
            byte = *png->at++;
            png->left--;
        } else {
            png->missing += 8;
        }
        png->bits |= byte << png->bit_count;
        png->bit_count += 8;
    }
}

static void skip_bits(struct png *png, int count)
{
    png->bits >>= count;
    png->bit_count -= count;
    png->is_over |= png->missing > png->bit_count;
}

/* Get some bits, the lowest one first. */
static uint32_t read_bits(struct png *png, int count)
{
    fill_bits(png, count);
    uint32_t result = png->bits & ((1u << count) - 1);
    skip_bits(png, count);
    return result;
}

/* Make the codes from their lengths. Returns false if that is not possible. */
static bool make_codes(struct codes *codes, const uint8_t *lengths, int count)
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
static int read_symbol(struct png *png, const struct codes *codes)
{
    fill_bits(png, MAX_BITS);
    uint16_t fast = codes->fast[png->bits & ((1 << FAST_BITS) - 1)];
    if (fast) {
        skip_bits(png, fast >> 9);
        return fast & 0x1FF;
    }
    int code = 0, first = 0, index = 0;
    for (int length = 1; length <= MAX_BITS; length++) {
        code |= (int)read_bits(png, 1);
        int count = codes->counts[length];
        if (code - first < count)
            return codes->symbols[index + code - first];
        index += count;
        first = (first + count) << 1;
        code <<= 1;
    }
    return -1;
}

static void finish_row(struct png *png);

static void put_byte(struct png *png, uint8_t byte)
{
    png->window[png->written++ % WINDOW_SIZE] = byte;
    if (png->y >= png->pass_height)
        return; /* more than there should be */
    png->row[png->row_used++] = byte;
    if (png->row_used == png->row_size)
        finish_row(png);
}

static bool is_complete(const struct png *png)
{
    return png->y >= png->pass_height;
}

static bool read_stored(struct png *png)
{
    read_bits(png, png->bit_count % 8);
    uint32_t length = read_bits(png, 16), inverse = read_bits(png, 16);
    if (length != (inverse ^ 0xFFFF))
        return false;
    while (length-- > 0 && !png->is_over)
        put_byte(png, (uint8_t)read_bits(png, 8));
    return true;
}

static bool read_compressed(struct png *png, const struct codes *literals,
                            const struct codes *distances)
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
    while (!png->is_over && !is_complete(png)) {
        int symbol = read_symbol(png, literals);
        if (symbol < 0 || symbol > 285)
            return false;
        if (symbol < 256) {
            put_byte(png, (uint8_t)symbol);
            continue;
        }
        if (symbol == 256)
            return true;
        uint32_t length = length_bases[symbol - 257] + read_bits(png, length_bits[symbol - 257]);
        symbol = read_symbol(png, distances);
        if (symbol < 0 || symbol > 29)
            return false;
        uint32_t distance = distance_bases[symbol] +
                            read_bits(png, symbol < 4 ? 0 : symbol / 2 - 1);
        if (distance > png->written)
            return false;
        while (length-- > 0)
            put_byte(png, png->window[(png->written - distance) % WINDOW_SIZE]);
    }
    return true;
}

/* Read the codes that a block has for itself. */
static bool read_codes(struct png *png, struct codes *literals, struct codes *distances)
{
    static const uint8_t order[] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1,
                                     15 };
    uint8_t lengths[320] = { 0 };
    int literal_count = (int)read_bits(png, 5) + 257, distance_count = (int)read_bits(png, 5) + 1;
    int count = (int)read_bits(png, 4) + 4, all = literal_count + distance_count;
    if (literal_count > 286)
        return false;
    for (int i = 0; i < count; i++)
        lengths[order[i]] = (uint8_t)read_bits(png, 3);
    struct codes codes;
    if (!make_codes(&codes, lengths, 19))
        return false;
    memset(lengths, 0, sizeof(lengths));
    for (int i = 0; i < all;) {
        int symbol = read_symbol(png, &codes);
        if (symbol < 0 || png->is_over)
            return false;
        if (symbol < 16) {
            lengths[i++] = (uint8_t)symbol;
            continue;
        }
        if (symbol == 16 && i == 0)
            return false;
        uint8_t value = symbol == 16 ? lengths[i - 1] : 0;
        int repeats = symbol == 16 ? 3 + (int)read_bits(png, 2)
                    : symbol == 17 ? 3 + (int)read_bits(png, 3) : 11 + (int)read_bits(png, 7);
        if (repeats > all - i)
            return false;
        while (repeats-- > 0)
            lengths[i++] = value;
    }
    return make_codes(literals, lengths, literal_count) &&
           make_codes(distances, lengths + literal_count, distance_count);
}

static void read_data(struct png *png)
{
    static struct codes literals, distances;
    read_bits(png, 16); /* the size of the window and the like */
    for (bool is_last = false; !is_last && !png->is_over && !is_complete(png);) {
        is_last = read_bits(png, 1);
        uint32_t type = read_bits(png, 2);
        if (type == 0) {
            if (!read_stored(png))
                return;
            continue;
        }
        if (type == 1) {
            uint8_t lengths[288];
            memset(lengths, 8, 144);
            memset(lengths + 144, 9, 112);
            memset(lengths + 256, 7, 24);
            memset(lengths + 280, 8, 8);
            make_codes(&literals, lengths, 288);
            memset(lengths, 5, 30);
            make_codes(&distances, lengths, 30);
        } else if (type == 3 || !read_codes(png, &literals, &distances)) {
            return;
        }
        if (!read_compressed(png, &literals, &distances))
            return;
    }
}

/* --- Rows --------------------------------------------------------------------------- */

/* Rows are written as differences to what is beside or above. */
static bool undo_filter(struct png *png)
{
    uint8_t *row = png->row + 1;
    const uint8_t *above = png->before + 1;
    size_t size = png->row_size - 1, step = (size_t)(png->channels * png->depth + 7) / 8;
    switch (png->row[0]) {
    case 0:
        return true;
    case 1:
        for (size_t i = step; i < size; i++)
            row[i] = (uint8_t)(row[i] + row[i - step]);
        return true;
    case 2:
        for (size_t i = 0; i < size; i++)
            row[i] = (uint8_t)(row[i] + above[i]);
        return true;
    case 3:
        for (size_t i = 0; i < size; i++)
            row[i] = (uint8_t)(row[i] + ((i >= step ? row[i - step] : 0) + above[i]) / 2);
        return true;
    case 4:
        for (size_t i = 0; i < size; i++) {
            int a = i >= step ? row[i - step] : 0, b = above[i];
            int c = i >= step ? above[i - step] : 0;
            int from_a = b - c, from_b = a - c, from_c = from_a + from_b;
            from_a = from_a < 0 ? -from_a : from_a;
            from_b = from_b < 0 ? -from_b : from_b;
            from_c = from_c < 0 ? -from_c : from_c;
            row[i] = (uint8_t)(row[i] + (from_a <= from_b && from_a <= from_c ? a
                                         : from_b <= from_c ? b : c));
        }
        return true;
    default:
        return false;
    }
}

/* Put a colour together, with the parts multiplied by the opacity. */
static uint32_t make_colour(uint32_t red, uint32_t green, uint32_t blue, uint32_t opacity)
{
    if (opacity == 0xFF)
        return 0xFF000000 | red << 16 | green << 8 | blue;
    red = (red * opacity + 127) / 255;
    green = (green * opacity + 127) / 255;
    blue = (blue * opacity + 127) / 255;
    return opacity << 24 | red << 16 | green << 8 | blue;
}

static uint32_t read_colour(const struct png *png, int x)
{
    const uint8_t *row = png->row + 1;
    if (png->depth < 8) { /* there is only one part */
        int bit = x * png->depth, most = (1 << png->depth) - 1;
        int value = row[bit / 8] >> (8 - png->depth - bit % 8) & most;
        if (png->type == PALETTE)
            return png->palette[value];
        uint32_t grey = (uint32_t)(value * 255 / most);
        return make_colour(grey, grey, grey, png->has_key && value == png->key[0] ? 0 : 0xFF);
    }
    size_t size = (size_t)png->depth / 8;
    row += (size_t)x * (size_t)png->channels * size;
    if (png->type == PALETTE)
        return png->palette[row[0]];
    bool is_grey = png->type == GREY || png->type == GREY_ALPHA;
    bool has_opacity = png->type == GREY_ALPHA || png->type == RGB_ALPHA;
    int parts = is_grey ? 1 : 3;
    uint32_t opacity = has_opacity ? row[(size_t)parts * size] : 0xFF;
    if (png->has_key && !has_opacity) {
        bool is_key = true;
        for (int i = 0; i < parts; i++) {
            const uint8_t *part = row + (size_t)i * size;
            is_key &= (size == 2 ? part[0] << 8 | part[1] : part[0]) == png->key[i];
        }
        opacity = is_key ? 0 : 0xFF;
    }
    return make_colour(row[0], row[is_grey ? 0 : size], row[is_grey ? 0 : 2 * size], opacity);
}

static const struct {
    uint8_t x, y, step_x, step_y;
} passes[] = {
    { 0, 0, 8, 8 }, { 4, 0, 8, 8 }, { 0, 4, 4, 8 }, { 2, 0, 4, 4 }, { 0, 2, 2, 4 }, { 1, 0, 2, 2 },
    { 0, 1, 1, 2 },
};

#define PASS_COUNT 7

/* Start with the first row of a pass, of which there is only one without interlacing. */
static void start_pass(struct png *png)
{
    png->y = 0;
    png->row_used = 0;
    png->pass_width = png->width;
    png->pass_height = png->height;
    if (png->is_interlaced) {
        int x = passes[png->pass].x, y = passes[png->pass].y;
        int step_x = passes[png->pass].step_x, step_y = passes[png->pass].step_y;
        png->pass_width = (png->width - x + step_x - 1) / step_x;
        png->pass_height = png->pass_width > 0 ? (png->height - y + step_y - 1) / step_y : 0;
    }
    png->row_size = 1 + ((size_t)png->pass_width * (size_t)(png->channels * png->depth) + 7) / 8;
    memset(png->before, 0, png->row_size);
}

static void finish_row(struct png *png)
{
    png->row_used = 0;
    if (!undo_filter(png)) {
        png->is_over = true;
        return;
    }
    if (png->is_interlaced) {
        size_t y = (size_t)(passes[png->pass].y + png->y * passes[png->pass].step_y);
        uint32_t *target = png->whole + y * (size_t)png->width + passes[png->pass].x;
        for (int x = 0; x < png->pass_width; x++)
            target[x * passes[png->pass].step_x] = read_colour(png, x);
    } else {
        for (int x = 0; x < png->width; x++)
            png->colours[x] = read_colour(png, x);
        sink_row(png->sink, png->colours);
    }
    uint8_t *other = png->before;
    png->before = png->row;
    png->row = other;
    png->y++;
    while (png->y >= png->pass_height && png->is_interlaced && png->pass + 1 < PASS_COUNT) {
        png->pass++;
        start_pass(png);
    }
}

/* --- The file ------------------------------------------------------------------------- */

static const char *read_header(struct png *png, const uint8_t *data, uint32_t length)
{
    static const uint8_t channels[] = { 1, 0, 3, 1, 2, 0, 4 };
    if (length < 13 || data[9] > RGB_ALPHA || !channels[data[9]] || data[10] || data[11] ||
        data[12] > 1)
        return "The file is broken.";
    uint32_t width = read_32(data), height = read_32(data + 4);
    png->depth = data[8];
    png->type = (enum colour_type)data[9];
    png->channels = channels[data[9]];
    png->is_interlaced = data[12];
    bool is_small = png->depth == 1 || png->depth == 2 || png->depth == 4;
    if (!(png->depth == 8 || (png->depth == 16 && png->type != PALETTE) ||
          (is_small && (png->type == GREY || png->type == PALETTE))))
        return "The file is broken.";
    if (width > INT32_MAX || height > INT32_MAX ||
        !sink_start(png->sink, (int)width, (int)height))
        return "The picture is too large.";
    png->width = (int)width;
    png->height = (int)height;
    size_t row = 1 + ((size_t)width * (size_t)(png->channels * png->depth) + 7) / 8;
    png->row = malloc(row);
    png->before = malloc(row);
    png->colours = malloc((size_t)width * sizeof(uint32_t));
    size_t size = (size_t)width * (size_t)height * sizeof(uint32_t);
    if (png->is_interlaced)
        png->whole = memory_get(size, true);
    if (!png->row || !png->before || !png->colours || (png->is_interlaced && !png->whole)) {
        png->sink->lacks_memory = true;
        return "There is not enough memory for the picture.";
    }
    if (png->whole)
        memset(png->whole, 0, size);
    for (int i = 0; i < 256; i++)
        png->palette[i] = 0xFF000000;
    return NULL;
}

static void read_transparency(struct png *png, const uint8_t *data, uint32_t length)
{
    for (uint32_t i = 0; i < length && i < 256 && png->type == PALETTE; i++) {
        uint32_t colour = png->palette[i];
        png->palette[i] = make_colour(colour >> 16 & 0xFF, colour >> 8 & 0xFF, colour & 0xFF,
                                      data[i]);
    }
    int parts = png->type == GREY ? 1 : png->type == RGB ? 3 : 0;
    if (parts == 0 || length < 2u * (uint32_t)parts)
        return;
    png->has_key = true;
    for (int i = 0; i < parts; i++)
        png->key[i] = (uint16_t)(data[2 * i] << 8 | data[2 * i + 1]);
}

static const char *read_file(struct png *png)
{
    bool has_header = false;
    while (png->end - png->at >= 12) {
        uint32_t length = read_32(png->at);
        const uint8_t *type = png->at + 4, *data = png->at + 8;
        bool is_cut = length > (size_t)(png->end - data);
        if (memcmp(type, "IDAT", 4) == 0) {
            if (!has_header)
                break;
            png->at = data;
            png->left = is_cut ? (size_t)(png->end - data) : length;
            start_pass(png);
            read_data(png);
            for (int y = 0; y < png->height && png->is_interlaced && png->written > 0; y++)
                sink_row(png->sink, png->whole + (size_t)y * (size_t)png->width);
            return png->sink->row > 0 ? NULL : "The file is broken.";
        }
        if (is_cut)
            break;
        if (memcmp(type, "IHDR", 4) == 0 && !has_header) {
            const char *problem = read_header(png, data, length);
            if (problem)
                return problem;
            has_header = true;
        } else if (memcmp(type, "PLTE", 4) == 0) {
            for (uint32_t i = 0; i < length / 3 && i < 256; i++)
                png->palette[i] = make_colour(data[3 * i], data[3 * i + 1], data[3 * i + 2], 0xFF);
        } else if (memcmp(type, "tRNS", 4) == 0 && has_header) {
            read_transparency(png, data, length);
        }
        png->at = data + length;
        png->at += png->end - png->at >= 4 ? 4 : png->end - png->at;
    }
    return "The file is broken.";
}

const char *png_decode(const uint8_t *data, size_t length, struct sink *sink)
{
    static struct png png; /* there is not enough room for it on the stack */
    memset(&png, 0, sizeof(png));
    png.at = data + 8;
    png.end = data + length;
    png.sink = sink;
    const char *problem = read_file(&png);
    free(png.row);
    free(png.before);
    free(png.colours);
    free(png.whole);
    return problem;
}
