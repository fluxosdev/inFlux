#include "crypto.h"

#include "lib/string.h"

static enum hash_kind hash_of(enum signature_scheme scheme)
{
    unsigned number = scheme >> 8 == 8 ? scheme & 0xFF : scheme >> 8;
    return number == 4 ? HASH_SHA256 : number == 5 ? HASH_SHA384 : HASH_SHA512;
}

/* --- RSA ------------------------------------------------------------------- */

#define RSA_MIN_BITS 2048

/* What has to be there before the hash: that it is one, and of which kind, in DER. */
#define HASH_INFO_SIZE 19

static const uint8_t hash_infos[][HASH_INFO_SIZE] = {
    [HASH_SHA256] = { 0x30, 0x31, 0x30, 0x0D, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04,
                      0x02, 0x01, 0x05, 0x00, 0x04, 0x20 },
    [HASH_SHA384] = { 0x30, 0x41, 0x30, 0x0D, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04,
                      0x02, 0x02, 0x05, 0x00, 0x04, 0x30 },
    [HASH_SHA512] = { 0x30, 0x51, 0x30, 0x0D, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04,
                      0x02, 0x03, 0x05, 0x00, 0x04, 0x40 },
};

/* The old kind (PKCS #1 v1.5): 0, 1, many times 255, 0, and then the hash. */
static bool check_pkcs1(const uint8_t *message, size_t size, enum hash_kind kind,
                        const uint8_t *hash)
{
    uint8_t expected[MAX_BITS / 8];
    size_t hash_start = size - hash_size(kind), info_start = hash_start - HASH_INFO_SIZE;
    memset(expected, 0xFF, size);
    expected[0] = 0;
    expected[1] = 1;
    expected[info_start - 1] = 0;
    memcpy(expected + info_start, hash_infos[kind], HASH_INFO_SIZE);
    memcpy(expected + hash_start, hash, hash_size(kind));
    return memcmp(message, expected, size) == 0;
}

/* The new kind (PSS): zeros, 1 and a random salt, all of which is masked, a hash of that salt and
 * of the hash of the data, and 0xBC. The salt has the size of a hash. */
static bool check_pss(uint8_t *message, int bits, enum hash_kind kind, const uint8_t *data_hash)
{
    size_t size = (size_t)(bits + 7) / 8, part = hash_size(kind);
    size_t masked = size - part - 1;
    const uint8_t *hash = message + masked;
    uint8_t unused = (uint8_t)(0xFF00 >> (8 * size - (size_t)bits));
    if (message[size - 1] != 0xBC || message[0] & unused)
        return false;

    struct hash state;
    uint8_t mask[HASH_MAX_SIZE], expected[HASH_MAX_SIZE];
    for (size_t i = 0; i < masked; i++) {
        if (i % part == 0) {
            uint32_t number = (uint32_t)(i / part);
            hash_start(&state, kind);
            hash_add(&state, hash, part);
            hash_add(&state, (uint8_t[]){ 0, 0, 0, (uint8_t)number }, 4);
            hash_finish(&state, mask);
        }
        message[i] ^= mask[i % part];
    }
    message[0] &= (uint8_t)~unused;
    size_t salt = masked - part;
    for (size_t i = 0; i < salt; i++) {
        if (message[i] != (i == salt - 1))
            return false;
    }
    static const uint8_t zeros[8];
    hash_start(&state, kind);
    hash_add(&state, zeros, sizeof(zeros));
    hash_add(&state, data_hash, part);
    hash_add(&state, message + salt, part);
    hash_finish(&state, expected);
    return memcmp(hash, expected, part) == 0;
}

static bool check_rsa(const struct public_key *key, enum signature_scheme scheme,
                      const uint8_t *hash, struct span signature)
{
    struct modulus modulus;
    uint64_t number[MAX_PARTS], exponent;
    uint8_t message[MAX_BITS / 8];
    if (!modulus_init(&modulus, key->modulus.data, key->modulus.size) ||
        !number_read(&exponent, 1, key->exponent.data, key->exponent.size) || exponent < 3)
        return false;
    int bits = number_bits(modulus.number, modulus.parts);
    size_t size = (size_t)(bits + 7) / 8;
    if (bits < RSA_MIN_BITS || signature.size != size ||
        !number_read(number, modulus.parts, signature.data, signature.size) ||
        number_compare(number, modulus.number, modulus.parts) >= 0)
        return false;
    modular_enter(&modulus, number, number);
    modular_power(&modulus, number, number, &exponent, 1);
    modular_leave(&modulus, number, number);
    number_write(number, message, size);

    enum hash_kind kind = hash_of(scheme);
    if (scheme >> 8 != 8)
        return check_pkcs1(message, size, kind, hash);
    /* The message for the other kind is one bit shorter than the modulus. */
    size_t skipped = size - (size_t)(bits - 1 + 7) / 8;
    return (skipped == 0 || message[0] == 0) && check_pss(message + skipped, bits - 1, kind, hash);
}

