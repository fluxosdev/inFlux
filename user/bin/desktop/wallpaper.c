#include "desktop.h"

/*
 * The picture behind the windows. Another process makes it as large as the screen, so that the
 * desktop does not have to wait. Until it is there, or if that fails, there is just the colour of
 * the background, or the wallpaper from before if that has the right size.
 */

static uint32_t *pixels; /* or NULL if there is no wallpaper */
static int width, height;
static struct picture_loader loader = { .file = -1 };
static struct screen_layer layer;

static struct area whole_screen(void)
{
    return (struct area){ 0, 0, screen_width, screen_height };
}

/* What has been loaded last, or is just being loaded. */
static struct {
    char path[PATH_MAX]; /* empty if there is nothing */
    int width, height;
    uint64_t id, version; /* of the file */
} wanted;

static void forget(void)
{
    free(pixels);
    pixels = NULL;
}

void wallpaper_configure(const char *path)
{
    struct file_status status;
    bool is_there = path && stat(path, &status) == 0;
    if (is_there && strcmp(path, wanted.path) == 0 && wanted.width == screen_width &&
        wanted.height == screen_height && wanted.id == status.id &&
        wanted.version == status.version)
        return;
    picture_load_stop(&loader);
    if (!is_there || width != screen_width || height != screen_height)
        forget();
    wanted.path[0] = '\0';
    if (!is_there)
        return;
    snprintf(wanted.path, sizeof(wanted.path), "%s", path);
    wanted.width = screen_width;
    wanted.height = screen_height;
    wanted.id = status.id;
    wanted.version = status.version;
    picture_load(&loader, path, screen_width, screen_height);
    if (loader.file < 0) {
        forget();
        wanted.path[0] = '\0'; /* so that it is tried again */
    }
}

int wallpaper_file(void)
{
    return loader.file;
}

void wallpaper_read(void)
{
    if (!picture_load_read(&loader))
        return;
    forget();
    pixels = loader.pixels;
    width = loader.width;
    height = loader.height;
    loader.pixels = NULL;
    if (!pixels)
        wanted.path[0] = '\0';
    layer_changed(&layer, whole_screen(), whole_screen());
}

void wallpaper_draw(struct area area)
{
    draw_within(area, 0, 0);
    if (pixels)
        draw_pixels(pixels, width, height);
    else
        fill(area.x, area.y, area.width, area.height, background);
}

static void draw_layer(const void *unused, struct area area)
{
    (void)unused;
    wallpaper_draw(area);
}

void wallpaper_show(void)
{
    layer_show(&layer, whole_screen(), draw_layer, NULL);
}
