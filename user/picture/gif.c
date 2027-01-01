#include <picture_file.h>

/* Reading GIF files: https://www.w3.org/Graphics/GIF/spec-gif89a.txt. */

#define MAX_BITS  12
#define MAX_CODES (1 << MAX_BITS)

/* What to do with a frame before the next one is drawn. */
enum disposal { KEEP = 1, CLEAR = 2, RESTORE = 3 };

struct gif {
    const uint8_t *at, *end;
    struct sink *sink;
    int width, height;
    uint32_t *canvas; /* all of it, with the frames so far */
    uint32_t *kept;   /* what was there before the last frame, for RESTORE */
    uint32_t common[256], own[256]; /* the colours for all frames, and for this one */

    /* From the block before a frame. */
    enum disposal disposal;
    int delay;       /* in milliseconds */
    int transparent; /* this colour, or -1 */

    /* The frame itself. */
    int x, y, frame_width, frame_height;
    bool is_interlaced;
    const uint32_t *colours;
    int column, row, pass; /* where the next pixel goes */

    /* The compressed data, which is in blocks of up to 255 bytes. */
    size_t left; /* of the current one */
    uint32_t bits;
    int bit_count;

    /* For each code, the one without its last pixel, that pixel, and the number of pixels. */
    uint16_t before[MAX_CODES], length[MAX_CODES];
    uint8_t last[MAX_CODES];
    uint8_t pixels[MAX_CODES];
};

static int read_16(const uint8_t *bytes)
{
    return bytes[0] | bytes[1] << 8;
}

/* --- Pixels ------------------------------------------------------------------ */

/* An interlaced frame has each eighth row at first, and the others in between later. */
static const struct {
    uint8_t start, step;
} passes[] = { { 0, 8 }, { 4, 8 }, { 2, 4 }, { 1, 2 } };

static void next_row(struct gif *gif)
{
    gif->column = 0;
    gif->row += gif->is_interlaced ? passes[gif->pass].step : 1;
    while (gif->is_interlaced && gif->row >= gif->frame_height && gif->pass < 3)
        gif->row = passes[++gif->pass].start;
}

/* Returns false if the frame is complete. */
static bool put_pixels(struct gif *gif, const uint8_t *pixels, int count)
{
    while (count > 0 && gif->row < gif->frame_height) {
        int part = gif->frame_width - gif->column;
        part = part < count ? part : count;
        int x = gif->x + gif->column, y = gif->y + gif->row;
        int shown = y < gif->height ? gif->width - x : 0; /* it can be outside of the picture */
        uint32_t *target = shown > 0 ? gif->canvas + (size_t)y * (size_t)gif->width + x : NULL;
        for (int i = 0; i < part && i < shown; i++) {
            if (pixels[i] != gif->transparent)
                target[i] = gif->colours[pixels[i]];
        }
        pixels += part;
        count -= part;
        gif->column += part;
        if (gif->column == gif->frame_width)
            next_row(gif);
    }
    return gif->row < gif->frame_height;
}

/* --- The compressed data ------------------------------------------------------- */

/* Get a code. Returns -1 at the end. */
static int read_code(struct gif *gif, int size)
{
    while (gif->bit_count < size) {
        if (gif->left == 0) {
            if (gif->at >= gif->end || *gif->at == 0)
                return -1;
            gif->left = *gif->at++;
        }
        if (gif->at >= gif->end)
            return -1;
        gif->bits |= (uint32_t)*gif->at++ << gif->bit_count;
        gif->left--;
        gif->bit_count += 8;
    }
    int code = (int)(gif->bits & ((1u << size) - 1));
    gif->bits >>= size;
    gif->bit_count -= size;
    return code;
}

/* Read the pixels of a frame, as far as they are there. */
static void read_pixels(struct gif *gif, int first_size)
{
    const int clear = 1 << first_size, end = clear + 1;
    int size = first_size + 1, count = end + 1, previous = -1;
    for (int i = 0; i < clear; i++) {
        gif->last[i] = (uint8_t)i;
        gif->length[i] = 1;
    }
    gif->bits = 0;
    gif->bit_count = 0;
    gif->left = 0;
    for (;;) {
        int code = read_code(gif, size);
        if (code < 0 || code == end)
            return;
        if (code == clear) {
            size = first_size + 1;
            count = end + 1;
            previous = -1;
            continue;
        }
        /* It can be the one that is only made now: the last one, and its first pixel again. */
        bool is_new = previous >= 0 && code == count && count < MAX_CODES;
        if (code >= count && !is_new)
            return;
        int source = is_new ? previous : code;
        int length = gif->length[source];
        for (int i = length - 1, c = source; i >= 0; i--, c = gif->before[c])
            gif->pixels[i] = gif->last[c];
        if (is_new && length < MAX_CODES)
            gif->pixels[length++] = gif->pixels[0];
        if (previous >= 0 && count < MAX_CODES) {
            gif->before[count] = (uint16_t)previous;
            gif->last[count] = gif->pixels[0];
            gif->length[count] = (uint16_t)(gif->length[previous] + 1);
            count++;
            if (count == 1 << size && size < MAX_BITS)
                size++;
        }
        previous = code;
        if (!put_pixels(gif, gif->pixels, length))
            return;
    }
}

/* Go to the end of a list of blocks. */
static void skip_blocks(struct gif *gif)
{
    while (gif->at < gif->end && *gif->at) {
        size_t size = 1u + *gif->at, left = (size_t)(gif->end - gif->at);
        gif->at += size < left ? size : left;
    }
    if (gif->at < gif->end)
        gif->at++;
}

/* --- The file ------------------------------------------------------------------- */

