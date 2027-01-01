#include "engine.h"

/*
 * Writing numbers so that reading them gives exactly the same ones, and the other way round. A
 * double is a fraction of two whole numbers, which can have hundreds of digits. With those, all of
 * this is exact. The way to find the shortest text is by Steele and White, "How to Print
 * Floating-Point Numbers Accurately".
 */

#define PARTS      52 /* of 32 bits each */
#define MAX_DIGITS 40 /* that are read. What follows can only make a difference in a tie */

struct big {
    int count;
    uint32_t parts[PARTS]; /* the lowest one first */
};

/* --- Large whole numbers ------------------------------------------------------------ */

static void big_set(struct big *big, uint64_t value)
{
    big->parts[0] = (uint32_t)value;
    big->parts[1] = (uint32_t)(value >> 32);
    big->count = value >> 32 ? 2 : value ? 1 : 0;
}

/* big = big * factor + more */
static void big_multiply(struct big *big, uint32_t factor, uint32_t more)
{
    uint64_t carry = more;
    for (int i = 0; i < big->count; i++) {
        carry += (uint64_t)big->parts[i] * factor;
        big->parts[i] = (uint32_t)carry;
        carry >>= 32;
    }
    if (carry && big->count < PARTS)
        big->parts[big->count++] = (uint32_t)carry;
}

static void big_multiply_power(struct big *big, int exponent) /* of 10 */
{
    for (; exponent >= 9; exponent -= 9)
        big_multiply(big, 1000000000, 0);
    for (; exponent > 0; exponent--)
        big_multiply(big, 10, 0);
}

static void big_shift(struct big *big, int bits)
{
    int whole = bits / 32;
    if (big->count == 0)
        return;
    if (bits % 32)
        big_multiply(big, 1u << bits % 32, 0);
    if (whole == 0 || big->count + whole > PARTS)
        return;
    memmove(big->parts + whole, big->parts, (size_t)big->count * sizeof(big->parts[0]));
    memset(big->parts, 0, (size_t)whole * sizeof(big->parts[0]));
    big->count += whole;
}

static int big_compare(const struct big *a, const struct big *b)
{
    if (a->count != b->count)
        return a->count < b->count ? -1 : 1;
    for (int i = a->count - 1; i >= 0; i--) {
        if (a->parts[i] != b->parts[i])
            return a->parts[i] < b->parts[i] ? -1 : 1;
    }
    return 0;
}

static void big_add(struct big *a, const struct big *b)
{
    uint64_t carry = 0;
    int count = a->count > b->count ? a->count : b->count;
    for (int i = 0; i < count; i++) {
        carry += (uint64_t)(i < a->count ? a->parts[i] : 0) + (i < b->count ? b->parts[i] : 0);
        a->parts[i] = (uint32_t)carry;
        carry >>= 32;
    }
    a->count = count;
    if (carry && a->count < PARTS)
        a->parts[a->count++] = (uint32_t)carry;
}

/* a = a - b, where a is not smaller. */
static void big_subtract(struct big *a, const struct big *b)
{
    int64_t borrow = 0;
    for (int i = 0; i < a->count; i++) {
        borrow += (int64_t)a->parts[i] - (i < b->count ? b->parts[i] : 0);
        a->parts[i] = (uint32_t)borrow;
        borrow >>= 32;
    }
    while (a->count > 0 && a->parts[a->count - 1] == 0)
        a->count--;
}

/* Compare a + b with c. */
static int big_compare_sum(const struct big *a, const struct big *b, const struct big *c)
{
    struct big sum = *a;
    big_add(&sum, b);
    return big_compare(&sum, c);
}

static int big_bits(const struct big *big)
{
    return big->count == 0 ? 0 : 32 * big->count - __builtin_clz(big->parts[big->count - 1]);
}

/* --- Writing ---------------------------------------------------------------------------- */

/* A number as a fraction. */
struct ratio {
    struct big above, below;
    struct big margin_above, margin_below; /* half the distance to the next numbers */
    bool is_even;
};

