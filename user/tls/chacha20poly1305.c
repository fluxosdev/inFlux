#include "crypto.h"

#include "lib/chacha20.h"
#include "lib/string.h"

/* --- ChaCha20 -------------------------------------------------------------- */

static void make_block(const struct cipher *cipher, const uint8_t *nonce, uint32_t counter,
                       uint8_t *block)
{
    uint32_t words[CHACHA20_NONCE_WORDS];
    memcpy(words, nonce, sizeof(words));
    chacha20_block(cipher->chacha20_key, words, counter, block);
}

void chacha20_apply(const struct cipher *cipher, const uint8_t *nonce, uint8_t *data, size_t size)
{
    uint8_t block[CHACHA20_BLOCK_SIZE];
    for (uint32_t counter = 1; size > 0; counter++) { /* block 0 is the key for the tag */
        size_t part = size < sizeof(block) ? size : sizeof(block);
        make_block(cipher, nonce, counter, block);
        for (size_t i = 0; i < part; i++)
            data[i] ^= block[i];
        data += part;
        size -= part;
    }
}

/* --- Poly1305 -------------------------------------------------------------- */

/*
 * The data is taken as the coefficients of a polynomial, 16 bytes each, whose value is calculated
 * at the secret place r, modulo 2^130 - 5. Numbers consist of three parts with 44, 44 and 42 bits.
 */

#define BLOCK_SIZE 16
#define MASK_44    ((1ul << 44) - 1)
#define MASK_42    ((1ul << 42) - 1)

typedef unsigned __int128 uint128_t;

struct poly1305 {
    uint64_t r[3], sum[3];
};

static uint64_t get64(const uint8_t *data)
{
    uint64_t value;
    memcpy(&value, data, sizeof(value));
    return value;
}

/* Add data, which is filled up with zeros to whole blocks. */
static void add(struct poly1305 *poly, const uint8_t *data, size_t size)
{
    const uint64_t *r = poly->r;
    /* 2^132 is the same as 20 here, as 2^130 is the same as 5. */
    uint64_t s1 = r[1] * 20, s2 = r[2] * 20;
    uint64_t h0 = poly->sum[0], h1 = poly->sum[1], h2 = poly->sum[2];
    while (size > 0) {
        uint8_t block[BLOCK_SIZE] = { 0 };
        size_t part = size < BLOCK_SIZE ? size : BLOCK_SIZE;
        memcpy(block, data, part);
        data += part;
        size -= part;

        uint64_t low = get64(block), high = get64(block + 8);
        h0 += low & MASK_44;
        h1 += (low >> 44 | high << 20) & MASK_44;
        h2 += high >> 24 | 1ul << 40; /* one more bit, above the 16 bytes */

        uint128_t d0 = (uint128_t)h0 * r[0] + (uint128_t)h1 * s2 + (uint128_t)h2 * s1;
        uint128_t d1 = (uint128_t)h0 * r[1] + (uint128_t)h1 * r[0] + (uint128_t)h2 * s2;
        uint128_t d2 = (uint128_t)h0 * r[2] + (uint128_t)h1 * r[1] + (uint128_t)h2 * r[0];
        d1 += (uint64_t)(d0 >> 44);
        d2 += (uint64_t)(d1 >> 44);
        h0 = ((uint64_t)d0 & MASK_44) + (uint64_t)(d2 >> 42) * 5;
        h1 = ((uint64_t)d1 & MASK_44) + (h0 >> 44);
        h2 = (uint64_t)d2 & MASK_42;
        h0 &= MASK_44;
    }
    poly->sum[0] = h0;
    poly->sum[1] = h1;
    poly->sum[2] = h2;
}

static void finish(struct poly1305 *poly, const uint8_t *key, uint8_t *tag)
{
    uint64_t h0 = poly->sum[0], h1 = poly->sum[1], h2 = poly->sum[2];
    for (int i = 0; i < 2; i++) {
        h1 += h0 >> 44;
        h0 &= MASK_44;
        h2 += h1 >> 44;
        h1 &= MASK_44;
        h0 += (h2 >> 42) * 5;
        h2 &= MASK_42;
    }
    h1 += h0 >> 44;
    h0 &= MASK_44;

    /* Subtract 2^130 - 5 if the number is not less than that. */
    uint64_t g0 = h0 + 5, g1 = h1 + (g0 >> 44), g2 = h2 + (g1 >> 44);
    uint64_t mask = -(g2 >> 42);
    h0 ^= mask & (h0 ^ (g0 & MASK_44));
    h1 ^= mask & (h1 ^ (g1 & MASK_44));
    h2 ^= mask & (h2 ^ (g2 & MASK_42));

    uint128_t low = (uint128_t)(h0 | h1 << 44) + get64(key);
    uint64_t high = (h1 >> 20 | h2 << 24) + get64(key + 8) + (uint64_t)(low >> 64);
    memcpy(tag, &(uint64_t){ (uint64_t)low }, 8);
    memcpy(tag + 8, &high, 8);
}

void poly1305_tag(const struct cipher *cipher, const uint8_t *nonce, const void *extra,
                  size_t extra_size, const uint8_t *data, size_t size, uint8_t *tag)
{
    uint8_t key[CHACHA20_BLOCK_SIZE];
    make_block(cipher, nonce, 0, key);
    uint64_t low = get64(key) & 0x0FFFFFFC0FFFFFFF, high = get64(key + 8) & 0x0FFFFFFC0FFFFFFC;
    struct poly1305 poly = {
        .r = { low & MASK_44, (low >> 44 | high << 20) & MASK_44, high >> 24 },
    };
    add(&poly, extra, extra_size);
    add(&poly, data, size);
    uint64_t sizes[2] = { extra_size, size };
    add(&poly, (const uint8_t *)sizes, sizeof(sizes));
    finish(&poly, key + 16, tag);
}
