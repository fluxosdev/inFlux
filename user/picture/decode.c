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
    *picture = (struct decoded){
        .width = width, .height = height, .stored_width = (width + factor - 1) / factor,
        .stored_height = (height + factor - 1) / factor, .factor = factor, .is_opaque = true,
    };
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

/* --- Pictures that move --------------------------------------------------------------- */

#define MAX_CHANGES   (16u << 20) /* in bytes, for all changes of a picture */
#define MAX_STEP      64          /* if not even one out of so many frames can be kept, it stands still */
#define MIN_DELAY     20          /* in milliseconds. Frames that are to be shown shorter than that... */
#define USUAL_DELAY   100         /* ...get this much, as in other browsers. */
#define MAX_DELAY     600000

static void forget_changes(struct sink *sink)
{
    free(sink->changes);
    free(sink->first);
    free(sink->shown);
    sink->changes = NULL;
    sink->first = sink->shown = NULL;
    sink->changes_room = sink->picture.changes_size = 0;
    sink->picture.change_count = 0;
    sink->wants_changes = false;
}

/* Get room for some more bytes. Returns false if there is none. */
static bool need_room(struct sink *sink, size_t size)
{
    size_t used = sink->picture.changes_size;
    if (used + size <= sink->changes_room)
        return true;
    size_t room = sink->changes_room ? sink->changes_room : 0x10000;
    while (room < used + size)
        room *= 2;
    uint8_t *larger = used + size <= MAX_CHANGES ? memory_get(room, true) : NULL;
    if (!larger)
        return false;
    if (used > 0)
        memcpy(larger, sink->changes, used);
    free(sink->changes);
    sink->changes = larger;
    sink->changes_room = room;
    return true;
}

/* The area in which two frames are different. At least one pixel is in it. */
static struct change compare(const struct decoded *picture, const uint32_t *from,
                             const uint32_t *to)
{
    int width = picture->stored_width, height = picture->stored_height;
    int left = width, right = 0, top = height, bottom = 0;
    for (int y = 0; y < height; y++, from += width, to += width) {
        if (memcmp(from, to, (size_t)width * sizeof(uint32_t)) == 0)
            continue;
        int first = 0, end = width;
        while (from[first] == to[first])
            first++;
        while (from[end - 1] == to[end - 1])
            end--;
        left = first < left ? first : left;
        right = end > right ? end : right;
        top = y < top ? y : top;
        bottom = y + 1;
    }
    return bottom ? (struct change){ 0, left, top, right - left, bottom - top }
                  : (struct change){ 0, 0, 0, 1, 1 };
}

/* Add the change from one frame to another. Returns false if there is no room for it. */
static bool add_change(struct sink *sink, const uint32_t *from, const uint32_t *to, int delay)
{
    struct decoded *picture = &sink->picture;
    struct change change = compare(picture, from, to);
    change.delay = delay;
    size_t row = (size_t)change.width * sizeof(uint32_t);
    if (!need_room(sink, sizeof(change) + row * (size_t)change.height))
        return false;
    uint8_t *at = sink->changes + picture->changes_size;
    memcpy(at, &change, sizeof(change));
    at += sizeof(change);
    for (int y = change.y; y < change.y + change.height; y++, at += row)
        memcpy(at, to + (size_t)y * (size_t)picture->stored_width + change.x, row);
    picture->changes_size = (size_t)(at - sink->changes);
    picture->change_count++;
    return true;
}

static const uint8_t *apply_change(const struct decoded *picture, uint32_t *pixels,
                                   const uint8_t *at, int *delay)
{
    struct change change;
    memcpy(&change, at, sizeof(change));
    at += sizeof(change);
    size_t row = (size_t)change.width * sizeof(uint32_t);
    for (int y = change.y; y < change.y + change.height; y++, at += row)
        memcpy(pixels + (size_t)y * (size_t)picture->stored_width + change.x, at, row);
    *delay += change.delay;
    return at;
}

/* There is not enough room, so keep only every second frame of those that we have. */
static bool thin_out(struct sink *sink)
{
    struct decoded *picture = &sink->picture;
    size_t size = (size_t)picture->stored_width * (size_t)picture->stored_height *
                  sizeof(uint32_t);
    uint8_t *before = sink->changes;
    const uint8_t *at = before;
    int count = picture->change_count, delay = 0;
    uint32_t *pixels = count >= 2 && sink->step < MAX_STEP ? memory_get(size, true) : NULL;
    if (!pixels)
        return false;
    memcpy(pixels, sink->first, size);
    memcpy(sink->shown, sink->first, size);
    sink->changes = NULL;
    sink->changes_room = picture->changes_size = 0;
    picture->change_count = 0;
    sink->step *= 2;
    bool is_done = true;
    for (int i = 1; i <= count && is_done; i++) {
        at = apply_change(picture, pixels, at, &delay);
        if (i % 2 != 0)
            continue;
        is_done = add_change(sink, sink->shown, pixels, delay);
        memcpy(sink->shown, pixels, size);
        delay = 0;
    }
    sink->delay += delay;
    free(before);
    free(pixels);
    return is_done;
}