static void make_ratio(double number, struct ratio *ratio)
{
    uint64_t bits;
    memcpy(&bits, &number, sizeof(bits));
    int exponent = (int)(bits >> 52 & 0x7FF);
    uint64_t digits = bits & 0xFFFFFFFFFFFFF;
    bool is_edge = digits == 0 && exponent > 1; /* the number below is only half as far away */
    if (exponent > 0)
        digits |= 1ull << 52;
    else
        exponent = 1;
    exponent -= 1075;
    ratio->is_even = !(digits & 1);
    big_set(&ratio->above, digits);
    big_set(&ratio->below, 1);
    big_set(&ratio->margin_above, 1);
    big_set(&ratio->margin_below, 1);
    big_shift(&ratio->above, (exponent > 0 ? exponent : 0) + 1 + is_edge);
    big_shift(&ratio->below, (exponent < 0 ? -exponent : 0) + 1 + is_edge);
    big_shift(&ratio->margin_above, (exponent > 0 ? exponent : 0) + is_edge);
    big_shift(&ratio->margin_below, exponent > 0 ? exponent : 0);
}

/* Multiply or divide it by a power of 10. */
static void scale_ratio(struct ratio *ratio, int exponent)
{
    if (exponent < 0) {
        big_multiply_power(&ratio->below, -exponent);
        return;
    }
    big_multiply_power(&ratio->above, exponent);
    big_multiply_power(&ratio->margin_above, exponent);
    big_multiply_power(&ratio->margin_below, exponent);
}

/* The next digit of a fraction that is less than 10. */
static int next_digit(struct ratio *ratio)
{
    int digit = 0;
    while (big_compare(&ratio->above, &ratio->below) >= 0) {
        big_subtract(&ratio->above, &ratio->below);
        digit++;
    }
    return digit;
}

/* So that the number is 0.ddd * 10^result. */
static int guess_exponent(double number)
{
    return (int)ceil(log10(number) - 1e-10);
}

/* Add one to the last digit. Returns whether that gives one more digit. */
static bool round_up(char *digits, int count)
{
    int i = count - 1;
    while (i >= 0 && digits[i] == '9')
        digits[i--] = '0';
    if (i >= 0) {
        digits[i]++;
        return false;
    }
    digits[0] = '1';
    return true;
}

/* Get the shortest digits for a number above 0, which is 0.ddd * 10^exponent. */
static int shortest_digits(double number, char digits[32], int *exponent)
{
    struct ratio ratio;
    make_ratio(number, &ratio);
    *exponent = guess_exponent(number);
    scale_ratio(&ratio, -*exponent);
    int order = big_compare_sum(&ratio.above, &ratio.margin_above, &ratio.below);
    if (ratio.is_even ? order >= 0 : order > 0)
        ++*exponent;
    else
        scale_ratio(&ratio, 1);
    for (int count = 0;;) {
        int digit = next_digit(&ratio);
        int low = big_compare(&ratio.above, &ratio.margin_below);
        int high = big_compare_sum(&ratio.above, &ratio.margin_above, &ratio.below);
        bool is_low = ratio.is_even ? low <= 0 : low < 0;
        bool is_high = ratio.is_even ? high >= 0 : high > 0;
        digits[count++] = (char)('0' + digit);
        if (!is_low && !is_high) {
            scale_ratio(&ratio, 1);
            continue;
        }
        /* If both are possible, take the closer one, or else the one that is even. */
        int half = big_compare_sum(&ratio.above, &ratio.above, &ratio.below);
        bool is_closer = half > 0 || (half == 0 && digit % 2 != 0);
        if (is_high && (!is_low || is_closer) && round_up(digits, count))
            ++*exponent;
        while (count > 1 && digits[count - 1] == '0')
            count--;
        return count;
    }
}

