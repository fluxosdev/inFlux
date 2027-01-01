#include <network.h>
#include <sound.h>

/* start.asm */
int64_t system_call(uint64_t number, uint64_t a, uint64_t b, uint64_t c, uint64_t d);

int sound_open(unsigned rate)
{
    return (int)system_call(SYS_SOUND_OPEN, rate, 0, 0, 0);
}

int sound_info(struct sound_info *info)
{
    return (int)system_call(SYS_SOUND_INFO, (uint64_t)info, 0, 0, 0);
}

int configure_sound(const struct sound_settings *settings)
{
    return (int)system_call(SYS_SOUND_CONFIGURE, (uint64_t)settings, 0, 0, 0);
}

/* --- Preferences ----------------------------------------------------------- */

/* A text file with one of them on each line, such as volume=75. The others are 0 or 1. */
#define PREFERENCES "/etc/sound.conf"

/* Read the value from a line if it is the one with this name. */
static void take_value(const char *line, const char *name, uint32_t max, uint32_t *value)
{
    size_t length = strlen(name);
    if (strncmp(line, name, length) == 0 && line[length] == '=')
        parse_number(line + length + 1, max, value);
}

void load_sound_preferences(struct sound_preferences *preferences)
{
    uint32_t volume = SOUND_USUAL_VOLUME, muted = 0, startup = 1;
    char text[256];
    int64_t length = 0;
    int fd = open(PREFERENCES, O_RDONLY);
    if (fd >= 0) {
        length = read(fd, text, sizeof(text) - 1);
        close(fd);
    }
    text[length > 0 ? length : 0] = '\0';
    for (char *line = text; *line;) {
        char *end = line;
        while (*end && *end != '\n')
            end++;
        char *next = *end ? end + 1 : end;
        *end = '\0';
        take_value(line, "volume", SOUND_MAX_VOLUME, &volume);
        take_value(line, "muted", 1, &muted);
        take_value(line, "startup", 1, &startup);
        line = next;
    }
    *preferences = (struct sound_preferences){
        .settings = { .volume = (int)volume, .is_muted = (int)muted },
        .has_startup_sound = startup,
    };
}

int save_sound_preferences(const struct sound_preferences *preferences)
{
    char text[64];
    int length = snprintf(text, sizeof(text), "volume=%d\nmuted=%d\nstartup=%d\n",
                          preferences->settings.volume, preferences->settings.is_muted,
                          preferences->has_startup_sound);
    int fd = open(PREFERENCES, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0)
        return fd;
    int error = write_all(fd, text, (size_t)length);
    int close_error = close(fd);
    return error ? error : close_error;
}
