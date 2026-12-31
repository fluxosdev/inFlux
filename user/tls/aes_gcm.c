#include "crypto.h"

#include "lib/string.h"

/*
 * AES with a key of 128 bits, in counter mode, with GHASH for the tag.
 *
 * The usual implementations look bytes up in a table, and which parts of that are in the cache of
 * the CPU then depends on the key. Here, everything is calculated with single bits. To be fast
 * nevertheless, that happens for four blocks at once: number i of eight 64-bit numbers has bit i of
 * all 64 bytes. The bytes of a block are in columns, so those of a column are next to each other.
 */

#define BLOCK_SIZE 16
#define BLOCKS     4
#define KEY_SIZE   16

/* --- Bytes and bits -------------------------------------------------------- */

static uint64_t get64(const uint8_t *data)
{
    uint64_t value = 0;
    for (int i = 0; i < 8; i++)
        value = value << 8 | data[i];
    return value;
}

static void put64(uint8_t *data, uint64_t value)
{
    for (int i = 0; i < 8; i++)
        data[i] = (uint8_t)(value >> (56 - 8 * i));
}

/* Exchange bit 8 * j + k of number i with bit 8 * j + i of number k. Doing it twice undoes it. */
static void turn(uint64_t *x)
{
    static const struct {
        int distance;
        uint64_t mask;
    } steps[] = { { 1, 0x5555555555555555 }, { 2, 0x3333333333333333 }, { 4, 0x0F0F0F0F0F0F0F0F } };
    for (int step = 0; step < 3; step++) {
        int distance = steps[step].distance;
        for (int i = 0; i < 8; i++) {
            if (i & distance)
                continue;
            uint64_t change = (x[i] >> distance ^ x[i + distance]) & steps[step].mask;
            x[i] ^= change << distance;
            x[i + distance] ^= change;
        }
    }
}

/* Get bit k of every byte into number k, where the one of byte n is bit n. At first, number i gets
 * all bytes 8 * j + i. */
static void load(uint64_t *x, const uint8_t *bytes)
{
    for (int i = 0; i < 8; i++) {
        x[i] = 0;
        for (int j = 0; j < 8; j++)
            x[i] |= (uint64_t)bytes[8 * j + i] << (8 * j);
    }
    turn(x);
}

static void store(uint64_t *x, uint8_t *bytes)
{
    turn(x);
    for (int i = 0; i < 8; i++) {
        for (int j = 0; j < 8; j++)
            bytes[8 * j + i] = (uint8_t)(x[i] >> (8 * j));
    }
}

/* --- The steps of AES ------------------------------------------------------ */

/* Bytes are polynomials, whose coefficients are bits, modulo x^8 + x^4 + x^3 + x + 1. */
static void multiply(uint64_t *result, const uint64_t *a, const uint64_t *b)
{
    uint64_t product[15] = { 0 };
    for (int i = 0; i < 8; i++) {
        for (int j = 0; j < 8; j++)
            product[i + j] ^= a[i] & b[j];
    }
    for (int i = 14; i >= 8; i--) {
        product[i - 4] ^= product[i];
        product[i - 5] ^= product[i];
        product[i - 7] ^= product[i];
        product[i - 8] ^= product[i];
    }
    memcpy(result, product, 8 * sizeof(*result));
}

static void square(uint64_t *x)
{
    uint64_t a[8];
    memcpy(a, x, sizeof(a));
    x[0] = a[0] ^ a[4] ^ a[6];
    x[1] = a[4] ^ a[6] ^ a[7];
    x[2] = a[1] ^ a[5];
    x[3] = a[4] ^ a[5] ^ a[6] ^ a[7];
    x[4] = a[2] ^ a[4] ^ a[7];
    x[5] = a[5] ^ a[6];
    x[6] = a[3] ^ a[5];
    x[7] = a[6] ^ a[7];
}

/* Replace every byte by its inverse, which is its 254th power, and mix the bits of that. */
static void substitute(uint64_t *x)
{
    uint64_t x2[8], x3[8], x12[8], y[8];
    memcpy(x2, x, sizeof(x2));
    square(x2);
    multiply(x3, x2, x);
    memcpy(x12, x3, sizeof(x12));
    square(x12);
    square(x12);
    multiply(y, x12, x3); /* 15 */
    for (int i = 0; i < 4; i++)
        square(y);
    multiply(y, y, x12); /* 252 */
    multiply(y, y, x2);
    for (int i = 0; i < 8; i++) {
        x[i] = y[i] ^ y[(i + 4) % 8] ^ y[(i + 5) % 8] ^ y[(i + 6) % 8] ^ y[(i + 7) % 8];
        if (0x63 >> i & 1)
            x[i] = ~x[i];
    }
}

