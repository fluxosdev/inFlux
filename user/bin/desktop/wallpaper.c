#include <picture_file.h>

#include "desktop.h"

/*
 * The picture behind the windows. Another process reads the file and makes the picture as large as
 * the screen, so that the desktop does not have to wait, and then sends its pixels through a pipe.
 * Until all of them are there, or if that fails, there is just the colour of the background.
 */

#define WALLPAPER     "/usr/share/wallpapers/bamboo.jpg"
#define MAX_FILE_SIZE (16u << 20)

static uint32_t *pixels; /* as many as on the screen, or NULL */
static int width, height;
static size_t received; /* in bytes */
static int source = -1; /* where the rest comes from, or -1 if there is no more */

/* --- In the desktop -------------------------------------------------------- */

static size_t total_size(void)
{
    return (size_t)width * (size_t)height * sizeof(*pixels);
}

static void stop_loading(void)
{
    if (source >= 0)
        close(source); /* the process ends when it cannot write any more */
    source = -1;
}

static void forget(void)
{
    stop_loading();
    free(pixels);
    pixels = NULL;
    received = 0;
}

void wallpaper_configure(bool wanted)
{
    if (!wanted) {
        forget();
        return;
    }
    if (pixels && width == screen_width && height == screen_height)
        return;
    forget();
    width = screen_width;
    height = screen_height;

    int output[2];
    if (pipe(output))
        return;
    char across[16], down[16];
    snprintf(across, sizeof(across), "%d", width);
    snprintf(down, sizeof(down), "%d", height);
    char *const arguments[] = { "desktop", "--wallpaper", across, down, NULL };
    int process = spawn_in_group("/bin/desktop", arguments,
                                 (const int[]){ STDIN, output[1], STDERR }, GROUP_NEW);
    close(output[1]);
    source = output[0];
    pixels = process >= 0 ? malloc(total_size()) : NULL;
    if (!pixels)
        forget();
}

int wallpaper_file(void)
{
    return source;
}

void wallpaper_read(void)
{
    int64_t count = read(source, (char *)pixels + received, total_size() - received);
    if (count <= 0) {
        forget();
        return;
    }
    received += (size_t)count;
    if (received < total_size())
        return;
    stop_loading();
    draw_later((struct area){ 0, 0, width, height });
}

void wallpaper_draw(struct area area)
{
    draw_within(area, 0, 0);
    if (pixels && received == total_size())
        draw_pixels(pixels, width, height);
    else
        fill(area.x, area.y, area.width, area.height, background);
}

/* --- In the other process -------------------------------------------------- */

static uint8_t *read_wallpaper(size_t *length)
{
    struct file_status status;
    if (stat(WALLPAPER, &status) || status.type == INODE_DIRECTORY || status.size == 0 ||
        status.size > MAX_FILE_SIZE)
        return NULL;
    int fd = open(WALLPAPER, O_RDONLY);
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

/* The smallest area in the proportions of the picture that covers the screen, in its middle. */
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

int wallpaper_send(const char *across, const char *down)
{
    struct sink sink;
    size_t length;
    width = parse_size(across);
    height = parse_size(down);
    if (width == 0 || height == 0)
        return 1;
    uint8_t *data = read_wallpaper(&length);
    if (!data || picture_decode(data, length, width, height, &sink))
        return 1;
    free(data);
    uint32_t *result = memory_get(total_size(), true);
    if (!result)
        return 1;
    memset(result, 0, total_size()); /* for what is transparent */
    draw_on(result, width, height);
    draw_picture(sink.pixels, sink.picture.stored_width, sink.picture.stored_height,
                 cover(&sink.picture, width, height), sink.picture.is_opaque);
    return write_all(STDOUT, result, total_size()) ? 1 : 0;
}
