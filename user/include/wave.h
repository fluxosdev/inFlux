#pragma once

#include <influx.h>

/* A file that is read from the start to the end, so it can also be a pipe. */
struct wave_input {
    int fd;
    int error;
    size_t position, length;
    uint8_t buffer[32 * 1024];
};

struct wave {
    unsigned rate;
    unsigned sample_size, frame_size; /* bytes */
    uint32_t left;                    /* bytes of samples that have not been read yet */
};

/* Read up to the samples. Returns an explanation on failure, and sets input->error on I/O errors. */
const char *wave_read_header(struct wave_input *input, struct wave *wave);

/* Open the card at the requested rate, or update it to SOUND_RATE if conversion is needed. */
int wave_open_output(unsigned *rate);

/* Convert to stereo 16-bit PCM at the output rate. Calls submit with a count of int16_t samples
 * and returns its first error. Read errors are recorded in input->error. */
int wave_play_samples(struct wave_input *input, struct wave *wave, unsigned rate,
                      int (*submit)(const int16_t *samples, size_t count, void *context),
                      void *context);
