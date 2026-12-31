#include "lib/chacha20.h"

#include "lib/string.h"

#define WORDS 16

static uint32_t rotate(uint32_t value, int bits)
{
    return value << bits | value >> (32 - bits);
}

static void quarter_round(uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d)
{
    *a += *b;
    *d = rotate(*d ^ *a, 16);
    *c += *d;
    *b = rotate(*b ^ *c, 12);
    *a += *b;
    *d = rotate(*d ^ *a, 8);
    *c += *d;
    *b = rotate(*b ^ *c, 7);
}

void chacha20_block(const uint32_t key[CHACHA20_KEY_WORDS],
                    const uint32_t nonce[CHACHA20_NONCE_WORDS], uint32_t counter,
                    uint8_t block[CHACHA20_BLOCK_SIZE])
{
    uint32_t start[WORDS] = { 0x61707865, 0x3320646E, 0x79622D32, 0x6B206574 }, x[WORDS];
    memcpy(start + 4, key, CHACHA20_KEY_WORDS * sizeof(*key));
    start[12] = counter;
    memcpy(start + 13, nonce, CHACHA20_NONCE_WORDS * sizeof(*nonce));
    memcpy(x, start, sizeof(x));
    for (int i = 0; i < 10; i++) {
        quarter_round(&x[0], &x[4], &x[8], &x[12]); /* the columns */
        quarter_round(&x[1], &x[5], &x[9], &x[13]);
        quarter_round(&x[2], &x[6], &x[10], &x[14]);
        quarter_round(&x[3], &x[7], &x[11], &x[15]);
        quarter_round(&x[0], &x[5], &x[10], &x[15]); /* the diagonals */
        quarter_round(&x[1], &x[6], &x[11], &x[12]);
        quarter_round(&x[2], &x[7], &x[8], &x[13]);
        quarter_round(&x[3], &x[4], &x[9], &x[14]);
    }
    for (int i = 0; i < WORDS; i++)
        x[i] += start[i];
    memcpy(block, x, CHACHA20_BLOCK_SIZE);
}
