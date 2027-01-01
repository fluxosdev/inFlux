#include <math.h>
#include <stdbool.h>

/*
 * The x87 can do most of this by itself, with more digits than a double has. That is slower than
 * what other libraries do with SSE, but there is not much that can go wrong.
 */

double sqrt(double x)
{
    double result;
    __asm__("sqrtsd %1, %0" : "=x"(result) : "x"(x));
    return result;
}

float sqrtf(float x)
{
    float result;
    __asm__("sqrtss %1, %0" : "=x"(result) : "x"(x));
    return result;
}

double fabs(double x)
{
    return __builtin_fabs(x);
}

float fabsf(float x)
{
    return __builtin_fabsf(x);
}

/* --- Rounding -------------------------------------------------------------- */

/* From here on, a double has no digits after the point. */
#define ALWAYS_WHOLE  0x1p52
#define ALWAYS_WHOLEF 0x1p23f

double floor(double x)
{
    if (!(fabs(x) < ALWAYS_WHOLE)) /* also if it is not a number */
        return x;
    double whole = (double)(long long)x;
    if (whole > x)
        whole -= 1;
    return __builtin_copysign(whole, x);
}

float floorf(float x)
{
    if (!(fabsf(x) < ALWAYS_WHOLEF))
        return x;
    float whole = (float)(int)x;
    if (whole > x)
        whole -= 1;
    return __builtin_copysignf(whole, x);
}

double ceil(double x)
{
    return -floor(-x);
}

float ceilf(float x)
{
    return -floorf(-x);
}

double fmod(double x, double y)
{
    long double result;
    /* Each step only takes away a part, until bit 10 of the status is clear. */
    __asm__("1: fprem\n\tfnstsw %%ax\n\ttestb $4, %%ah\n\tjnz 1b"
            : "=t"(result) : "0"((long double)x), "u"((long double)y) : "ax", "cc");
    return (double)result;
}

/* If one of them is not a number, the result is the other one. */
double fmin(double x, double y)
{
    return x < y || isnan(y) ? x : y;
}

double fmax(double x, double y)
{
    return x > y || isnan(y) ? x : y;
}

/* --- Angles ---------------------------------------------------------------- */

/* The instructions need an angle below 2^63. Nothing sensible is that large. They know 66 bits of
 * pi, so the further an angle is from zero, the fewer digits of the result are right. */
static long double reduce(double x)
{
    return fabs(x) < 0x1p62 ? (long double)x : (long double)(x - x);
}

double sin(double x)
{
    long double result;
    __asm__("fsin" : "=t"(result) : "0"(reduce(x)));
    return (double)result;
}

double cos(double x)
{
    long double result;
    __asm__("fcos" : "=t"(result) : "0"(reduce(x)));
    return (double)result;
}

double tan(double x)
{
    long double result;
    __asm__("fptan\n\tfstp %%st(0)" : "=t"(result) : "0"(reduce(x)) : "st(7)");
    return (double)result;
}

static long double arc_tangent(long double y, long double x)
{
    long double result;
    __asm__("fpatan" : "=t"(result) : "0"(x), "u"(y) : "st(1)");
    return result;
}

static long double root(long double x)
{
    long double result;
    __asm__("fsqrt" : "=t"(result) : "0"(x));
    return result;
}

double atan2(double y, double x)
{
    return (double)arc_tangent(y, x);
}

double atan(double x)
{
    return (double)arc_tangent(x, 1);
}

double asin(double x)
{
    long double wide = x;
    return (double)arc_tangent(wide, root((1 - wide) * (1 + wide)));
}

double acos(double x)
{
    long double wide = x;
    return (double)arc_tangent(root((1 - wide) * (1 + wide)), wide);
}

/* --- Powers ---------------------------------------------------------------- */

/* factor * log2(x) */
static long double logarithm(long double x, long double factor)
{
    long double result;
    __asm__("fyl2x" : "=t"(result) : "0"(x), "u"(factor) : "st(1)");
    return result;
}

/* 2 to the power of x. The instruction for that only works from -1 to 1, so the whole part goes
 * directly into the exponent of the result. */
static double power_of_two(long double x)
{
    if (x != x)
        return (double)x;
    if (x > 1100)
        return __builtin_inf();
    if (x < -1100)
        return 0;
    long double whole, result;
    __asm__("frndint" : "=t"(whole) : "0"(x));
    __asm__("f2xm1" : "=t"(result) : "0"(x - whole));
    __asm__("fscale" : "=t"(result) : "0"(result + 1), "u"(whole));
    return (double)result;
}

#define LOG2_E  1.4426950408889634073599246810018921L
#define LN_2    0.6931471805599453094172321214581766L
#define LOG10_2 0.3010299956639811952137388947244930L

double exp(double x)
{
    return power_of_two(x * LOG2_E);
}

double log(double x)
{
    return (double)logarithm(x, LN_2);
}

double log2(double x)
{
    return (double)logarithm(x, 1);
}

double log10(double x)
{
    return (double)logarithm(x, LOG10_2);
}

double pow(double x, double y)
{
    if (y == 0 || x == 1)
        return 1;
    if (isnan(x) || isnan(y))
        return x + y;
    bool is_whole = floor(y) == y;
    /* Numbers this large are all even. */
    bool is_odd = is_whole && fabs(y) < 0x1p53 && ((long long)y & 1);
    bool is_negative = __builtin_signbit(x);
    double size = fabs(x), result;
    if (size == 0 || isinf(size))
        result = (size == 0) == (y > 0) ? 0 : __builtin_inf();
    else if (is_negative && !is_whole && !isinf(y))
        return NAN;
    else if (size == 1)
        result = 1;
    else
        result = power_of_two(logarithm(size, y));
    return is_negative && is_odd ? -result : result;
}

/* --- The same for float ---------------------------------------------------- */

float fmodf(float x, float y) { return (float)fmod(x, y); }
float fminf(float x, float y) { return (float)fmin(x, y); }
float fmaxf(float x, float y) { return (float)fmax(x, y); }
float sinf(float x) { return (float)sin(x); }
float cosf(float x) { return (float)cos(x); }
float tanf(float x) { return (float)tan(x); }
float asinf(float x) { return (float)asin(x); }
float acosf(float x) { return (float)acos(x); }
float atanf(float x) { return (float)atan(x); }
float atan2f(float y, float x) { return (float)atan2(y, x); }
float expf(float x) { return (float)exp(x); }
float logf(float x) { return (float)log(x); }
float log2f(float x) { return (float)log2(x); }
float log10f(float x) { return (float)log10(x); }
float powf(float x, float y) { return (float)pow(x, y); }
