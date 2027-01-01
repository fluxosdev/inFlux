#pragma once

#include <influx.h>

/*
 * Reading data that is compressed as in RFC 1951, as in PNG files and in what web servers send. It
 * comes out in parts of any size.
 */

#define INFLATE_WINDOW    0x8000 /* how far back something can be that is repeated */
#define INFLATE_MAX_BITS  15     /* of a code */
#define INFLATE_FAST_BITS 9

struct inflate_codes {
    uint16_t counts[INFLATE_MAX_BITS + 1]; /* how many there are of each length */
    uint16_t symbols[288];                 /* in the order of their codes */
    uint16_t fast[1 << INFLATE_FAST_BITS]; /* for the bits that come next: the length of the code
                                            * times 512 and its symbol, or 0 if it is longer */
};

struct inflate {
    /* Get the next part of the compressed data, which is not empty. Returns false if there is
     * none. */
    bool (*more)(void *context, const uint8_t **data, size_t *size);
    void *context;

    /* For inflate.c. */
    const uint8_t *at;
    size_t left;
    uint32_t bits;
    int bit_count;
    int missing;  /* how many bits have been added after the end */
    bool is_over; /* some of those have been used */
    enum { INFLATE_START, INFLATE_STORED, INFLATE_CODES, INFLATE_DONE, INFLATE_BROKEN } state;
    bool is_last;          /* there is no block after this one */
    uint32_t stored;       /* how much is left of a block that is not compressed */
    uint32_t length;       /* how much is left to be repeated... */
    uint32_t distance;     /* ...from so far back */
    size_t written;
    uint8_t window[INFLATE_WINDOW];
    struct inflate_codes literals, distances;
};

void inflate_start(struct inflate *inflate,
                   bool (*more)(void *context, const uint8_t **data, size_t *size), void *context);

/* Read over what comes before the data in a PNG file, or in a file of gzip (RFC 1952). The second one
 * returns false if it is no such file. */
void inflate_skip_zlib_header(struct inflate *inflate);
bool inflate_skip_gzip_header(struct inflate *inflate);

/* Returns how much there was, which is less than `size` only at the end, or if the data is broken or
 * ends too early. inflate_is_done() tells which of these it is. */
size_t inflate_read(struct inflate *inflate, uint8_t *buffer, size_t size);
bool inflate_is_done(const struct inflate *inflate);