/* --- ECDSA ----------------------------------------------------------------- */

/*
 * The points (x, y) with y^2 = x^3 - 3x + b, modulo a prime, can be added to each other. A point
 * is stored as X, Y and Z, with x = X / Z^2 and y = Y / Z^3, so that adding needs no division.
 * Z = 0 is for the point that changes nothing when it is added.
 */

#define CURVE_SIZE  48 /* bytes, at most */
#define CURVE_PARTS (CURVE_SIZE / 8)

static const struct curve {
    size_t size;
    uint8_t prime[CURVE_SIZE];
    uint8_t order[CURVE_SIZE]; /* adding the start that many times gives the point with Z = 0 */
    uint8_t b[CURVE_SIZE];
    uint8_t start[2 * CURVE_SIZE];
} curves[] = {
    [KEY_P256] = {
        .size = 32,
        .prime = { 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
                   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF,
                   0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF },
        .order = { 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF,
                   0xFF, 0xFF, 0xFF, 0xFF, 0xBC, 0xE6, 0xFA, 0xAD, 0xA7, 0x17, 0x9E, 0x84,
                   0xF3, 0xB9, 0xCA, 0xC2, 0xFC, 0x63, 0x25, 0x51 },
        .b = { 0x5A, 0xC6, 0x35, 0xD8, 0xAA, 0x3A, 0x93, 0xE7, 0xB3, 0xEB, 0xBD, 0x55,
               0x76, 0x98, 0x86, 0xBC, 0x65, 0x1D, 0x06, 0xB0, 0xCC, 0x53, 0xB0, 0xF6,
               0x3B, 0xCE, 0x3C, 0x3E, 0x27, 0xD2, 0x60, 0x4B },
        .start = { 0x6B, 0x17, 0xD1, 0xF2, 0xE1, 0x2C, 0x42, 0x47, 0xF8, 0xBC, 0xE6, 0xE5,
                   0x63, 0xA4, 0x40, 0xF2, 0x77, 0x03, 0x7D, 0x81, 0x2D, 0xEB, 0x33, 0xA0,
                   0xF4, 0xA1, 0x39, 0x45, 0xD8, 0x98, 0xC2, 0x96, 0x4F, 0xE3, 0x42, 0xE2,
                   0xFE, 0x1A, 0x7F, 0x9B, 0x8E, 0xE7, 0xEB, 0x4A, 0x7C, 0x0F, 0x9E, 0x16,
                   0x2B, 0xCE, 0x33, 0x57, 0x6B, 0x31, 0x5E, 0xCE, 0xCB, 0xB6, 0x40, 0x68,
                   0x37, 0xBF, 0x51, 0xF5 },
    },
    [KEY_P384] = {
        .size = 48,
        .prime = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                   0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                   0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFE, 0xFF, 0xFF, 0xFF, 0xFF,
                   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF },
        .order = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                   0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                   0xC7, 0x63, 0x4D, 0x81, 0xF4, 0x37, 0x2D, 0xDF, 0x58, 0x1A, 0x0D, 0xB2,
                   0x48, 0xB0, 0xA7, 0x7A, 0xEC, 0xEC, 0x19, 0x6A, 0xCC, 0xC5, 0x29, 0x73 },
        .b = { 0xB3, 0x31, 0x2F, 0xA7, 0xE2, 0x3E, 0xE7, 0xE4, 0x98, 0x8E, 0x05, 0x6B,
               0xE3, 0xF8, 0x2D, 0x19, 0x18, 0x1D, 0x9C, 0x6E, 0xFE, 0x81, 0x41, 0x12,
               0x03, 0x14, 0x08, 0x8F, 0x50, 0x13, 0x87, 0x5A, 0xC6, 0x56, 0x39, 0x8D,
               0x8A, 0x2E, 0xD1, 0x9D, 0x2A, 0x85, 0xC8, 0xED, 0xD3, 0xEC, 0x2A, 0xEF },
        .start = { 0xAA, 0x87, 0xCA, 0x22, 0xBE, 0x8B, 0x05, 0x37, 0x8E, 0xB1, 0xC7, 0x1E,
                   0xF3, 0x20, 0xAD, 0x74, 0x6E, 0x1D, 0x3B, 0x62, 0x8B, 0xA7, 0x9B, 0x98,
                   0x59, 0xF7, 0x41, 0xE0, 0x82, 0x54, 0x2A, 0x38, 0x55, 0x02, 0xF2, 0x5D,
                   0xBF, 0x55, 0x29, 0x6C, 0x3A, 0x54, 0x5E, 0x38, 0x72, 0x76, 0x0A, 0xB7,
                   0x36, 0x17, 0xDE, 0x4A, 0x96, 0x26, 0x2C, 0x6F, 0x5D, 0x9E, 0x98, 0xBF,
                   0x92, 0x92, 0xDC, 0x29, 0xF8, 0xF4, 0x1D, 0xBD, 0x28, 0x9A, 0x14, 0x7C,
                   0xE9, 0xDA, 0x31, 0x13, 0xB5, 0xF0, 0xB8, 0xC0, 0x0A, 0x60, 0xB1, 0xCE,
                   0x1D, 0x7E, 0x81, 0x9D, 0x7A, 0x43, 0x1D, 0x7C, 0x90, 0xEA, 0x0E, 0x5F },
    },
};

