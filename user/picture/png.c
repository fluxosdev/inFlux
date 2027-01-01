#include <inflate.h>
#include <picture_file.h>

/* Reading PNG files: https://www.w3.org/TR/png-3/. */

enum colour_type { GREY = 0, RGB = 2, PALETTE = 3, GREY_ALPHA = 4, RGB_ALPHA = 6 };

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
    struct inflate inflate;

    /* What comes out of it, for the next row. */
    uint8_t *row, *before; /* each with the type of the filter at the start */
    size_t row_size;
    int y, pass;
    bool has_rows;
    int pass_width, pass_height;
    uint32_t *colours; /* for one row */
    uint32_t *whole;   /* all of it if it is interlaced */
};

static uint32_t read_32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16 | (uint32_t)bytes[2] << 8 | bytes[3];
}

/* --- The compressed data ----------------------------------------------------------- */

/* Get the data of the next part of the file that has some. Returns false if there is none. */
static bool next_part(void *context, const uint8_t **data, size_t *size)
{
    struct png *png = context;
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
    *data = png->at;
    *size = png->left;
    png->at += png->left;
    png->left = 0;
    return true;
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

/* Use a row. Returns false if it makes no sense. */
static bool finish_row(struct png *png)
{
    if (!undo_filter(png))
        return false;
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
    return true;
}

static void read_data(struct png *png)
{
    start_pass(png);
    inflate_start(&png->inflate, next_part, png);
    inflate_skip_zlib_header(&png->inflate);
    while (png->y < png->pass_height &&
           inflate_read(&png->inflate, png->row, png->row_size) == png->row_size &&
           finish_row(png))
        png->has_rows = true;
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
            read_data(png);
            for (int y = 0; y < png->height && png->is_interlaced && png->has_rows; y++)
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
