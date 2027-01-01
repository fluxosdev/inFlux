#include <preferences.h>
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

/* The volume is in percent, and the others are 0 or 1. */
#define PREFERENCES "/etc/sound.conf"

void load_sound_preferences(struct sound_preferences *preferences)
{
    uint32_t volume = SOUND_USUAL_VOLUME, muted = 0, startup = 1;
    char text[PREFERENCES_SIZE];
    load_preferences(PREFERENCES, text);
    take_preference(text, "volume", SOUND_MAX_VOLUME, &volume);
    take_preference(text, "muted", 1, &muted);
    take_preference(text, "startup", 1, &startup);
    *preferences = (struct sound_preferences){
        .settings = { .volume = (int)volume, .is_muted = (int)muted },
        .has_startup_sound = startup,
    };
}

int save_sound_preferences(const struct sound_preferences *preferences)
{
    char text[PREFERENCES_SIZE];
    snprintf(text, sizeof(text), "volume=%d\nmuted=%d\nstartup=%d\n",
             preferences->settings.volume, preferences->settings.is_muted,
             preferences->has_startup_sound);
    return save_preferences(PREFERENCES, text);
}
