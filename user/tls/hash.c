#include "crypto.h"

#include "lib/string.h"

/*
 * SHA-256 and SHA-512, which work the same way with numbers of 32 and 64 bits. SHA-384 is SHA-512
 * with another start and a shorter result.
 */

#define SHA256_ROUNDS 64
#define SHA512_ROUNDS 80

/* The constants of SHA-256 are the upper halves of the first ones. */
static const uint64_t constants[SHA512_ROUNDS] = {
    0x428A2F98D728AE22, 0x7137449123EF65CD, 0xB5C0FBCFEC4D3B2F, 0xE9B5DBA58189DBBC,
    0x3956C25BF348B538, 0x59F111F1B605D019, 0x923F82A4AF194F9B, 0xAB1C5ED5DA6D8118,
    0xD807AA98A3030242, 0x12835B0145706FBE, 0x243185BE4EE4B28C, 0x550C7DC3D5FFB4E2,
    0x72BE5D74F27B896F, 0x80DEB1FE3B1696B1, 0x9BDC06A725C71235, 0xC19BF174CF692694,
    0xE49B69C19EF14AD2, 0xEFBE4786384F25E3, 0x0FC19DC68B8CD5B5, 0x240CA1CC77AC9C65,
    0x2DE92C6F592B0275, 0x4A7484AA6EA6E483, 0x5CB0A9DCBD41FBD4, 0x76F988DA831153B5,
    0x983E5152EE66DFAB, 0xA831C66D2DB43210, 0xB00327C898FB213F, 0xBF597FC7BEEF0EE4,
    0xC6E00BF33DA88FC2, 0xD5A79147930AA725, 0x06CA6351E003826F, 0x142929670A0E6E70,
    0x27B70A8546D22FFC, 0x2E1B21385C26C926, 0x4D2C6DFC5AC42AED, 0x53380D139D95B3DF,
    0x650A73548BAF63DE, 0x766A0ABB3C77B2A8, 0x81C2C92E47EDAEE6, 0x92722C851482353B,
    0xA2BFE8A14CF10364, 0xA81A664BBC423001, 0xC24B8B70D0F89791, 0xC76C51A30654BE30,
    0xD192E819D6EF5218, 0xD69906245565A910, 0xF40E35855771202A, 0x106AA07032BBD1B8,
    0x19A4C116B8D2D0C8, 0x1E376C085141AB53, 0x2748774CDF8EEB99, 0x34B0BCB5E19B48A8,
    0x391C0CB3C5C95A63, 0x4ED8AA4AE3418ACB, 0x5B9CCA4F7763E373, 0x682E6FF3D6B2B8A3,
    0x748F82EE5DEFB2FC, 0x78A5636F43172F60, 0x84C87814A1F0AB72, 0x8CC702081A6439EC,
    0x90BEFFFA23631E28, 0xA4506CEBDE82BDE9, 0xBEF9A3F7B2C67915, 0xC67178F2E372532B,
    0xCA273ECEEA26619C, 0xD186B8C721C0C207, 0xEADA7DD6CDE0EB1E, 0xF57D4F7FEE6ED178,
    0x06F067AA72176FBA, 0x0A637DC5A2C898A6, 0x113F9804BEF90DAE, 0x1B710B35131C471B,
    0x28DB77F523047D84, 0x32CAAB7B40C72493, 0x3C9EBE0A15C9BEBC, 0x431D67C49C100D4C,
    0x4CC5D4BECB3E42B6, 0x597F299CFC657E2A, 0x5FCB6FAB3AD6FAEC, 0x6C44198C4A475817,
};

static uint64_t get(const uint8_t *data, size_t size)
{
    uint64_t value = 0;
    for (size_t i = 0; i < size; i++)
        value = value << 8 | data[i];
    return value;
}

static void put(uint8_t *data, uint64_t value, size_t size)
{
    for (size_t i = 0; i < size; i++)
        data[i] = (uint8_t)(value >> 8 * (size - 1 - i));
}

static uint32_t rotate32(uint32_t value, int bits)
{
    return value >> bits | value << (32 - bits);
}

static uint64_t rotate64(uint64_t value, int bits)
{
    return value >> bits | value << (64 - bits);
}