typedef uint64_t coordinate_t[CURVE_PARTS];

struct point {
    coordinate_t x, y, z;
};

static bool is_nothing(const struct modulus *prime, const struct point *point)
{
    return number_is_zero(point->z, prime->parts);
}

static void double_point(const struct modulus *prime, struct point *point)
{
    coordinate_t delta, gamma, beta, alpha, t, u;
    modular_multiply(prime, delta, point->z, point->z);
    modular_multiply(prime, gamma, point->y, point->y);
    modular_multiply(prime, beta, point->x, gamma);
    modular_subtract(prime, t, point->x, delta); /* alpha = 3 (x - delta) (x + delta) */
    modular_add(prime, u, point->x, delta);
    modular_multiply(prime, t, t, u);
    modular_add(prime, alpha, t, t);
    modular_add(prime, alpha, alpha, t);

    modular_add(prime, t, point->y, point->z); /* z = 2 y z */
    modular_multiply(prime, t, t, t);
    modular_subtract(prime, t, t, gamma);
    modular_subtract(prime, point->z, t, delta);

    modular_add(prime, t, beta, beta); /* x = alpha^2 - 8 beta */
    modular_add(prime, t, t, t);
    modular_multiply(prime, u, alpha, alpha);
    modular_subtract(prime, u, u, t);
    modular_subtract(prime, point->x, u, t);

    modular_subtract(prime, t, t, point->x); /* y = alpha (4 beta - x) - 8 gamma^2 */
    modular_multiply(prime, t, t, alpha);
    modular_multiply(prime, gamma, gamma, gamma);
    for (int i = 0; i < 3; i++)
        modular_add(prime, gamma, gamma, gamma);
    modular_subtract(prime, point->y, t, gamma);
}

static void add_point(const struct modulus *prime, struct point *point, const struct point *other)
{
    if (is_nothing(prime, other))
        return;
    if (is_nothing(prime, point)) {
        *point = *other;
        return;
    }
    coordinate_t zz1, zz2, u1, u2, s1, s2, h, r, hh, hhh, v;
    modular_multiply(prime, zz1, point->z, point->z);
    modular_multiply(prime, zz2, other->z, other->z);
    modular_multiply(prime, u1, point->x, zz2);
    modular_multiply(prime, u2, other->x, zz1);
    modular_multiply(prime, s1, point->y, zz2);
    modular_multiply(prime, s1, s1, other->z);
    modular_multiply(prime, s2, other->y, zz1);
    modular_multiply(prime, s2, s2, point->z);
    modular_subtract(prime, h, u2, u1);
    modular_subtract(prime, r, s2, s1);
    if (number_is_zero(h, prime->parts)) {
        if (number_is_zero(r, prime->parts))
            double_point(prime, point);
        else
            memset(point, 0, sizeof(*point));
        return;
    }
    modular_multiply(prime, hh, h, h);
    modular_multiply(prime, hhh, hh, h);
    modular_multiply(prime, v, u1, hh);
    modular_multiply(prime, point->z, point->z, other->z);
    modular_multiply(prime, point->z, point->z, h);

    modular_multiply(prime, point->x, r, r); /* x = r^2 - h^3 - 2 v */
    modular_subtract(prime, point->x, point->x, hhh);
    modular_subtract(prime, point->x, point->x, v);
    modular_subtract(prime, point->x, point->x, v);

    modular_subtract(prime, v, v, point->x); /* y = r (v - x) - s1 h^3 */
    modular_multiply(prime, v, v, r);
    modular_multiply(prime, s1, s1, hhh);
    modular_subtract(prime, point->y, v, s1);
}

