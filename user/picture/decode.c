#include <picture_file.h>

/* What the readers of picture files have in common. This is done by the process that gets the file,
 * so that the window does not stand still, and a broken file can do no harm. */

#define MAX_SIDE 30000 /* in pixels */

bool sink_start(struct sink *sink, int width, int height)
{
    struct decoded *picture = &sink->picture;
    if (width <= 0 || height <= 0 || width > MAX_SIDE || height > MAX_SIDE)
        return false;
    /* `factor` has been set to how much smaller it can be, see below. */
    int wanted_width = picture->stored_width, wanted_height = picture->stored_height;
    if (sink->orientation >= 5) { /* the sides change places at the end */
        wanted_width = picture->stored_height;
        wanted_height = picture->stored_width;
    }
    int across = wanted_width > 0 ? width / wanted_width : 0;
    int down = wanted_height > 0 ? height / wanted_height : 0;
    int factor = !across || !down ? 1 : across < down ? across : down;
    while (((int64_t)width / factor + 1) * (height / factor + 1) > MAX_PIXELS)
        factor++;
    *picture = (struct decoded){ width, height, (width + factor - 1) / factor,
                                 (height + factor - 1) / factor, factor, true };
    size_t row = (size_t)picture->stored_width, count = row * (size_t)picture->stored_height;
    sink->pixels = memory_get(count * sizeof(uint32_t), true);
    sink->sums = malloc(row * 4 * sizeof(uint32_t));
    if (!sink->pixels || !sink->sums) {
        sink->lacks_memory = true;
        return false;
    }
    memset(sink->pixels, 0, count * sizeof(uint32_t));
    memset(sink->sums, 0, row * 4 * sizeof(uint32_t));
    return true;
}

/* Write a row for which all sums are there. */
static void finish_row(struct sink *sink, int rows)
{
    const struct decoded *picture = &sink->picture;
    int factor = picture->factor;
    uint32_t *target = sink->pixels + (size_t)((sink->row - 1) / factor) *
                                          (size_t)picture->stored_width;
    for (int x = 0; x < picture->stored_width; x++) {
        uint32_t *sums = sink->sums + 4 * x, result = 0;
        int columns = picture->width - x * factor;
        uint32_t count = (uint32_t)(rows * (columns < factor ? columns : factor));
        for (int c = 0; c < 4; c++) {
            result |= (sums[c] + count / 2) / count << (8 * c);
            sums[c] = 0;
        }
        target[x] = result;
    }
}

void sink_row(struct sink *sink, const uint32_t *row)
{
    struct decoded *picture = &sink->picture;
    int width = picture->width, factor = picture->factor;
    if (sink->row >= picture->height)
        return;
    uint32_t all = 0xFF000000;
    for (int x = 0; x < width; x++)
        all &= row[x];
    picture->is_opaque &= all >> 24 == 0xFF;
    if (factor == 1) {
        memcpy(sink->pixels + (size_t)sink->row * (size_t)width, row,
               (size_t)width * sizeof(uint32_t));
        sink->row++;
        return;
    }
    uint32_t *sums = sink->sums;
    for (int x = 0; x < width; sums += 4) {
        for (int end = x + factor; x < end && x < width; x++) {
            for (int c = 0; c < 4; c++)
                sums[c] += row[x] >> (8 * c) & 0xFF;
        }
    }
    sink->row++;
    if (sink->row % factor == 0 || sink->row == picture->height)
        finish_row(sink, (sink->row - 1) % factor + 1);
}

/* Turn it around, as the camera has not been held straight. */
static void turn(struct sink *sink)
{
    struct decoded *picture = &sink->picture;
    int orientation = sink->orientation;
    int width = picture->stored_width, height = picture->stored_height;
    bool is_turned = orientation >= 5;
    size_t count = (size_t)width * (size_t)height;
    uint32_t *pixels = orientation > 1 && orientation <= 8
                           ? memory_get(count * sizeof(uint32_t), true) : NULL;
    if (!pixels)
        return;
    bool from_right = orientation == 2 || orientation == 3 || orientation == 7 || orientation == 8;
    bool from_bottom = orientation == 3 || orientation == 4 || orientation == 6 ||
                       orientation == 7;
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            /* Where this pixel goes. */
            int across = from_right ? width - 1 - x : x, down = from_bottom ? height - 1 - y : y;
            size_t target = is_turned ? (size_t)across * (size_t)height + (size_t)down
                                      : (size_t)down * (size_t)width + (size_t)across;
            pixels[target] = sink->pixels[(size_t)y * (size_t)width + (size_t)x];
        }
    }
    free(sink->pixels);
    sink->pixels = pixels;
    if (is_turned)
        *picture = (struct decoded){ picture->height, picture->width, height, width,
                                     picture->factor, picture->is_opaque };
}

const char *picture_decode(const uint8_t *data, size_t length, int width, int height,
                           struct sink *sink)
{
    static const uint8_t png[] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
    static const uint8_t jpeg[] = { 0xFF, 0xD8, 0xFF };
    *sink = (struct sink){ .picture = { .stored_width = width, .stored_height = height } };
    const char *problem = "It is neither a PNG nor a JPEG file.";
    if (length > sizeof(png) && memcmp(data, png, sizeof(png)) == 0)
        problem = png_decode(data, length, sink);
    else if (length > sizeof(jpeg) && memcmp(data, jpeg, sizeof(jpeg)) == 0)
        problem = jpeg_decode(data, length, sink);
    if (sink->row > 0) { /* a part of it is better than nothing */
        problem = NULL;
        sink->picture.is_opaque &= sink->row >= sink->picture.height;
    }
    if (sink->row > 0 && sink->row % sink->picture.factor != 0 &&
        sink->row < sink->picture.height)
        finish_row(sink, sink->row % sink->picture.factor);
    free(sink->sums);
    sink->sums = NULL;
    if (problem) {
        free(sink->pixels);
        sink->pixels = NULL;
    } else {
        turn(sink);
    }
    return problem;
}