static void process_sha256(uint64_t state[8], const uint8_t *block)
{
    uint32_t w[SHA256_ROUNDS], s[8];
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)get(block + 4 * i, 4);
    for (int i = 16; i < SHA256_ROUNDS; i++) {
        uint32_t a = w[i - 15], b = w[i - 2];
        w[i] = w[i - 16] + w[i - 7] + (rotate32(a, 7) ^ rotate32(a, 18) ^ a >> 3) +
               (rotate32(b, 17) ^ rotate32(b, 19) ^ b >> 10);
    }
    for (int i = 0; i < 8; i++)
        s[i] = (uint32_t)state[i];
    for (int i = 0; i < SHA256_ROUNDS; i++) {
        uint32_t e = s[4], a = s[0];
        uint32_t t = s[7] + (rotate32(e, 6) ^ rotate32(e, 11) ^ rotate32(e, 25)) +
                     ((e & s[5]) ^ (~e & s[6])) + (uint32_t)(constants[i] >> 32) + w[i];
        uint32_t u = (rotate32(a, 2) ^ rotate32(a, 13) ^ rotate32(a, 22)) +
                     ((a & s[1]) ^ (a & s[2]) ^ (s[1] & s[2]));
        for (int j = 7; j > 0; j--)
            s[j] = s[j - 1];
        s[4] += t;
        s[0] = t + u;
    }
    for (int i = 0; i < 8; i++)
        state[i] = (uint32_t)state[i] + s[i];
}

static void process_sha512(uint64_t state[8], const uint8_t *block)
{
    uint64_t w[SHA512_ROUNDS], s[8];
    for (int i = 0; i < 16; i++)
        w[i] = get(block + 8 * i, 8);
    for (int i = 16; i < SHA512_ROUNDS; i++) {
        uint64_t a = w[i - 15], b = w[i - 2];
        w[i] = w[i - 16] + w[i - 7] + (rotate64(a, 1) ^ rotate64(a, 8) ^ a >> 7) +
               (rotate64(b, 19) ^ rotate64(b, 61) ^ b >> 6);
    }
    memcpy(s, state, sizeof(s));
    for (int i = 0; i < SHA512_ROUNDS; i++) {
        uint64_t e = s[4], a = s[0];
        uint64_t t = s[7] + (rotate64(e, 14) ^ rotate64(e, 18) ^ rotate64(e, 41)) +
                     ((e & s[5]) ^ (~e & s[6])) + constants[i] + w[i];
        uint64_t u = (rotate64(a, 28) ^ rotate64(a, 34) ^ rotate64(a, 39)) +
                     ((a & s[1]) ^ (a & s[2]) ^ (s[1] & s[2]));
        for (int j = 7; j > 0; j--)
            s[j] = s[j - 1];
        s[4] += t;
        s[0] = t + u;
    }
    for (int i = 0; i < 8; i++)
        state[i] += s[i];
}

size_t hash_size(enum hash_kind kind)
{
    return kind == HASH_SHA256 ? SHA256_SIZE : kind == HASH_SHA384 ? 48 : 64;
}

static size_t block_size(const struct hash *hash)
{
    return hash->kind == HASH_SHA256 ? 64 : 128;
}

static void process(struct hash *hash, const uint8_t *block)
{
    if (hash->kind == HASH_SHA256)
        process_sha256(hash->state, block);
    else
        process_sha512(hash->state, block);
}

void hash_start(struct hash *hash, enum hash_kind kind)
{
    static const uint64_t starts[][8] = {
        [HASH_SHA256] = { 0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A,
                          0x510E527F, 0x9B05688C, 0x1F83D9AB, 0x5BE0CD19 },
        [HASH_SHA384] = { 0xCBBB9D5DC1059ED8, 0x629A292A367CD507, 0x9159015A3070DD17,
                          0x152FECD8F70E5939, 0x67332667FFC00B31, 0x8EB44A8768581511,
                          0xDB0C2E0D64F98FA7, 0x47B5481DBEFA4FA4 },
        [HASH_SHA512] = { 0x6A09E667F3BCC908, 0xBB67AE8584CAA73B, 0x3C6EF372FE94F82B,
                          0xA54FF53A5F1D36F1, 0x510E527FADE682D1, 0x9B05688C2B3E6C1F,
                          0x1F83D9ABFB41BD6B, 0x5BE0CD19137E2179 },
    };
    hash->kind = kind;
    hash->length = 0;
    memcpy(hash->state, starts[kind], sizeof(hash->state));
}