/* Read a point, and make sure that it is on the curve. */
static bool read_point(const struct curve *curve, const struct modulus *prime, const uint8_t *data,
                       struct point *point)
{
    coordinate_t left, right, t;
    int parts = prime->parts;
    memset(point, 0, sizeof(*point));
    number_read(point->x, parts, data, curve->size);
    number_read(point->y, parts, data + curve->size, curve->size);
    point->z[0] = 1;
    if (number_compare(point->x, prime->number, parts) >= 0 ||
        number_compare(point->y, prime->number, parts) >= 0)
        return false;
    modular_enter(prime, point->x, point->x);
    modular_enter(prime, point->y, point->y);
    modular_enter(prime, point->z, point->z);

    modular_multiply(prime, left, point->y, point->y);
    modular_multiply(prime, right, point->x, point->x);
    for (int i = 0; i < 3; i++)
        modular_subtract(prime, right, right, point->z);
    modular_multiply(prime, right, right, point->x);
    number_read(t, parts, curve->b, curve->size);
    modular_enter(prime, t, t);
    modular_add(prime, right, right, t);
    return number_compare(left, right, parts) == 0;
}

/* Get an inverse, by calculating the power with the exponent modulus - 2. */
static void invert(const struct modulus *modulus, uint64_t *number)
{
    coordinate_t exponent;
    memcpy(exponent, modulus->number, sizeof(exponent));
    exponent[0] -= 2; /* the lowest part of all moduli here is larger than that */
    modular_power(modulus, number, number, exponent, modulus->parts);
}

static bool check_ecdsa(const struct public_key *key, enum hash_kind kind, const uint8_t *hash,
                        struct span signature)
{
    const struct curve *curve = &curves[key->kind];
    struct modulus prime, order;
    struct point points[4], sum;
    struct span content, r_bytes, s_bytes;
    coordinate_t r, s, u, v;
    modulus_init(&prime, curve->prime, curve->size);
    modulus_init(&order, curve->order, curve->size);
    int parts = prime.parts;
    if (key->point.size != 2 * curve->size ||
        !der_take(&signature, DER_SEQUENCE, &content) || signature.size > 0 ||
        !der_take_integer(&content, &r_bytes) || !der_take_integer(&content, &s_bytes) ||
        content.size > 0 || !number_read(r, parts, r_bytes.data, r_bytes.size) ||
        !number_read(s, parts, s_bytes.data, s_bytes.size) || number_is_zero(r, parts) ||
        number_is_zero(s, parts) || number_compare(r, order.number, parts) >= 0 ||
        number_compare(s, order.number, parts) >= 0 ||
        !read_point(curve, &prime, curve->start, &points[1]) ||
        !read_point(curve, &prime, key->point.data, &points[2]))
        return false;

    /* The hash is a number as well, of which only the start is used if it is too long. */
    size_t size = hash_size(kind) < curve->size ? hash_size(kind) : curve->size;
    number_read(u, parts, hash, size);
    if (number_compare(u, order.number, parts) >= 0)
        modular_subtract(&order, u, u, order.number);
    modular_enter(&order, s, s);
    invert(&order, s);
    modular_multiply(&order, u, u, s); /* only one is in the special form, so the result is not */
    modular_multiply(&order, v, r, s);

    /* u times the start plus v times the key has the x coordinate r. */
    memset(&points[0], 0, sizeof(points[0]));
    points[3] = points[1];
    add_point(&prime, &points[3], &points[2]);
    memset(&sum, 0, sizeof(sum));
    for (int bit = 64 * parts - 1; bit >= 0; bit--) {
        double_point(&prime, &sum);
        add_point(&prime, &sum, &points[number_bit(u, bit) + 2 * number_bit(v, bit)]);
    }
    if (is_nothing(&prime, &sum))
        return false;
    invert(&prime, sum.z);
    modular_multiply(&prime, sum.z, sum.z, sum.z);
    modular_multiply(&prime, sum.x, sum.x, sum.z);
    modular_leave(&prime, sum.x, sum.x);
    if (number_compare(sum.x, order.number, parts) >= 0) /* which is a bit less than the prime */
        modular_subtract(&order, sum.x, sum.x, order.number);
    return number_compare(sum.x, r, parts) == 0;
}

/* --- Both ------------------------------------------------------------------ */

bool signature_is_valid(const struct public_key *key, enum signature_scheme scheme,
                        const void *data, size_t size, struct span signature)
{
    uint8_t hash[HASH_MAX_SIZE];
    bool is_ecdsa = scheme >> 8 != 8 && (scheme & 0xFF) == 3;
    if (scheme == SIGNATURE_NONE || is_ecdsa != (key->kind != KEY_RSA))
        return false;
    hash_data(hash_of(scheme), data, size, hash);
    return is_ecdsa ? check_ecdsa(key, hash_of(scheme), hash, signature)
                    : check_rsa(key, scheme, hash, signature);
}
