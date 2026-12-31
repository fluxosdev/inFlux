#include "crypto.h"

#include "lib/string.h"

/* Numbers modulo 2^255 - 19, in five parts of 51 bits, or a little more between two operations. */

#define PARTS 5
#define MASK  ((1ul << 51) - 1)

typedef unsigned __int128 uint128_t;
typedef uint64_t number_t[PARTS];

static void add(number_t result, const number_t a, const number_t b)
{
    for (int i = 0; i < PARTS; i++)
        result[i] = a[i] + b[i];
}

/* Adds twice the modulus, so that no part gets negative. */
static void subtract(number_t result, const number_t a, const number_t b)
{
    for (int i = 0; i < PARTS; i++)
        result[i] = a[i] + (i == 0 ? 2 * (MASK - 18) : 2 * MASK) - b[i];
}

/* Bring the parts back to 51 bits. What is beyond the last one counts 19 times at the start. */
static void carry(number_t result, uint128_t parts[PARTS])
{
    for (int i = 0; i < PARTS - 1; i++) {
        parts[i + 1] += (uint64_t)(parts[i] >> 51);
        result[i] = (uint64_t)parts[i] & MASK;
    }
    result[4] = (uint64_t)parts[4] & MASK;
    uint128_t first = result[0] + (parts[4] >> 51) * 19;
    result[0] = (uint64_t)first & MASK;
    result[1] += (uint64_t)(first >> 51);
}

static void multiply(number_t result, const number_t a, const number_t b)
{
    uint128_t parts[PARTS] = { 0 };
    for (int i = 0; i < PARTS; i++) {
        for (int j = 0; j < PARTS; j++)
            parts[(i + j) % PARTS] += (uint128_t)a[i] * (i + j < PARTS ? b[j] : b[j] * 19);
    }
    carry(result, parts);
}

static void multiply_small(number_t result, const number_t a, uint64_t factor)
{
    uint128_t parts[PARTS];
    for (int i = 0; i < PARTS; i++)
        parts[i] = (uint128_t)a[i] * factor;
    carry(result, parts);
}

/* The inverse is the power with the exponent 2^255 - 21, which has all bits set but 2 and 4. */
static void invert(number_t result, const number_t a)
{
    number_t power;
    memcpy(power, a, sizeof(power));
    for (int bit = 253; bit >= 0; bit--) {
        multiply(power, power, power);
        if (bit != 2 && bit != 4)
            multiply(power, power, a);
    }
    memcpy(result, power, sizeof(power));
}

/* Exchange two numbers if `condition` is 1, and not if it is 0. */
static void swap_if(uint64_t condition, number_t a, number_t b)
{
    for (int i = 0; i < PARTS; i++) {
        uint64_t change = -condition & (a[i] ^ b[i]);
        a[i] ^= change;
        b[i] ^= change;
    }
}

static void read_number(number_t number, const uint8_t *bytes)
{
    memset(number, 0, sizeof(number_t));
    for (int bit = 0; bit < 255; bit++) /* the last one is ignored */
        number[bit / 51] |= (uint64_t)(bytes[bit / 8] >> bit % 8 & 1) << bit % 51;
}

static void write_number(uint8_t *bytes, const number_t number)
{
    uint64_t x[PARTS], reduced[PARTS];
    memcpy(x, number, sizeof(x));
    for (int round = 0; round < 2; round++) {
        for (int i = 0; i < PARTS; i++) {
            x[(i + 1) % PARTS] += (x[i] >> 51) * (i == PARTS - 1 ? 19 : 1);
            x[i] &= MASK;
        }
    }
    /* Subtract the modulus if the number is not less than that. Adding 19 shows whether it is. */
    uint64_t over = 19;
    for (int i = 0; i < PARTS; i++) {
        reduced[i] = x[i] + over;
        over = reduced[i] >> 51;
        reduced[i] &= MASK;
    }
    swap_if(over, x, reduced);
    memset(bytes, 0, X25519_SIZE);
    for (int bit = 0; bit < 255; bit++)
        bytes[bit / 8] |= (uint8_t)((x[bit / 51] >> bit % 51 & 1) << bit % 8);
}

/* Multiply the point on the curve y^2 = x^3 + 486662 x^2 + x that has the coordinate `x` by the
 * private key. Only x is needed for that, as a fraction with the denominator z. For each bit of the
 * key, there are the points n and n + 1, which become 2n and 2n + 1, or 2n + 1 and 2n + 2. */
static void multiply_point(const uint8_t *private_key, const uint8_t *point, uint8_t *result)
{
    uint8_t key[X25519_SIZE];
    memcpy(key, private_key, sizeof(key));
    key[0] &= 0xF8;
    key[31] = (key[31] & 0x7F) | 0x40;

    number_t x1, x2 = { 1 }, z2 = { 0 }, x3, z3 = { 1 };
    number_t a, b, c, d, e, aa, bb, da, cb;
    read_number(x1, point);
    memcpy(x3, x1, sizeof(x3));
    uint64_t swapped = 0;
    for (int bit = 254; bit >= 0; bit--) {
        uint64_t value = key[bit / 8] >> bit % 8 & 1;
        swap_if(swapped ^ value, x2, x3);
        swap_if(swapped ^ value, z2, z3);
        swapped = value;

        add(a, x2, z2);
        subtract(b, x2, z2);
        add(c, x3, z3);
        subtract(d, x3, z3);
        multiply(da, d, a);
        multiply(cb, c, b);
        multiply(aa, a, a);
        multiply(bb, b, b);
        subtract(e, aa, bb);

        add(x3, da, cb);
        multiply(x3, x3, x3);
        subtract(z3, da, cb);
        multiply(z3, z3, z3);
        multiply(z3, z3, x1);
        multiply(x2, aa, bb);
        multiply_small(z2, e, 121665);
        add(z2, z2, aa);
        multiply(z2, z2, e);
    }
    swap_if(swapped, x2, x3);
    swap_if(swapped, z2, z3);
    invert(z2, z2);
    multiply(x2, x2, z2);
    write_number(result, x2);
}

void x25519_public_key(const uint8_t private_key[X25519_SIZE], uint8_t public_key[X25519_SIZE])
{
    static const uint8_t start[X25519_SIZE] = { 9 };
    multiply_point(private_key, start, public_key);
}

bool x25519(const uint8_t private_key[X25519_SIZE], const uint8_t other_key[X25519_SIZE],
            uint8_t secret[X25519_SIZE])
{
    static const uint8_t zero[X25519_SIZE];
    multiply_point(private_key, other_key, secret);
    return !is_equal(secret, zero, sizeof(zero));
}
