#include "webp.h"

/* Reading WebP files: https://www.rfc-editor.org/rfc/rfc9649. */

struct webp {
    struct sink *sink;
    int width, height;
    uint32_t *canvas; /* for a picture that can move: all of it, with the frames so far */
};

/* A part of the file. */
struct chunk {
    const uint8_t *type, *data;
    size_t length;
};

/* A picture in the file, which can be a frame. */
struct frame {
    struct chunk pixels, opacity; /* the second one can be missing */
    bool is_exact;                /* there is no loss */
    int width, height;
};

static int read_24(const uint8_t *bytes)
{
    return bytes[0] | bytes[1] << 8 | bytes[2] << 16;
}

/* Get the next part, which can be cut off at the end of the file. */
static bool next_chunk(const uint8_t **at, const uint8_t *end, struct chunk *chunk)
{
    size_t left = (size_t)(end - *at);
    if (left < 8)
        return false;
    size_t length = (size_t)read_24(*at + 4) | (size_t)(*at)[7] << 24;
    *chunk = (struct chunk){ *at, *at + 8, length < left - 8 ? length : left - 8 };
    size_t size = length + length % 2;
    *at += 8 + (size < left - 8 ? size : left - 8);
    return true;
}

static bool is_type(const struct chunk *chunk, const char *type)
{
    return memcmp(chunk->type, type, 4) == 0;
}

/* Take a part if it belongs to a frame. Returns whether the frame is complete. */
static bool take_chunk(struct frame *frame, const struct chunk *chunk)
{
    if (is_type(chunk, "ALPH"))
        frame->opacity = *chunk;
    frame->is_exact = is_type(chunk, "VP8L");
    if (!frame->is_exact && !is_type(chunk, "VP8 "))
        return false;
    frame->pixels = *chunk;
    return true;
}

/* --- Opacity ------------------------------------------------------------------- */

/* Each value is the difference to what is around it. */
static void undo_filter(int filter, int width, int height, uint8_t *opacity)
{
    for (int y = 0; y < height && filter; y++) {
        uint8_t *row = opacity + (size_t)y * (size_t)width, *above = y > 0 ? row - width : NULL;
        for (int x = 0; x < width; x++) {
            int guess = 0;
            if (x == 0)
                guess = above ? above[0] : 0;
            else if (filter == 1 || !above)
                guess = row[x - 1];
            else if (filter == 2)
                guess = above[x];
            else
                guess = row[x - 1] + above[x] - above[x - 1];
            guess = guess < 0 ? 0 : guess > 255 ? 255 : guess;
            row[x] = (uint8_t)(row[x] + guess);
        }
    }
}

/* Returns NULL if there is not enough memory. What is missing is opaque. */
static uint8_t *read_opacity(const struct chunk *chunk, int width, int height)
{
    size_t count = (size_t)width * (size_t)height;
    uint8_t *opacity = memory_get(count, true);
    if (!opacity)
        return NULL;
    memset(opacity, 0xFF, count);
    int format = chunk->length > 0 ? chunk->data[0] : 0, rows = 0;
    const uint8_t *data = chunk->data + 1;
    size_t length = chunk->length > 0 ? chunk->length - 1 : 0;
    if ((format & 3) == 0) {
        rows = length / (size_t)width < (size_t)height ? (int)(length / (size_t)width) : height;
        memcpy(opacity, data, (size_t)rows * (size_t)width);
    } else if ((format & 3) == 1) {
        uint32_t *pixels = memory_get(count * sizeof(uint32_t), true);
        if (!pixels) {
            free(opacity);
            return NULL;
        }
        rows = vp8l_decode(data, length, false, width, height, pixels);
        for (size_t i = 0; i < (size_t)rows * (size_t)width; i++)
            opacity[i] = (uint8_t)(pixels[i] >> 8);
        free(pixels);
    }
    undo_filter(format >> 2 & 3, width, rows, opacity);
    return opacity;
}

/* --- Pixels ----------------------------------------------------------------------- */

/* Something that takes a row of a frame, whose colours are already multiplied by the opacity. */
typedef void use_row(struct webp *webp, const struct frame *frame, int y, const uint32_t *row,
                     void *context);

static void multiply(uint32_t *row, int width, const uint8_t *opacity)
{
    for (int x = 0; x < width; x++) {
        uint32_t colour = row[x];
        row[x] = picture_colour(colour >> 16 & 0xFF, colour >> 8 & 0xFF, colour & 0xFF,
                                opacity ? opacity[x] : colour >> 24);
    }
}

static const char *read_exact(struct webp *webp, const struct frame *frame, use_row *use,
                              void *context)
{
    size_t width = (size_t)frame->width;
    uint32_t *pixels = memory_get(width * (size_t)frame->height * sizeof(uint32_t), true);
    if (!pixels) {
        webp->sink->lacks_memory = true;
        return "There is not enough memory for the picture.";
    }
    int rows = vp8l_decode(frame->pixels.data, frame->pixels.length, true, frame->width,
                           frame->height, pixels);
    for (int y = 0; y < rows; y++) {
        multiply(pixels + (size_t)y * width, frame->width, NULL);
        use(webp, frame, y, pixels + (size_t)y * width, context);
    }
    free(pixels);
    return rows > 0 ? NULL : "The file is broken.";
}