/* Move row r of every block by r columns. */
static void shift_rows(uint64_t *x)
{
    for (int i = 0; i < 8; i++) {
        uint64_t v = x[i];
        x[i] = (v & 0x1111111111111111) |
               (v & 0x2220222022202220) >> 4 | (v & 0x0002000200020002) << 12 |
               (v & 0x4400440044004400) >> 8 | (v & 0x0044004400440044) << 8 |
               (v & 0x8000800080008000) >> 12 | (v & 0x0888088808880888) << 4;
    }
}

/* The bytes that are one or two rows further down in the same column. */
static uint64_t one_down(uint64_t x)
{
    return (x >> 1 & 0x7777777777777777) | (x & 0x1111111111111111) << 3;
}

static uint64_t two_down(uint64_t x)
{
    return (x >> 2 & 0x3333333333333333) | (x & 0x3333333333333333) << 2;
}

/* Every byte becomes 2 times itself plus 3 times the next one plus the other two. */
static void mix_columns(uint64_t *x)
{
    uint64_t sum[8], rest[8];
    for (int i = 0; i < 8; i++) {
        uint64_t next = one_down(x[i]);
        sum[i] = x[i] ^ next;
        rest[i] = next ^ two_down(sum[i]);
    }
    for (int i = 0; i < 8; i++) {
        uint64_t twice = i > 0 ? sum[i - 1] : 0;
        if (0x1B >> i & 1)
            twice ^= sum[7];
        x[i] = twice ^ rest[i];
    }
}

static void add_key(uint64_t *x, const uint64_t *key)
{
    for (int i = 0; i < 8; i++)
        x[i] ^= key[i];
}

static void encrypt(const struct cipher *cipher, uint8_t *blocks)
{
    uint64_t x[8];
    load(x, blocks);
    add_key(x, cipher->aes.keys[0]);
    for (int round = 1; round <= AES_ROUNDS; round++) {
        substitute(x);
        shift_rows(x);
        if (round < AES_ROUNDS)
            mix_columns(x);
        add_key(x, cipher->aes.keys[round]);
    }
    store(x, blocks);
}

/* Set the key for a round, which is the same for all blocks. */
static void set_key(struct cipher *cipher, int round, const uint8_t *key)
{
    uint8_t blocks[BLOCKS * BLOCK_SIZE];
    for (int i = 0; i < BLOCKS; i++)
        memcpy(blocks + i * BLOCK_SIZE, key, BLOCK_SIZE);
    load(cipher->aes.keys[round], blocks);
}

void aes_init(struct cipher *cipher, const uint8_t *key)
{
    uint8_t current[KEY_SIZE], bytes[BLOCKS * BLOCK_SIZE] = { 0 };
    uint64_t x[8];
    memcpy(current, key, sizeof(current));
    set_key(cipher, 0, current);
    uint8_t constant = 1;
    for (int round = 1; round <= AES_ROUNDS; round++) {
        /* The last four bytes are changed and added to the first four, those to the next... */
        for (int i = 0; i < 4; i++)
            bytes[i] = current[12 + (i + 1) % 4];
        load(x, bytes);
        substitute(x);
        store(x, bytes);
        bytes[0] ^= constant;
        constant = (uint8_t)(constant << 1 ^ (constant >> 7) * 0x1B);
        for (int i = 0; i < KEY_SIZE; i++)
            current[i] ^= i < 4 ? bytes[i] : current[i - 4];
        set_key(cipher, round, current);
    }
    memset(bytes, 0, sizeof(bytes));
    encrypt(cipher, bytes);
    cipher->aes.hash_key[0] = get64(bytes);
    cipher->aes.hash_key[1] = get64(bytes + 8);
}

/* The four blocks for the counters from this one on. */
static void make_blocks(const struct cipher *cipher, const uint8_t *nonce, uint32_t counter,
                        uint8_t *blocks)
{
    for (uint32_t i = 0; i < BLOCKS; i++) {
        uint8_t *block = blocks + i * BLOCK_SIZE;
        uint32_t number = counter + i;
        memcpy(block, nonce, CIPHER_NONCE_SIZE);
        for (int j = 0; j < 4; j++)
            block[CIPHER_NONCE_SIZE + j] = (uint8_t)(number >> (24 - 8 * j));
    }
    encrypt(cipher, blocks);
}