/* Get digits that are rounded: `count` of them, or with `is_fixed` so many after the point. */
static int exact_digits(double number, int count, bool is_fixed, char *digits, int *exponent)
{
    struct ratio ratio;
    make_ratio(number, &ratio);
    *exponent = guess_exponent(number);
    scale_ratio(&ratio, -*exponent);
    if (big_compare(&ratio.above, &ratio.below) >= 0)
        ++*exponent;
    else
        scale_ratio(&ratio, 1);
    if (is_fixed)
        count += *exponent;
    if (count < 0)
        return 0;
    for (int i = 0; i < count; i++) {
        digits[i] = (char)('0' + next_digit(&ratio));
        scale_ratio(&ratio, 1);
    }
    /* What is left is less than 10 now. */
    big_multiply(&ratio.below, 5, 0);
    if (big_compare(&ratio.above, &ratio.below) < 0)
        return count;
    if (count == 0) {
        digits[count++] = '1';
        ++*exponent;
    } else if (round_up(digits, count)) {
        ++*exponent;
        if (is_fixed)
            digits[count++] = '0';
    }
    return count;
}

/* Infinity, 0 and so on. Returns 0 for all others. */
static size_t write_special(double number, char *text)
{
    return (size_t)snprintf(text, 16, "%s", number != number ? "NaN"
                                            : number == INFINITY ? "Infinity"
                                            : number == -INFINITY ? "-Infinity" : "");
}

size_t js_write_number(double number, char text[MAX_NUMBER_TEXT])
{
    size_t length = write_special(number, text);
    if (length > 0)
        return length;
    if (fabs(number) < 1e15 && number == (double)(int64_t)number)
        return (size_t)snprintf(text, MAX_NUMBER_TEXT, "%ld", (int64_t)number);
    char digits[32];
    int exponent, count = shortest_digits(fabs(number), digits, &exponent);
    if (number < 0)
        text[length++] = '-';
    if (exponent > 21 || exponent < -5) {
        text[length++] = digits[0];
        if (count > 1)
            text[length++] = '.';
        for (int i = 1; i < count; i++)
            text[length++] = digits[i];
        exponent--;
        return length + (size_t)snprintf(text + length, 16, "e%s%d", exponent > 0 ? "+" : "",
                                         exponent);
    }
    if (exponent <= 0) {
        text[length++] = '0';
        text[length++] = '.';
        for (int i = exponent; i < 0; i++)
            text[length++] = '0';
    }
    for (int i = 0; i < count || i < exponent; i++) {
        if (i == exponent && i > 0)
            text[length++] = '.';
        text[length++] = i < count ? digits[i] : '0';
    }
    text[length] = '\0';
    return length;
}

size_t js_write_number_as(double number, enum js_number_form form, int digits, char text[512])
{
    if (number != number || fabs(number) == INFINITY ||
        (form == NUMBER_FIXED && fabs(number) >= 1e21))
        return js_write_number(number, text);
    char found[160];
    int exponent = form == NUMBER_FIXED ? 0 : 1;
    int wanted = form == NUMBER_EXPONENT ? digits + 1 : digits;
    int count = number == 0 ? 0 : exact_digits(fabs(number), wanted, form == NUMBER_FIXED, found,
                                               &exponent);
    size_t length = 0;
    bool is_zero = true;
    for (int i = 0; i < count; i++)
        is_zero &= found[i] == '0';
    if (number < 0 && !(is_zero && form != NUMBER_FIXED))
        text[length++] = '-';
    if (form == NUMBER_EXPONENT ||
        (form == NUMBER_PRECISION && (exponent < -5 || exponent > digits))) {
        for (int i = 0; i < wanted; i++) {
            if (i == 1)
                text[length++] = '.';
            text[length++] = i < count ? found[i] : '0';
        }
        exponent--;
        return length + (size_t)snprintf(text + length, 16, "e%s%d", exponent >= 0 ? "+" : "",
                                         exponent);
    }
    int after = form == NUMBER_FIXED ? digits : digits - exponent;
    if (count == 0)
        exponent = form == NUMBER_FIXED ? 0 : 1; /* so there are only zeros */
    if (exponent < 1)
        text[length++] = '0';
    for (int i = 0; i < exponent; i++)
        text[length++] = i < count ? found[i] : '0';
    if (after > 0)
        text[length++] = '.';
    for (int i = exponent; i < exponent + after; i++)
        text[length++] = i >= 0 && i < count ? found[i] : '0';
    text[length] = '\0';
    return length;
}

