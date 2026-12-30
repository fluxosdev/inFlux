#include "desktop.h"

/*
 * Most icons are from the Tango project; see /usr/share/icons/README. They are in the format PAM: a
 * few lines of text that end with ENDHDR, and then red, green, blue and opacity of every pixel, one
 * byte each.
 */

#define DIRECTORY "/usr/share/icons"
#define MAX_SIZE  48

static const char *const file_names[ICON_COUNT] = {
    [ICON_TERMINAL] = "utilities-terminal",
    [ICON_FILES] = "system-file-manager",
    [ICON_SHUT_DOWN] = "system-shutdown",
    [ICON_RESTART] = "view-refresh",
    [ICON_BACK] = "go-previous",
    [ICON_UP] = "go-up",
    [ICON_HOME] = "go-home",
    [ICON_NEW_FOLDER] = "folder-new",
    [ICON_CUT] = "edit-cut",
    [ICON_COPY] = "edit-copy",
    [ICON_PASTE] = "edit-paste",
    [ICON_DELETE] = "edit-delete",
    [ICON_RENAME] = "accessories-text-editor",
    [ICON_OPEN] = "document-open",
    [ICON_FOLDER] = "folder",
    [ICON_DISK] = "drive-harddisk",
    [ICON_PROGRAM] = "application-x-executable",
    [ICON_SCRIPT] = "text-x-script",
    [ICON_TEXT] = "text-x-generic",
    [ICON_WARNING] = "dialog-warning",
    [ICON_ERROR] = "dialog-error",
    [ICON_LOGO] = "influx-logo",
};

static const int sizes[ICON_SIZES] = { 16, 24, 32, 48 };

/* NULL if there is no such file, as not all icons are there in all sizes. */
static uint8_t *icons[ICON_COUNT][ICON_SIZES];

static uint8_t *load(const char *name, int size)
{
    static uint8_t file[MAX_SIZE * MAX_SIZE * 4 + 256];
    char path[PATH_MAX], header[128];
    snprintf(path, sizeof(path), DIRECTORY "/%d/%s.pam", size, name);
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return NULL;
    size_t length = 0;
    for (int64_t count; length < sizeof(file) &&
                        (count = read(fd, file + length, sizeof(file) - length)) > 0;)
        length += (size_t)count;
    close(fd);

    size_t header_length = (size_t)snprintf(
        header, sizeof(header),
        "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", size, size);
    size_t pixels = (size_t)size * (size_t)size * 4;
    if (length != header_length + pixels || memcmp(file, header, header_length) != 0) {
        fdprintf(STDERR, "desktop: %s is not a usable icon\n", path);
        return NULL;
    }
    uint8_t *icon = malloc(pixels);
    if (icon)
        memcpy(icon, file + header_length, pixels);
    return icon;
}

void icons_load(void)
{
    for (int name = 0; name < ICON_COUNT; name++) {
        for (int size = 0; size < ICON_SIZES; size++)
            icons[name][size] = load(file_names[name], sizes[size]);
    }
}

void draw_icon(enum icon_name name, enum icon_size size, int x, int y, bool enabled)
{
    if (name >= ICON_COUNT || !icons[name][size])
        return;
    draw_image(icons[name][size], sizes[size], x, y, enabled);
}