static const char *read_lossy(struct webp *webp, const struct frame *frame, use_row *use,
                              void *context)
{
    struct vp8_picture picture;
    const char *problem = vp8_decode(frame->pixels.data, frame->pixels.length, &picture,
                                     &webp->sink->lacks_memory);
    uint8_t *opacity = NULL;
    uint32_t *row = NULL;
    if (!problem) {
        row = malloc((size_t)frame->width * sizeof(uint32_t));
        if (frame->opacity.data)
            opacity = read_opacity(&frame->opacity, frame->width, frame->height);
        if (!row || (frame->opacity.data && !opacity)) {
            webp->sink->lacks_memory = true;
            problem = "There is not enough memory for the picture.";
        }
    }
    for (int y = 0; !problem && y < picture.rows; y++) {
        vp8_row(&picture, y, row);
        if (opacity)
            multiply(row, frame->width, opacity + (size_t)y * (size_t)frame->width);
        use(webp, frame, y, row, context);
    }
    free(row);
    free(opacity);
    free(picture.memory);
    return problem;
}

/* Find out the size, which is in the picture itself. */
static bool read_size(struct frame *frame)
{
    const uint8_t *data = frame->pixels.data;
    size_t length = frame->pixels.length;
    if (frame->is_exact)
        return vp8l_size(data, length, &frame->width, &frame->height);
    if (length < 10)
        return false;
    frame->width = (data[6] | data[7] << 8) & 0x3FFF;
    frame->height = (data[8] | data[9] << 8) & 0x3FFF;
    return frame->width > 0 && frame->height > 0;
}

static const char *read_frame(struct webp *webp, const struct frame *frame, use_row *use,
                              void *context)
{
    return frame->is_exact ? read_exact(webp, frame, use, context)
                           : read_lossy(webp, frame, use, context);
}

/* --- Pictures that move -------------------------------------------------------------- */

/* Where a frame goes. */
struct placement {
    int x, y;
    bool is_blended; /* what was there before can be seen through it */
};

static void draw_row(struct webp *webp, const struct frame *frame, int y, const uint32_t *row,
                     void *context)
{
    const struct placement *placement = context;
    uint32_t *target = webp->canvas + (size_t)(placement->y + y) * (size_t)webp->width +
                       placement->x;
    for (int x = 0; x < frame->width; x++) {
        uint32_t left = 0xFF - (row[x] >> 24), result = row[x];
        for (int i = 0; i < 32 && placement->is_blended && left > 0; i += 8)
            result += ((target[x] >> i & 0xFF) * left + 127) / 255 << i;
        target[x] = result;
    }
}

/* Read a frame with the information that it starts with. Returns false if there is none. */
static bool read_moving_frame(struct webp *webp, const struct chunk *chunk)
{
    const uint8_t *data = chunk->data, *at = data + 16, *end = data + chunk->length;
    if (chunk->length < 16)
        return true;
    struct placement placement = { 2 * read_24(data), 2 * read_24(data + 3), !(data[15] & 2) };
    struct frame frame = { 0 };
    struct chunk part;
    bool is_there = false;
    while (!is_there && next_chunk(&at, end, &part))
        is_there = take_chunk(&frame, &part);
    if (!is_there || !read_size(&frame) || placement.x + frame.width > webp->width ||
        placement.y + frame.height > webp->height ||
        read_frame(webp, &frame, draw_row, &placement))
        return false;
    bool is_last = !sink_frame(webp->sink, webp->canvas, read_24(data + 12));
    for (int y = 0; y < frame.height && data[15] & 1; y++) /* it does not stay for the next one */
        memset(webp->canvas + (size_t)(placement.y + y) * (size_t)webp->width + placement.x, 0,
               (size_t)frame.width * sizeof(uint32_t));
    return !is_last;
}

static const char *read_moving(struct webp *webp, const uint8_t *at, const uint8_t *end)
{
    size_t size = (size_t)webp->width * (size_t)webp->height * sizeof(uint32_t);
    if (!sink_start(webp->sink, webp->width, webp->height))
        return "The picture is too large.";
    webp->canvas = memory_get(size, true);
    if (!webp->canvas) {
        webp->sink->lacks_memory = true;
        return "There is not enough memory for the picture.";
    }
    memset(webp->canvas, 0, size);
    struct chunk chunk;
    while (next_chunk(&at, end, &chunk)) {
        if (is_type(&chunk, "ANIM") && chunk.length >= 6)
            webp->sink->picture.rounds = chunk.data[4] | chunk.data[5] << 8;
        else if (is_type(&chunk, "ANMF") && !read_moving_frame(webp, &chunk))
            break;
    }
    return webp->sink->frame_count > 0 ? NULL : "The file is broken.";
}

/* --- All of it ------------------------------------------------------------------------- */

static void send_row(struct webp *webp, const struct frame *frame, int y, const uint32_t *row,
                     void *context)
{
    (void)frame, (void)y, (void)context;
    sink_row(webp->sink, row);
}

const char *webp_decode(const uint8_t *data, size_t length, struct sink *sink)
{
    const uint8_t *at = data + 12, *end = data + length;
    struct webp webp = { .sink = sink };
    struct chunk chunk;
    struct frame frame = { 0 };
    while (next_chunk(&at, end, &chunk)) {
        if (is_type(&chunk, "VP8X") && chunk.length >= 10 && chunk.data[0] & 2) {
            webp.width = read_24(chunk.data + 4) + 1;
            webp.height = read_24(chunk.data + 7) + 1;
            const char *problem = read_moving(&webp, at, end);
            free(webp.canvas);
            return problem;
        }
        if (!take_chunk(&frame, &chunk))
            continue;
        if (!read_size(&frame))
            break;
        if (!sink_start(sink, frame.width, frame.height))
            return "The picture is too large.";
        return read_frame(&webp, &frame, send_row, NULL);
    }
    return "The file is broken.";
}
