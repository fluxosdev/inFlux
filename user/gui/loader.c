#include <gui.h>

/* Loading pictures with the help of another process, which is the desktop's program; see
 * picture_send() in user/bin/desktop/picture.c. It sends the pixels through a pipe. */

static size_t size_of(const struct picture_loader *loader)
{
    return (size_t)loader->width * (size_t)loader->height * sizeof(*loader->pixels);
}

/* Without the process, as it is done or not needed any more. */
static void finish(struct picture_loader *loader)
{
    close(loader->file);
    loader->file = -1;
    kill_process(loader->process); /* it could be busy with a large file */
    wait(loader->process, NULL);
}

void picture_load_stop(struct picture_loader *loader)
{
    if (loader->file >= 0)
        finish(loader);
    free(loader->pixels);
    loader->pixels = NULL;
}

void picture_load(struct picture_loader *loader, const char *path, int width, int height)
{
    int output[2];
    char across[16], down[16];
    *loader = (struct picture_loader){ .file = -1, .width = width, .height = height };
    loader->pixels = malloc(size_of(loader));
    if (!loader->pixels)
        return;
    if (pipe(output)) {
        picture_load_stop(loader);
        return;
    }
    snprintf(across, sizeof(across), "%d", width);
    snprintf(down, sizeof(down), "%d", height);
    char *const arguments[] = { "desktop", "--picture", (char *)path, across, down, NULL };
    loader->process = spawn_in_group("/bin/desktop", arguments,
                                     (const int[]){ STDIN, output[1], STDERR }, GROUP_NEW);
    close(output[1]);
    if (loader->process >= 0) {
        loader->file = output[0];
    } else {
        close(output[0]);
        picture_load_stop(loader);
    }
}

bool picture_load_read(struct picture_loader *loader)
{
    uint64_t ready;
    if (loader->file < 0)
        return true;
    /* It can be another file than the one that there was something to read from. */
    if (wait_files(&loader->file, 1, &ready, 0) <= 0)
        return false;
    int64_t count = read(loader->file, (char *)loader->pixels + loader->received,
                         size_of(loader) - loader->received);
    if (count <= 0) {
        picture_load_stop(loader);
        return true;
    }
    loader->received += (size_t)count;
    if (loader->received < size_of(loader))
        return false;
    finish(loader);
    return true;
}
