#include <display.h>
#include <preferences.h>

#define PREFERENCES "/etc/display.conf"

/* With a scale above 1, there has to be room for that much. */
#define MIN_WIDTH  640
#define MIN_HEIGHT 480

void load_display_preferences(struct display_preferences *preferences)
{
    char text[PREFERENCES_SIZE];
    uint32_t scale = 1, wallpaper = 1, antialiasing = 1, tint = TINT_GREY;
    *preferences = (struct display_preferences){ .background = USUAL_BACKGROUND,
                                                  .selection = USUAL_SELECTION,
                                                  .wallpaper = USUAL_WALLPAPER };
    load_preferences(PREFERENCES, text);
    take_preferred_mode(text, "resolution", &preferences->mode);
    take_preferred_mode(text, "trial", &preferences->trial);
    take_preferred_colour(text, "background", &preferences->background);
    take_preferred_colour(text, "selection", &preferences->selection);
    take_preference(text, "scale", MAX_DISPLAY_SCALE, &scale);
    take_preference(text, "wallpaper", 1, &wallpaper);
    take_preference(text, "antialiasing", 1, &antialiasing);
    take_preference(text, "tint", TINT_COUNT - 1, &tint);
    take_preferred_path(text, "picture", preferences->wallpaper);
    preferences->has_wallpaper = wallpaper;
    preferences->antialiasing = antialiasing;
    preferences->tint = (uint8_t)tint;
    preferences->scale = scale > 0 ? (int)scale : 1;
}

/* Add a line with a resolution to the text, unless there is none. */
static void add_mode(char text[PREFERENCES_SIZE], const char *name, struct display_mode mode)
{
    size_t length = strlen(text);
    if (is_mode(mode))
        snprintf(text + length, PREFERENCES_SIZE - length, "%s=%dx%d\n", name, mode.width,
                 mode.height);
}

int save_display_preferences(const struct display_preferences *preferences)
{
    char text[PREFERENCES_SIZE];
    snprintf(text, sizeof(text), "scale=%d\nantialiasing=%d\ntint=%d\nselection=%06x\n"
             "background=%06x\nwallpaper=%d\npicture=%s\n", preferences->scale, preferences->antialiasing,
             preferences->tint, preferences->selection,
             preferences->background, preferences->has_wallpaper,
             preferences->wallpaper);
    add_mode(text, "resolution", preferences->mode);
    add_mode(text, "trial", preferences->trial);
    return save_preferences(PREFERENCES, text);
}

int usable_scale(struct display_mode mode, int wanted)
{
    int scale = wanted < MAX_DISPLAY_SCALE ? wanted : MAX_DISPLAY_SCALE;
    while (scale > 1 && (mode.width / scale < MIN_WIDTH || mode.height / scale < MIN_HEIGHT))
        scale--;
    return scale < 1 ? 1 : scale;
}

/* --- The boot loader ------------------------------------------------------- */

/*
 * Its settings are a text file as well. Each entry of the boot menu starts with a line that begins
 * with a slash, and below are lines such as "resolution: 1280x800x32". Only the first entry that
 * starts inFlux is changed, which is the one with the desktop.
 */

#define BOOT_SETTINGS     "/boot/limine/limine.conf"
#define NEW_BOOT_SETTINGS "/boot/limine/limine.new"
#define MAX_BOOT_SETTINGS 16384

/* Returns where the next line starts. */
static const char *next_line(const char *line)
{
    while (*line && *line != '\n')
        line++;
    return *line ? line + 1 : line;
}

static const char *skip_blanks(const char *text)
{
    while (*text == ' ' || *text == '\t')
        text++;
    return text;
}

/* If a line is the option with this name, return its value, or else NULL. */
static const char *value_of(const char *line, const char *name)
{
    line = skip_blanks(line);
    for (; *name; line++, name++) {
        if ((*line >= 'A' && *line <= 'Z' ? *line + ('a' - 'A') : *line) != *name)
            return NULL;
    }
    line = skip_blanks(line);
    return *line == ':' ? skip_blanks(line + 1) : NULL;
}

/* Find the entry: the line with its protocol, where it starts, and where the next one does. */
static bool find_entry(const char *text, const char **start, const char **protocol,
                       const char **end)
{
    *start = *protocol = NULL;
    const char *line = text;
    for (; *line; line = next_line(line)) {
        const char *value;
        if (*skip_blanks(line) == '/') {
            if (*protocol)
                break;
            *start = line;
        } else if (*start && !*protocol && (value = value_of(line, "protocol")) &&
                   strncmp(value, "limine", 6) == 0) {
            *protocol = line;
        }
    }
    *end = line;
    return *protocol != NULL;
}

/* Returns 0 or an error. The text is terminated. */
static int read_boot_settings(char *text)
{
    int fd = open(BOOT_SETTINGS, O_RDONLY);
    if (fd < 0)
        return fd;
    size_t length = 0;
    int64_t count;
    while ((count = read(fd, text + length, MAX_BOOT_SETTINGS - length)) > 0)
        length += (size_t)count;
    close(fd);
    if (count < 0)
        return (int)count;
    if (length == MAX_BOOT_SETTINGS)
        return -EFBIG;
    text[length] = '\0';
    return 0;
}

int get_boot_mode(struct display_mode *mode)
{
    static char text[MAX_BOOT_SETTINGS];
    const char *start, *protocol, *end, *value;
    *mode = (struct display_mode){ 0, 0 };
    int error = read_boot_settings(text);
    if (error)
        return error;
    if (!find_entry(text, &start, &protocol, &end))
        return -EINVAL;
    for (const char *line = start; line < end; line = next_line(line)) {
        if ((value = value_of(line, "resolution")))
            read_mode(value, mode);
    }
    return 0;
}

static int copy_part(int fd, const char *from, const char *to)
{
    return to > from ? write_all(fd, from, (size_t)(to - from)) : 0;
}

/* Write all settings with this resolution instead of the one that is there. */
static int write_boot_settings(int fd, const char *text, struct display_mode mode)
{
    const char *start, *protocol, *end;
    if (!find_entry(text, &start, &protocol, &end))
        return -EINVAL;
    int error = copy_part(fd, text, start);
    for (const char *line = start; line < end && !error; line = next_line(line)) {
        if (!value_of(line, "resolution"))
            error = copy_part(fd, line, next_line(line));
        if (!error && line == protocol && is_mode(mode)) {
            char option[64];
            snprintf(option, sizeof(option), "%sresolution: %dx%dx32\n",
                     next_line(line)[-1] == '\n' ? "    " : "\n    ", mode.width, mode.height);
            error = write_all(fd, option, strlen(option));
        }
    }
    return error ? error : copy_part(fd, end, end + strlen(end));
}

/* The old file is only replaced when the new one is complete. Without it, the computer would not
 * start any more. */
int set_boot_mode(struct display_mode mode)
{
    static char text[MAX_BOOT_SETTINGS];
    int error = read_boot_settings(text);
    if (error)
        return error;
    int fd = open(NEW_BOOT_SETTINGS, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0)
        return fd;
    error = write_boot_settings(fd, text, mode);
    int close_error = close(fd);
    if (!error)
        error = close_error;
    if (!error)
        error = rename(NEW_BOOT_SETTINGS, BOOT_SETTINGS);
    if (error)
        remove(NEW_BOOT_SETTINGS);
    return error;
}
