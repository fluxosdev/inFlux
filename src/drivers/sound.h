#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "abi/sound.h"

/*
 * Playing sound, independent of the kind of card. The card reads samples from some page frames, one
 * after the other, and starts again with the first one after the last. What has not been written in
 * time is silence.
 */

#define SOUND_PIECES 32 /* page frames, which is at least 170 ms, and 740 ms for CDs */

struct file;
struct sound_card;

/* What a driver implements. Only one of these is called at a time, except for `position`. */
struct sound_operations {
    /* Get ready to play at a rate, from the first piece on. Returns 0, -EINVAL if the card does not
     * have this rate, or -EIO. */
    int (*prepare)(struct sound_card *card, unsigned rate);
    /* These two are called with interrupts disabled. The second one tells which byte is next. */
    void (*start)(struct sound_card *card);
    uint32_t (*position)(struct sound_card *card);
    void (*stop)(struct sound_card *card);
    /* Called now and then while something is played, to see what is plugged in. */
    void (*look)(struct sound_card *card);
    /* Fill in the chip and the outputs. */
    void (*describe)(struct sound_card *card, struct sound_info *info);
};

struct sound_card {
    const struct sound_operations *operations;
    uint64_t pieces[SOUND_PIECES]; /* page frames, by their physical addresses */
};

/* Use a card from now on. Returns false if there already is one, or memory is exhausted. */
bool sound_register(struct sound_card *card);

/* Open the file for playing; see abi/sound.h. Fails with -ENODEV if there is no card, with -EBUSY if
 * the file is open already, and with -EINVAL if the card does not have this rate. */
int sound_open(unsigned rate, struct file **result);

/* Both return 0, or -ENODEV if there is no card. The second one also fails with -EINVAL if there is
 * no such volume. */
int sound_get_info(struct sound_info *info);
int sound_configure(const struct sound_settings *settings);
