#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * Intel High Definition Audio, which most computers since 2004 have, also those with other
 * processors and chips. It consists of two parts:
 *
 *   controller.c  the controller, a PCI device: it moves samples from memory to a serial link, and
 *                 commands and their answers between memory and the codecs
 *   codec.c       the codecs, chips on that link: they turn the samples into what comes out of the
 *                 jacks and speakers
 */

struct hda_controller;
struct hda_codec;
struct sound_info;

/* --- controller.c ---------------------------------------------------------- */

/* Find the controllers, and use the first one that has something to play sound with. Needs a running
 * scheduler and enabled interrupts, and pci_init(). */
void hda_init(void);

/* Send a command of 28 bits to the codec with a number, and return its answer. If there is none,
 * this returns 0, and does so at once from then on. Only one thread may do this at a time. */
uint32_t hda_command(struct hda_controller *controller, unsigned codec, uint32_t command);

/* Whether the codec has always answered so far. */
bool hda_answers(const struct hda_controller *controller, unsigned codec);

/* --- codec.c --------------------------------------------------------------- */

/* Look at a codec, and set up the ways to all its analog outputs. Returns NULL if it has none, or
 * if memory is exhausted. */
struct hda_codec *hda_codec_create(struct hda_controller *controller, unsigned number);

/* The number that stands for a rate, with 16 bits and two sides, or -EINVAL if the codec does not
 * have it. Controller and codec both have to be told this. */
int hda_codec_format(const struct hda_codec *codec, unsigned rate);

/* Play the samples that are on the link with the number of a stream, or none any more. */
void hda_codec_connect(struct hda_codec *codec, int format, unsigned stream);
void hda_codec_disconnect(struct hda_codec *codec);

/* Look whether headphones are plugged in. If so, the speakers of the computer are off. */
void hda_codec_look(struct hda_codec *codec);

/* Fill in the chip and the outputs. */
void hda_codec_describe(struct hda_codec *codec, struct sound_info *info);
