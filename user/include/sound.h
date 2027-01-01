#pragma once

#include <influx.h>

#include "abi/sound.h"

/*
 * Sound. Unless noted otherwise, functions return a negated error number (errno.h) on failure,
 * which is -ENODEV if there is no sound card.
 */

/* Get a file for playing sound, by writing samples to it; see abi/sound.h. The rate is how many a
 * second has. Fails with -EBUSY if another program is using the card, and with -EINVAL if it does
 * not have this rate, which cannot happen for SOUND_RATE. */
int sound_open(unsigned rate);

/* Describe the sound card and its settings. */
int sound_info(struct sound_info *info);

/* Change the settings, until the next restart. */
int configure_sound(const struct sound_settings *settings);

/* What is kept in a file, so that it is still the same after a restart. */
struct sound_preferences {
    struct sound_settings settings;
    bool has_startup_sound; /* the desktop plays one when it starts */
};

/* What is missing in the file, or makes no sense, gets its usual value. */
void load_sound_preferences(struct sound_preferences *preferences);
int save_sound_preferences(const struct sound_preferences *preferences);
