#include "crypto.h"

#include "lib/string.h"

/*
 * Multiplication is by Montgomery's method: numbers are kept multiplied by R = 2^(64 * parts), and
 * each multiplication divides by R again, which needs no division by the modulus itself.
 */

typedef unsigned __int128 uint128_t;

bool number_read(uint64_t *number, int parts, const uint8_t *data, size_t size)
{
    while (size > 0 && data[0] == 0) {
        data++;
        size--;
    }
    if (size > (size_t)parts * 8)
        return false;
    memset(number, 0, (size_t)parts * sizeof(*number));
    for (size_t i = 0; i < size; i++)
        number[i / 8] |= (uint64_t)data[size - 1 - i] << i % 8 * 8;
    return true;
}

void number_write(const uint64_t *number, uint8_t *data, size_t size)
{
    for (size_t i = 0; i < size; i++)
        data[size - 1 - i] = (uint8_t)(number[i / 8] >> i % 8 * 8);
}

int number_compare(const uint64_t *a, const uint64_t *b, int parts)
{
    for (int i = parts - 1; i >= 0; i--) {
        if (a[i] != b[i])
            return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

bool number_is_zero(const uint64_t *number, int parts)
{
    for (int i = 0; i < parts; i++) {
        if (number[i] != 0)
            return false;
    }
    return true;
}

bool number_bit(const uint64_t *number, int bit)
{
    return number[bit / 64] >> bit % 64 & 1;
}

int number_bits(const uint64_t *number, int parts)
{
    int bits = parts * 64;
    while (bits > 0 && !number_bit(number, bits - 1))
        bits--;
    return bits;
}

/* Both return what does not fit into the result any more. */
static uint64_t add(uint64_t *result, const uint64_t *a, const uint64_t *b, int parts)
{
    uint64_t over = 0;
    for (int i = 0; i < parts; i++) {
        uint128_t sum = (uint128_t)a[i] + b[i] + over;
        result[i] = (uint64_t)sum;
        over = (uint64_t)(sum >> 64);
    }
    return over;
}

static uint64_t subtract(uint64_t *result, const uint64_t *a, const uint64_t *b, int parts)
{
    uint64_t under = 0;
    for (int i = 0; i < parts; i++) {
        uint128_t difference = (uint128_t)a[i] - b[i] - under;
        result[i] = (uint64_t)difference;
        under = (uint64_t)(difference >> 64) & 1;
    }
    return under;
}

void modular_add(const struct modulus *modulus, uint64_t *result, const uint64_t *a,
                 const uint64_t *b)
{
    uint64_t over = add(result, a, b, modulus->parts);
    if (over || number_compare(result, modulus->number, modulus->parts) >= 0)
        subtract(result, result, modulus->number, modulus->parts);
}

void modular_subtract(const struct modulus *modulus, uint64_t *result, const uint64_t *a,
                      const uint64_t *b)
{
    if (subtract(result, a, b, modulus->parts))
        add(result, result, modulus->number, modulus->parts);
}

void modular_multiply(const struct modulus *modulus, uint64_t *result, const uint64_t *a,
                      const uint64_t *b)
{
    int parts = modulus->parts;
    uint64_t sum[MAX_PARTS + 2] = { 0 };
    for (int i = 0; i < parts; i++) {
        uint64_t over = 0;
        for (int j = 0; j < parts; j++) {
            uint128_t value = (uint128_t)a[i] * b[j] + sum[j] + over;
            sum[j] = (uint64_t)value;
            over = (uint64_t)(value >> 64);
        }
        uint128_t top = (uint128_t)sum[parts] + over;
        sum[parts] = (uint64_t)top;
        sum[parts + 1] = (uint64_t)(top >> 64);

        /* Add a multiple of the modulus that makes the lowest part 0, and leave that out. */
        uint64_t factor = sum[0] * modulus->inverse;
        uint128_t value = (uint128_t)factor * modulus->number[0] + sum[0];
        over = (uint64_t)(value >> 64);
        for (int j = 1; j < parts; j++) {
            value = (uint128_t)factor * modulus->number[j] + sum[j] + over;
            sum[j - 1] = (uint64_t)value;
            over = (uint64_t)(value >> 64);
        }
        top = (uint128_t)sum[parts] + over;
        sum[parts - 1] = (uint64_t)top;
        sum[parts] = sum[parts + 1] + (uint64_t)(top >> 64);
    }
    if (sum[parts] || number_compare(sum, modulus->number, parts) >= 0)
        subtract(sum, sum, modulus->number, parts);
    memcpy(result, sum, (size_t)parts * sizeof(*result));
}

bool modulus_init(struct modulus *modulus, const uint8_t *data, size_t size)
{
    while (size > 0 && data[0] == 0) {
        data++;
        size--;
    }
    if (size < 32 || size > MAX_BITS / 8 || data[size - 1] % 2 == 0)
        return false;
    int parts = modulus->parts = (int)(size + 7) / 8;
    number_read(modulus->number, parts, data, size);

    /* Each step doubles the number of bits that are right, which are three at first. */
    uint64_t inverse = modulus->number[0];
    for (int i = 0; i < 5; i++)
        inverse *= 2 - modulus->number[0] * inverse;
    modulus->inverse = -inverse;

    /* R * R, by doubling 1. */
    uint64_t *square = modulus->square;
    memset(square, 0, sizeof(modulus->square));
    square[0] = 1;
    for (int i = 0; i < 2 * 64 * parts; i++)
        modular_add(modulus, square, square, square);
    return true;
}

void modular_enter(const struct modulus *modulus, uint64_t *result, const uint64_t *number)
{
    modular_multiply(modulus, result, number, modulus->square);
}

void modular_leave(const struct modulus *modulus, uint64_t *result, const uint64_t *number)
{
    static const uint64_t one[MAX_PARTS] = { 1 };
    modular_multiply(modulus, result, number, one);
}

void modular_power(const struct modulus *modulus, uint64_t *result, const uint64_t *base,
                   const uint64_t *exponent, int exponent_parts)
{
    uint64_t power[MAX_PARTS];
    size_t size = (size_t)modulus->parts * sizeof(*power);
    memcpy(power, base, size);
    for (int bit = number_bits(exponent, exponent_parts) - 2; bit >= 0; bit--) {
        modular_multiply(modulus, power, power, power);
        if (number_bit(exponent, bit))
            modular_multiply(modulus, power, power, base);
    }
    memcpy(result, power, size);
}