/* Read a list of colours. The others are black. */
static void read_colours(struct gif *gif, uint32_t colours[256], int flags)
{
    int count = flags & 0x80 ? 2 << (flags & 7) : 0;
    for (int i = 0; i < 256; i++) {
        colours[i] = 0xFF000000;
        if (i < count && gif->end - gif->at >= 3) {
            colours[i] = picture_colour(gif->at[0], gif->at[1], gif->at[2], 0xFF);
            gif->at += 3;
        }
    }
}

static void read_extension(struct gif *gif)
{
    size_t left = (size_t)(gif->end - gif->at);
    const uint8_t *data = gif->at + 2;
    if (left >= 7 && gif->at[0] == 0xF9 && gif->at[1] >= 4) {
        gif->disposal = (enum disposal)(data[0] >> 2 & 7);
        gif->delay = read_16(data + 1) * 10;
        gif->transparent = data[0] & 1 ? data[3] : -1;
    } else if (left >= 17 && gif->at[0] == 0xFF && gif->at[1] == 11 && data[11] >= 3 &&
               data[12] == 1 && (memcmp(data, "NETSCAPE2.0", 11) == 0 ||
                                 memcmp(data, "ANIMEXTS1.0", 11) == 0)) {
        int again = read_16(data + 13);
        gif->sink->picture.rounds = again ? again + 1 : 0;
    }
    if (left > 0)
        gif->at++;
    skip_blocks(gif);
}

/* Get the memory, now that the size of the first frame is known. Some files name a picture that is
 * too small for that. */
static const char *start(struct gif *gif, int right, int bottom)
{
    gif->width = gif->width > right ? gif->width : right;
    gif->height = gif->height > bottom ? gif->height : bottom;
    int rounds = gif->sink->picture.rounds;
    if (!sink_start(gif->sink, gif->width, gif->height))
        return "The picture is too large.";
    gif->sink->picture.rounds = rounds;
    size_t size = (size_t)gif->width * (size_t)gif->height * sizeof(uint32_t);
    gif->canvas = memory_get(size, true);
    if (!gif->canvas) {
        gif->sink->lacks_memory = true;
        return "There is not enough memory for the picture.";
    }
    memset(gif->canvas, 0, size);
    return NULL;
}

static void clear_frame(struct gif *gif)
{
    int width = gif->width - gif->x;
    width = width < gif->frame_width ? width : gif->frame_width;
    for (int y = gif->y; y < gif->y + gif->frame_height && y < gif->height && width > 0; y++)
        memset(gif->canvas + (size_t)y * (size_t)gif->width + gif->x, 0,
               (size_t)width * sizeof(uint32_t));
}

/* Returns NULL, or why this has to end. That is no problem if there was a frame before. */
static const char *read_frame(struct gif *gif)
{
    static const char broken[] = "The file is broken.";
    if (gif->end - gif->at < 9)
        return broken;
    gif->x = read_16(gif->at);
    gif->y = read_16(gif->at + 2);
    gif->frame_width = read_16(gif->at + 4);
    gif->frame_height = read_16(gif->at + 6);
    int flags = gif->at[8];
    gif->at += 9;
    if (!gif->canvas) {
        const char *problem = start(gif, gif->x + gif->frame_width, gif->y + gif->frame_height);
        if (problem)
            return problem;
    }
    if (flags & 0x80)
        read_colours(gif, gif->own, flags);
    if (gif->at >= gif->end)
        return broken;
    int first_size = *gif->at++;
    if (first_size < 1 || first_size > 8)
        return broken;
    size_t size = (size_t)gif->width * (size_t)gif->height * sizeof(uint32_t);
    if (gif->disposal == RESTORE && gif->sink->wants_changes) {
        if (!gif->kept)
            gif->kept = memory_get(size, true);
        if (gif->kept)
            memcpy(gif->kept, gif->canvas, size);
    }

    gif->is_interlaced = flags & 0x40;
    gif->colours = flags & 0x80 ? gif->own : gif->common;
    gif->column = gif->row = gif->pass = 0;
    if (gif->frame_width > 0)
        read_pixels(gif, first_size);
    gif->at += gif->left < (size_t)(gif->end - gif->at) ? gif->left : (size_t)(gif->end - gif->at);
    skip_blocks(gif);
    if (!sink_frame(gif->sink, gif->canvas, gif->delay))
        return "";
    if (gif->disposal == CLEAR)
        clear_frame(gif);
    else if (gif->disposal == RESTORE && gif->kept)
        memcpy(gif->canvas, gif->kept, size);
    gif->disposal = KEEP;
    gif->delay = 0;
    gif->transparent = -1;
    return NULL;
}

static const char *read_file(struct gif *gif)
{
    if (gif->end - gif->at < 7)
        return "The file is broken.";
    gif->width = read_16(gif->at);
    gif->height = read_16(gif->at + 2);
    int flags = gif->at[4];
    gif->at += 7;
    read_colours(gif, gif->common, flags);
    gif->sink->picture.rounds = 1;
    const char *problem = NULL;
    while (!problem && gif->at < gif->end) {
        uint8_t type = *gif->at++;
        if (type == 0x2C)
            problem = read_frame(gif);
        else if (type == 0x21)
            read_extension(gif);
        else if (type == 0x3B)
            break;
    }
    return gif->sink->frame_count > 0 ? NULL : problem ? problem : "The file is broken.";
}

const char *gif_decode(const uint8_t *data, size_t length, struct sink *sink)
{
    static struct gif gif; /* there is not enough room for it on the stack */
    memset(&gif, 0, sizeof(gif));
    gif.at = data + 6;
    gif.end = data + length;
    gif.sink = sink;
    gif.transparent = -1;
    const char *problem = read_file(&gif);
    free(gif.canvas);
    free(gif.kept);
    return problem;
}