/* Make a frame as large as the picture that is kept. Returns NULL if there is not enough memory. */
static uint32_t *reduce_frame(const struct sink *sink, const uint32_t *pixels)
{
    const struct decoded *picture = &sink->picture;
    size_t count = (size_t)picture->stored_width * (size_t)picture->stored_height;
    size_t sums = (size_t)picture->stored_width * 4 * sizeof(uint32_t);
    struct sink other = { .picture = *picture, .pixels = memory_get(count * sizeof(uint32_t), true),
                          .sums = malloc(sums) };
    if (other.pixels && other.sums) {
        memset(other.sums, 0, sums);
        for (int y = 0; y < picture->height; y++)
            sink_row(&other, pixels + (size_t)y * (size_t)picture->width);
    } else {
        free(other.pixels);
        other.pixels = NULL;
    }
    free(other.sums);
    return other.pixels;
}

bool sink_frame(struct sink *sink, const uint32_t *pixels, int delay)
{
    struct decoded *picture = &sink->picture;
    size_t size = (size_t)picture->stored_width * (size_t)picture->stored_height *
                  sizeof(uint32_t);
    delay = delay < MIN_DELAY ? USUAL_DELAY : delay > MAX_DELAY ? MAX_DELAY : delay;
    if (sink->frame_count == 0) {
        for (int y = 0; y < picture->height; y++)
            sink_row(sink, pixels + (size_t)y * (size_t)picture->width);
        sink->step = 1;
    } else if (sink->frame_count % sink->step == 0 && sink->wants_changes) {
        if (!sink->first) {
            sink->first = memory_get(size, true);
            sink->shown = memory_get(size, true);
            if (sink->first && sink->shown) {
                memcpy(sink->first, sink->pixels, size);
                memcpy(sink->shown, sink->pixels, size);
            }
        }
        uint32_t *frame = sink->first && sink->shown ? reduce_frame(sink, pixels) : NULL;
        bool is_kept = frame;
        while (is_kept && !add_change(sink, sink->shown, frame, sink->delay)) {
            is_kept = thin_out(sink);
            if (is_kept && sink->frame_count % sink->step != 0)
                break; /* this one is left out as well */
        }
        if (is_kept && sink->frame_count % sink->step == 0) {
            for (size_t i = 0; i < size / sizeof(uint32_t) && picture->is_opaque; i++)
                picture->is_opaque = frame[i] >> 24 == 0xFF;
            memcpy(sink->shown, frame, size);
            sink->delay = 0;
        }
        free(frame);
        if (!is_kept)
            forget_changes(sink);
    }
    sink->frame_count++;
    sink->delay += delay;
    if (sink->delay > MAX_DELAY)
        sink->delay = MAX_DELAY;
    return sink->wants_changes;
}

/* Add the way back to the first frame. */
static void finish_changes(struct sink *sink)
{
    bool is_kept = sink->picture.change_count > 0;
    while (is_kept && !add_change(sink, sink->shown, sink->first, sink->delay))
        is_kept = thin_out(sink);
    uint8_t *changes = sink->changes;
    if (is_kept) /* the caller gets this */
        sink->changes = NULL;
    struct decoded picture = sink->picture;
    forget_changes(sink);
    if (is_kept) {
        sink->changes = changes;
        sink->picture = picture;
    }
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
        *picture = (struct decoded){
            .width = picture->height, .height = picture->width, .stored_width = height,
            .stored_height = width, .factor = picture->factor, .is_opaque = picture->is_opaque,
        };
}

/* --- All of it ------------------------------------------------------------------------ */


const char *picture_decode(const uint8_t *data, size_t length, int width, int height,
                           bool wants_changes, struct sink *sink)
{
    static const uint8_t png[] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
    static const uint8_t jpeg[] = { 0xFF, 0xD8, 0xFF };
    *sink = (struct sink){ .picture = { .stored_width = width, .stored_height = height },
                           .wants_changes = wants_changes };
    const char *problem = "It is a picture of an unknown kind.";
    if (length > sizeof(png) && memcmp(data, png, sizeof(png)) == 0)
        problem = png_decode(data, length, sink);
    else if (length > sizeof(jpeg) && memcmp(data, jpeg, sizeof(jpeg)) == 0)
        problem = jpeg_decode(data, length, sink);
    else if (length > 6 && (memcmp(data, "GIF87a", 6) == 0 || memcmp(data, "GIF89a", 6) == 0))
        problem = gif_decode(data, length, sink);
    else if (length > 12 && memcmp(data, "RIFF", 4) == 0 && memcmp(data + 8, "WEBP", 4) == 0)
        problem = webp_decode(data, length, sink);
    else if (svg_is(data, length))
        problem = svg_decode(data, length, sink);
    if (sink->row > 0) { /* a part of it is better than nothing */
        problem = NULL;
        sink->picture.is_opaque &= sink->row >= sink->picture.height;
    }
    if (sink->row > 0 && sink->row % sink->picture.factor != 0 &&
        sink->row < sink->picture.height)
        finish_row(sink, sink->row % sink->picture.factor);
    free(sink->sums);
    sink->sums = NULL;
    finish_changes(sink);
    if (problem) {
        free(sink->pixels);
        sink->pixels = NULL;
    } else {
        turn(sink);
    }
    return problem;
}