void aes_apply(const struct cipher *cipher, const uint8_t *nonce, uint8_t *data, size_t size)
{
    uint8_t blocks[BLOCKS * BLOCK_SIZE];
    for (uint32_t counter = 2; size > 0; counter += BLOCKS) { /* 1 is for the tag */
        size_t part = size < sizeof(blocks) ? size : sizeof(blocks);
        make_blocks(cipher, nonce, counter, blocks);
        for (size_t i = 0; i < part; i++)
            data[i] ^= blocks[i];
        data += part;
        size -= part;
    }
}

/* --- GHASH ----------------------------------------------------------------- */

/* The lower half of the product of two polynomials whose coefficients are bits. Only every fourth
 * bit is used at once, so that the sums of a usual multiplication do not get into each other. */
static uint64_t multiply_low(uint64_t x, uint64_t y)
{
    const uint64_t mask = 0x1111111111111111;
    uint64_t result = 0;
    for (int i = 0; i < 4; i++) {
        uint64_t sum = 0;
        for (int j = 0; j < 4; j++)
            sum ^= (x & mask << j) * (y & mask << (i - j + 4) % 4);
        result |= sum & mask << i;
    }
    return result;
}

static uint64_t reverse(uint64_t x)
{
    x = (x >> 1 & 0x5555555555555555) | (x & 0x5555555555555555) << 1;
    x = (x >> 2 & 0x3333333333333333) | (x & 0x3333333333333333) << 2;
    x = (x >> 4 & 0x0F0F0F0F0F0F0F0F) | (x & 0x0F0F0F0F0F0F0F0F) << 4;
    return __builtin_bswap64(x);
}

/* The whole product, whose upper half is the lower one of the reversed numbers, also reversed. */
static void multiply_full(uint64_t x, uint64_t y, uint64_t *low, uint64_t *high)
{
    *low = multiply_low(x, y);
    *high = reverse(multiply_low(reverse(x), reverse(y))) >> 1;
}

/* Multiply by the key, modulo x^128 + x^7 + x^2 + x + 1. The highest bit is the one for x^0. */
static void multiply_by_key(uint64_t sum[2], const uint64_t key[2])
{
    uint64_t a0, a1, b0, b1, c0, c1;
    multiply_full(sum[1], key[1], &a0, &a1);
    multiply_full(sum[0], key[0], &b0, &b1);
    multiply_full(sum[0] ^ sum[1], key[0] ^ key[1], &c0, &c1);
    c0 ^= a0 ^ b0;
    c1 ^= a1 ^ b1;
    uint64_t v0 = a0, v1 = a1 ^ c0, v2 = b0 ^ c1, v3 = b1;

    /* As the order of the bits is reversed, the product is one bit too low. */
    v3 = v3 << 1 | v2 >> 63;
    v2 = v2 << 1 | v1 >> 63;
    v1 = v1 << 1 | v0 >> 63;
    v0 <<= 1;
    v2 ^= v0 ^ v0 >> 1 ^ v0 >> 2 ^ v0 >> 7;
    v1 ^= v0 << 63 ^ v0 << 62 ^ v0 << 57;
    v3 ^= v1 ^ v1 >> 1 ^ v1 >> 2 ^ v1 >> 7;
    v2 ^= v1 << 63 ^ v1 << 62 ^ v1 << 57;
    sum[0] = v3;
    sum[1] = v2;
}

/* Add data, which is filled up with zeros to whole blocks. */
static void add(uint64_t sum[2], const uint64_t key[2], const uint8_t *data, size_t size)
{
    while (size > 0) {
        uint8_t block[BLOCK_SIZE] = { 0 };
        size_t part = size < BLOCK_SIZE ? size : BLOCK_SIZE;
        memcpy(block, data, part);
        sum[0] ^= get64(block);
        sum[1] ^= get64(block + 8);
        multiply_by_key(sum, key);
        data += part;
        size -= part;
    }
}

void gcm_tag(const struct cipher *cipher, const uint8_t *nonce, const void *extra,
             size_t extra_size, const uint8_t *data, size_t size, uint8_t *tag)
{
    const uint64_t *key = cipher->aes.hash_key;
    uint64_t sum[2] = { 0 };
    add(sum, key, extra, extra_size);
    add(sum, key, data, size);
    sum[0] ^= extra_size * 8;
    sum[1] ^= size * 8;
    multiply_by_key(sum, key);

    uint8_t blocks[BLOCKS * BLOCK_SIZE];
    make_blocks(cipher, nonce, 1, blocks);
    put64(tag, sum[0]);
    put64(tag + 8, sum[1]);
    for (int i = 0; i < CIPHER_TAG_SIZE; i++)
        tag[i] ^= blocks[i];
}