size_t js_write_number_in(double number, int base, char text[MAX_DIGITS_TEXT])
{
    static const char names[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    size_t length = write_special(number, text);
    if (length > 0)
        return length;
    char whole_digits[MAX_DIGITS_TEXT];
    size_t count = 0;
    double size = fabs(number), whole = floor(size), fraction = size - whole;
    uint64_t bits;
    memcpy(&bits, &size, sizeof(bits));
    bits++;
    double next;
    memcpy(&next, &bits, sizeof(next));
    double step = fmax((next - size) / 2, 4.9406564584124654e-324); /* what makes no difference */

    char after[MAX_DIGITS_TEXT];
    size_t after_count = 0;
    while (fraction >= step && after_count + 1 < sizeof(after)) {
        fraction *= base;
        step *= base;
        int digit = (int)fraction;
        after[after_count++] = names[digit];
        fraction -= digit;
        if (fraction <= 0.5 && !(fraction == 0.5 && digit & 1))
            continue;
        if (fraction + step <= 1)
            continue;
        while (after_count > 0 && after[after_count - 1] == names[base - 1])
            after_count--;
        if (after_count == 0) {
            whole += 1;
        } else {
            char last = after[after_count - 1];
            after[after_count - 1] = last == '9' ? 'a' : (char)(last + 1);
        }
        break;
    }
    do {
        double digit = fmod(whole, base);
        whole_digits[count++] = names[(int)digit];
        whole = (whole - digit) / base;
    } while (whole > 0 && count < sizeof(whole_digits));
    if (number < 0)
        text[length++] = '-';
    while (count > 0 && length + 2 < MAX_DIGITS_TEXT)
        text[length++] = whole_digits[--count];
    if (after_count > 0)
        text[length++] = '.';
    for (size_t i = 0; i < after_count && length + 1 < MAX_DIGITS_TEXT; i++)
        text[length++] = after[i];
    text[length] = '\0';
    return length;
}

/* --- Reading ----------------------------------------------------------------------------- */

static double from_parts(uint64_t digits, int exponent)
{
    /* Powers of two are exact, but there can be none that is so small. */
    for (; exponent < -1000; exponent += 1000)
        return from_parts(digits, exponent + 1000) * 0x1p-1000;
    double power;
    uint64_t bits = (uint64_t)(exponent + 1023) << 52;
    memcpy(&power, &bits, sizeof(power));
    return (double)digits * power;
}

/* The number closest to digits * 10^exponent. */
static double make_number(const struct big *digits, int exponent)
{
    struct big above = *digits, below;
    big_set(&below, 1);
    if (exponent >= 0)
        big_multiply_power(&above, exponent);
    else
        big_multiply_power(&below, -exponent);

    /* Divide them so that there are 54 or 55 bits, of which the last ones are for rounding. */
    int shift = 55 - (big_bits(&above) - big_bits(&below));
    int lowest = 1074 + 1; /* there are fewer bits for the smallest numbers */
    if (shift > lowest)
        shift = lowest;
    if (shift > 0)
        big_shift(&above, shift);
    else
        big_shift(&below, -shift);
    uint64_t result = 0;
    int bits = big_bits(&above) - big_bits(&below);
    if (bits < 0)
        bits = 0;
    big_shift(&below, bits);
    for (; bits >= 0; bits--) {
        result <<= 1;
        if (big_compare(&above, &below) >= 0) {
            big_subtract(&above, &below);
            result |= 1;
        }
        big_multiply(&above, 2, 0);
    }
    bool has_rest = above.count > 0;
    int extra = 0;
    while (result >> (53 + extra))
        extra++;
    if (extra == 0 && shift == lowest)
        extra = 1;
    if (extra > 0) {
        uint64_t half = 1ull << (extra - 1), rest = result & ((1ull << extra) - 1);
        result >>= extra;
        if (rest > half || (rest == half && (has_rest || result & 1)))
            result++;
    }
    int power = extra - shift;
    if (power > 971 || (power == 971 && result >> 53))
        return INFINITY;
    return from_parts(result, power);
}

static bool is_decimal(char c)
{
    return c >= '0' && c <= '9';
}

size_t js_read_number(const char *text, size_t length, double *number)
{
    static const double powers[] = { 1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11,
                                     1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21,
                                     1e22 };
    static const char infinity[] = "Infinity";
    size_t at = 0;
    bool is_negative = length > 0 && text[0] == '-';
    at += length > 0 && (text[0] == '-' || text[0] == '+');
    if (length - at >= strlen(infinity) && memcmp(text + at, infinity, strlen(infinity)) == 0) {
        *number = is_negative ? -INFINITY : INFINITY;
        return at + strlen(infinity);
    }
    struct big digits;
    uint64_t start = 0; /* the first digits, which mostly are all */
    int count = 0, exponent = 0;
    bool has_digits = false, has_point = false, has_rest = false;
    big_set(&digits, 0);
    for (; at < length; at++) {
        char c = text[at];
        if (c == '.' && !has_point) {
            has_point = true;
            continue;
        }
        if (!is_decimal(c))
            break;
        has_digits = true;
        if (count == 0 && c == '0') {
            exponent -= has_point;
            continue;
        }
        if (count < MAX_DIGITS) {
            if (count < 19) {
                start = start * 10 + (uint64_t)(c - '0');
            } else {
                if (count == 19)
                    big_set(&digits, start);
                big_multiply(&digits, 10, (uint32_t)(c - '0'));
            }
            count++;
            exponent -= has_point;
        } else {
            has_rest |= c != '0';
            exponent += !has_point;
        }
    }
    if (!has_digits)
        return 0;
    if (at < length && (text[at] == 'e' || text[at] == 'E')) {
        size_t after = at + 1;
        bool is_below = after < length && text[after] == '-';
        after += after < length && (text[after] == '-' || text[after] == '+');
        int power = 0;
        bool is_valid = after < length && is_decimal(text[after]);
        for (; after < length && is_decimal(text[after]); after++)
            power = power < 100000 ? power * 10 + (text[after] - '0') : power;
        if (is_valid) {
            exponent += is_below ? -power : power;
            at = after;
        }
    }
    double result;
    if (count == 0) {
        result = 0;
    } else if (count <= 15 && exponent >= -22 && exponent <= 22) { /* both are exact */
        result = exponent < 0 ? (double)start / powers[-exponent]
                              : (double)start * powers[exponent];
    } else if (count + exponent > 310) {
        result = INFINITY;
    } else if (count + exponent < -324) {
        result = 0;
    } else {
        if (count <= 19)
            big_set(&digits, start);
        if (has_rest) {
            big_multiply(&digits, 10, 1);
            exponent--;
        }
        result = make_number(&digits, exponent);
    }
    *number = is_negative ? -result : result;
    return at;
}

double js_read_digits(const char *text, size_t length, int base)
{
    double number = 0;
    for (size_t i = 0; i < length; i++) {
        char c = text[i];
        int digit = is_decimal(c) ? c - '0'
                  : (c | 32) >= 'a' && (c | 32) <= 'z' ? (c | 32) - 'a' + 10 : 99;
        if (digit >= base)
            return NAN;
        number = number * base + digit;
    }
    return length > 0 ? number : NAN;
}

double js_read_all(const char *text, size_t length)
{
    while (length > 0 && js_is_space((uint8_t)text[0]))
        text++, length--;
    while (length > 0 && js_is_space((uint8_t)text[length - 1]))
        length--;
    if (length == 0)
        return 0;
    if (length > 2 && text[0] == '0') {
        char kind = (char)(text[1] | 32);
        int base = kind == 'x' ? 16 : kind == 'o' ? 8 : kind == 'b' ? 2 : 0;
        if (base)
            return js_read_digits(text + 2, length - 2, base);
    }
    double number;
    return js_read_number(text, length, &number) == length ? number : NAN;
}
