#pragma once

/*
 * Sound. SYS_SOUND_OPEN gives a file for writing samples to, which are 16-bit numbers with a sign,
 * in turn for the left and the right side. Only one such file can be open at a time.
 *
 * Writing only waits if there is a lot that has not been played yet. Closing the file waits until
 * all of it has been played, unless the process is being killed.
 */

/* How many samples a second has for each side. All cards can play this, and most of them some other
 * rates as well. */
#define SOUND_RATE 48000

#define SOUND_FRAME_SIZE 4 /* bytes, for a sample of each side */

/* For SYS_SOUND_CONFIGURE. This has an effect at once, also on what is just being played. */
struct sound_settings {
    int volume; /* in percent, where each one is 0.4 dB, and 0 is silence */
    int is_muted;
};

#define SOUND_MAX_VOLUME   100
#define SOUND_USUAL_VOLUME 75 /* what it is at first */

enum sound_output_kind {
    SOUND_LINE_OUT,
    SOUND_SPEAKER, /* a built-in one */
    SOUND_HEADPHONES,
};

enum sound_output_state {
    SOUND_OUTPUT_UNKNOWN, /* the card cannot tell whether something is plugged in */
    SOUND_OUTPUT_EMPTY,   /* there is nothing plugged in */
    SOUND_OUTPUT_READY,
    SOUND_OUTPUT_OFF, /* a speaker, while headphones are plugged in */
};

#define SOUND_MAX_OUTPUTS 8

/* For SYS_SOUND_INFO. */
struct sound_info {
    char maker[24];   /* of the chip, or empty if it is not a known one */
    unsigned chip;    /* the number of the maker, and that of the chip in the lower half */
    struct sound_settings settings;
    int output_count;
    struct {
        enum sound_output_kind kind;
        enum sound_output_state state;
    } outputs[SOUND_MAX_OUTPUTS];
};