void hash_add(struct hash *hash, const void *data, size_t size)
{
    const uint8_t *bytes = data;
    size_t whole = block_size(hash), used = hash->length % whole;
    hash->length += size;
    while (size > 0) {
        size_t part = size < whole - used ? size : whole - used;
        if (part == whole) {
            process(hash, bytes);
        } else {
            memcpy(hash->block + used, bytes, part);
            used += part;
            if (used == whole) {
                process(hash, hash->block);
                used = 0;
            }
        }
        bytes += part;
        size -= part;
    }
}

void hash_finish(struct hash *hash, uint8_t *result)
{
    /* The end is marked by a bit, and zeros until there is just room for the length in bits. */
    size_t whole = block_size(hash), used = hash->length % whole;
    size_t length_size = whole / 8;
    hash->block[used++] = 0x80;
    if (used > whole - length_size) {
        memset(hash->block + used, 0, whole - used);
        process(hash, hash->block);
        used = 0;
    }
    memset(hash->block + used, 0, whole - used);
    put(hash->block + whole - 8, hash->length * 8, 8);
    process(hash, hash->block);
    size_t word = whole / 16;
    for (size_t i = 0; i < hash_size(hash->kind) / word; i++)
        put(result + i * word, hash->state[i], word);
}

void hash_data(enum hash_kind kind, const void *data, size_t size, uint8_t *result)
{
    struct hash hash;
    hash_start(&hash, kind);
    hash_add(&hash, data, size);
    hash_finish(&hash, result);
}

/* --- Keyed hashes ---------------------------------------------------------- */

#define SHA256_BLOCK 64

static void hmac_start(struct hash *hash, const uint8_t *key, size_t key_size, uint8_t with)
{
    uint8_t block[SHA256_BLOCK] = { 0 };
    if (key_size > sizeof(block))
        hash_data(HASH_SHA256, key, key_size, block);
    else
        memcpy(block, key, key_size);
    for (size_t i = 0; i < sizeof(block); i++)
        block[i] ^= with;
    hash_start(hash, HASH_SHA256);
    hash_add(hash, block, sizeof(block));
}

static void hmac_finish(struct hash *hash, const uint8_t *key, size_t key_size, uint8_t *result)
{
    uint8_t inner[SHA256_SIZE];
    hash_finish(hash, inner);
    hmac_start(hash, key, key_size, 0x5C);
    hash_add(hash, inner, sizeof(inner));
    hash_finish(hash, result);
}

void hmac(const uint8_t *key, size_t key_size, const void *data, size_t size,
          uint8_t result[SHA256_SIZE])
{
    struct hash hash;
    hmac_start(&hash, key, key_size, 0x36);
    hash_add(&hash, data, size);
    hmac_finish(&hash, key, key_size, result);
}

void hkdf_extract(const uint8_t *salt, size_t salt_size, const uint8_t *secret, size_t secret_size,
                  uint8_t result[SHA256_SIZE])
{
    hmac(salt, salt_size, secret, secret_size, result);
}

void hkdf_expand(const uint8_t key[SHA256_SIZE], const uint8_t *info, size_t info_size,
                 uint8_t *result, size_t size)
{
    uint8_t block[SHA256_SIZE];
    for (uint8_t number = 1; size > 0; number++) {
        struct hash hash;
        hmac_start(&hash, key, SHA256_SIZE, 0x36);
        if (number > 1)
            hash_add(&hash, block, sizeof(block));
        hash_add(&hash, info, info_size);
        hash_add(&hash, &number, 1);
        hmac_finish(&hash, key, SHA256_SIZE, block);
        size_t part = size < sizeof(block) ? size : sizeof(block);
        memcpy(result, block, part);
        result += part;
        size -= part;
    }
}

bool is_equal(const uint8_t *a, const uint8_t *b, size_t size)
{
    uint8_t difference = 0;
    for (size_t i = 0; i < size; i++)
        difference |= a[i] ^ b[i];
    return difference == 0;
}
