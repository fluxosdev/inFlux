#include <picture_file.h>

#include "desktop.h"

/* The process that loads a picture for picture_load(). It reads the file, makes the picture exactly
 * as large as it is wanted, and writes the pixels to its output. */

#define MAX_FILE_SIZE (16u << 20)

static uint8_t *read_picture(const char *path, size_t *length)
{
    struct file_status status;
    if (stat(path, &status) || status.type == INODE_DIRECTORY || status.size == 0 ||
        status.size > MAX_FILE_SIZE)
        return NULL;
    int fd = open(path, O_RDONLY);
    uint8_t *data = fd >= 0 ? memory_get(status.size, true) : NULL;
    int64_t count = 1;
    for (*length = 0; data && *length < status.size && count > 0; *length += (size_t)count) {
        count = read(fd, data + *length, status.size - *length);
        if (count < 0)
            count = 0;
    }
    if (fd >= 0)
        close(fd);
    return data;
}

/* The smallest area in the proportions of the picture that covers the given size, in its middle. */
static struct area cover(const struct decoded *picture, int across, int down)
{
    int64_t picture_width = picture->width, picture_height = picture->height;
    struct area area = { 0, 0, across, down };
    if (picture_width * down > picture_height * across)
        area.width = (int)((picture_width * down + picture_height / 2) / picture_height);
    else
        area.height = (int)((picture_height * across + picture_width / 2) / picture_width);
    area.x = (across - area.width) / 2;
    area.y = (down - area.height) / 2;
    return area;
}

static int parse_size(const char *text)
{
    int size = 0;
    for (; *text >= '0' && *text <= '9' && size <= MAX_DISPLAY_SIZE; text++)
        size = size * 10 + (*text - '0');
    return *text || size > MAX_DISPLAY_SIZE ? 0 : size;
}

int picture_send(const char *path, const char *across, const char *down)
{
    struct sink sink;
    size_t length;
    int width = parse_size(across), height = parse_size(down);
    size_t size = (size_t)width * (size_t)height * sizeof(uint32_t);
    if (size == 0)
        return 1;
    uint8_t *data = read_picture(path, &length);
    if (!data || picture_decode(data, length, width, height, false, &sink))
        return 1;
    struct area area = cover(&sink.picture, width, height);
    if (sink.picture.is_drawing) { /* now that we know its proportions, it can be had just right */
        free(sink.pixels);
        if (picture_decode(data, length, area.width, area.height, false, &sink))
            return 1;
    }
    free(data);
    uint32_t *result = memory_get(size, true);
    if (!result)
        return 1;
    memset(result, 0, size); /* for what is transparent */
    draw_on(result, width, height);
    draw_picture(sink.pixels, sink.picture.stored_width, sink.picture.stored_height,
                 area, sink.picture.is_opaque);
    return write_all(STDOUT, result, size) ? 1 : 0;
}
