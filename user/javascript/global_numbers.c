#include "engine.h"

/* Number and Math. */

/* --- Number ---------------------------------------------------------------------- */

JS_FUNCTION(number_new)
{
    js_value target = js.new_target, number = js_number(count > 0 ? js_to_number(arguments[0]) : 0);
    if (target == JS_UNDEFINED)
        return number;
    struct js_object *object = js_make(CLASS_PRIMITIVE, js.number_prototype);
    object->primitive = number;
    return js_from_object(object);
}

static double self_number(js_value self)
{
    if (js_is_class(self, CLASS_PRIMITIVE))
        self = js_as_object(self)->primitive;
    if (!js_is_number(self))
        js_throw(JS_TYPE_ERROR, "this is no number");
    return js_as_number(self);
}

enum { CHECK_FINITE, CHECK_NAN, CHECK_INTEGER, CHECK_SAFE };

static bool check(double number, int option)
{
    if (option == CHECK_NAN)
        return number != number;
    return isfinite(number) && (option == CHECK_FINITE ||
                                (floor(number) == number &&
                                 (option == CHECK_INTEGER || fabs(number) <= 9007199254740991.0)));
}

JS_FUNCTION(number_check)
{
    return js_boolean(js_is_number(arguments[0]) && check(js_as_number(arguments[0]), option));
}

/* These old ones make a number of it first. */
JS_FUNCTION(global_check)
{
    return js_boolean(check(js_to_number(arguments[0]), option));
}

/* The text of a value without blanks at the start. What is not ASCII cannot be a number. */
static const char *number_text(js_value value, size_t *length)
{
    struct js_string *string = js_string_whole(js_to_string(value));
    size_t start = 0, end;
    while (start < string->length && js_is_space(js_unit(string, start)))
        start++;
    end = start;
    while (end < string->length && js_unit(string, end) < 0x80)
        end++;
    string = js_string_part(string, start, end - start);
    *length = string->length;
    return string->bytes;
}

JS_FUNCTION(parse_float)
{
    size_t length;
    const char *text = number_text(arguments[0], &length);
    bool has_sign = length > 0 && (*text == '-' || *text == '+');
    double number = NAN;
    if (length - has_sign >= 8 && memcmp(text + has_sign, "Infinity", 8) == 0)
        number = INFINITY;
    else if (js_read_number(text + has_sign, length - has_sign, &number) == 0)
        number = NAN;
    return js_number(has_sign && *text == '-' ? -number : number);
}

static int digit_value(char c)
{
    int letter = c | 32;
    return c >= '0' && c <= '9' ? c - '0' : letter >= 'a' && letter <= 'z' ? letter - 'a' + 10 : 99;
}

JS_FUNCTION(parse_int)
{
    size_t length, digits = 0;
    const char *text = number_text(arguments[0], &length);
    int base = js_to_int32(arguments[1]);
    bool is_negative = length > 0 && *text == '-';
    if (length > 0 && (*text == '-' || *text == '+')) {
        text++;
        length--;
    }
    if ((base == 0 || base == 16) && length >= 2 && text[0] == '0' && (text[1] | 32) == 'x') {
        text += 2;
        length -= 2;
        base = 16;
    }
    if (base == 0)
        base = 10;
    if (base < 2 || base > 36)
        return js_number(NAN);
    while (digits < length && digit_value(text[digits]) < base)
        digits++;
    if (digits == 0)
        return js_number(NAN);
    double number = js_read_digits(text, digits, base);
    return js_number(is_negative ? -number : number);
}

JS_FUNCTION(number_to_string)
{
    double number = self_number(self);
    int base = arguments[0] == JS_UNDEFINED ? 10 : (int)js_to_integer(arguments[0]);
    if (base == 10)
        return js_from_string(js_to_string(js_number(number)));
    if (base < 2 || base > 36)
        js_throw(JS_RANGE_ERROR, "the base has to be from 2 to 36");
    char text[MAX_DIGITS_TEXT];
    size_t length = js_write_number_in(number, base, text);
    return js_text(text, length);
}

/* `option` is the form. */
JS_FUNCTION(number_format)
{
    double number = self_number(self), digits = js_to_integer(arguments[0]);
    char text[512];
    if (!isfinite(number) || (option == NUMBER_PRECISION && arguments[0] == JS_UNDEFINED) ||
        (option == NUMBER_FIXED && fabs(number) >= 1e21))
        return js_from_string(js_to_string(js_number(number)));
    if (digits < (option == NUMBER_PRECISION) || digits > 100)
        js_throw(JS_RANGE_ERROR, "the number of digits has to be at most 100");
    if (option == NUMBER_EXPONENT && arguments[0] == JS_UNDEFINED) {
        digits = -1; /* as many as needed: try them all */
        do {
            double other;
            size_t length = js_write_number_as(number, NUMBER_EXPONENT, (int)++digits, text);
            bool has_sign = text[0] == '-';
            js_read_number(text + has_sign, length - has_sign, &other);
            if (other == fabs(number))
                break;
        } while (digits < 17);
    }
    size_t length = js_write_number_as(number, (enum js_number_form)option, (int)digits, text);
    return js_text(text, length);
}

static int get_digits(js_value options, const char *name, int other)
{
    js_value value = js_is(options, JS_OBJECT) ? js_get(options, name) : JS_UNDEFINED;
    if (value == JS_UNDEFINED)
        return other;
    double digits = js_to_integer(value);
    if (digits < 0 || digits > 100)
        js_throw(JS_RANGE_ERROR, "the number of digits has to be at most 100");
    return (int)digits;
}

/* With commas between thousands, as in English. */
JS_FUNCTION(number_to_local)
{
    double number = self_number(self);
    char text[512];
    struct js_builder builder = { 0 };
    int least = get_digits(arguments[1], "minimumFractionDigits", 0);
    int most = get_digits(arguments[1], "maximumFractionDigits", least > 3 ? least : 3);
    bool is_grouped = !js_is(arguments[1], JS_OBJECT) ||
                      js_get(arguments[1], "useGrouping") != JS_FALSE;
    if (most < least)
        most = least;
    if (!isfinite(number) || fabs(number) >= 1e21)
        return js_from_string(js_to_string(js_number(number)));
    size_t length = js_write_number_as(number, NUMBER_FIXED, most, text), point = 0;
    while (point < length && text[point] != '.')
        point++;
    while (point < length && length - point - 1 > (size_t)least && text[length - 1] == '0')
        length--;
    if (length == point + 1)
        length--;
    for (size_t i = 0; i < length; i++) {
        size_t left = point - i;
        if (is_grouped && i < point && i > 0 && left % 3 == 0 && text[i - 1] != '-')
            js_put_unit(&builder, ',');
        js_put_unit(&builder, (uint8_t)text[i]);
    }
    return js_from_string(js_builder_finish(&builder));
}

JS_FUNCTION(number_value_of)
{
    return js_number(self_number(self));
}

static void add_number(void)
{
    static const struct js_member functions[] = {
        { "isFinite", number_check, 1, CHECK_FINITE },
        { "isNaN", number_check, 1, CHECK_NAN },
        { "isInteger", number_check, 1, CHECK_INTEGER },
        { "isSafeInteger", number_check, 1, CHECK_SAFE },
    };
    static const struct js_member members[] = {
        { "toString", number_to_string, 1 },
        { "toFixed", number_format, 1, NUMBER_FIXED },
        { "toExponential", number_format, 1, NUMBER_EXPONENT },
        { "toPrecision", number_format, 1, NUMBER_PRECISION },
        { "toLocaleString", number_to_local, 2 },
        { "valueOf", number_value_of, 0 },
    };
    static const struct js_member global_functions[] = {
        { "isFinite", global_check, 1, CHECK_FINITE },
        { "isNaN", global_check, 1, CHECK_NAN },
    };
    static const struct {
        const char *name;
        double value;
    } constants[] = {
        { "MAX_SAFE_INTEGER", 9007199254740991.0 }, { "MIN_SAFE_INTEGER", -9007199254740991.0 },
        { "MAX_VALUE", 1.7976931348623157e308 }, { "MIN_VALUE", 5e-324 },
        { "EPSILON", 2.220446049250313e-16 }, { "POSITIVE_INFINITY", __builtin_inf() },
        { "NEGATIVE_INFINITY", -__builtin_inf() }, { "NaN", __builtin_nan("") },
    };
    struct js_object *constructor = js_add_class_for("Number", number_new, 1, js.number_prototype);
    JS_ADD_MEMBERS(js_from_object(constructor), functions);
    JS_ADD_MEMBERS(js_from_object(js.number_prototype), members);
    JS_ADD_MEMBERS(js_global(), global_functions);
    for (size_t i = 0; i < sizeof(constants) / sizeof(constants[0]); i++)
        js_put_word(constructor, constants[i].name, js_number(constants[i].value), 0);
    js_put_word(js.global, "NaN", js_number(NAN), 0);
    js_put_word(js.global, "Infinity", js_number(INFINITY), 0);
    js_value read = js_new_function("parseFloat", parse_float, 1, 0);
    js_put_word(constructor, "parseFloat", read, PROPERTY_HIDDEN);
    js_put_word(js.global, "parseFloat", read, PROPERTY_HIDDEN);
    read = js_new_function("parseInt", parse_int, 2, 0);
    js_put_word(constructor, "parseInt", read, PROPERTY_HIDDEN);
    js_put_word(js.global, "parseInt", read, PROPERTY_HIDDEN);
}

/* --- Math ------------------------------------------------------------------------------ */

double js_power(double base, double exponent)
{
    if (exponent == 0)
        return 1;
    if (exponent != exponent || (fabs(base) == 1 && isinf(exponent)))
        return NAN;
    if (exponent == floor(exponent) && fabs(exponent) <= 64) { /* so that 10 ** 2 is exact */
        double result = 1, factor = base;
        for (int left = (int)fabs(exponent); left; left >>= 1) {
            if (left & 1)
                result *= factor;
            factor *= factor;
        }
        if (isfinite(result) && result != 0)
            return exponent < 0 ? 1 / result : result;
    }
    return pow(base, exponent);
}

enum {
    MATH_ABS, MATH_FLOOR, MATH_CEIL, MATH_ROUND, MATH_TRUNC, MATH_SIGN, MATH_SQRT, MATH_CBRT,
    MATH_EXP, MATH_EXPM1, MATH_LOG, MATH_LOG2, MATH_LOG10, MATH_LOG1P, MATH_SIN, MATH_COS,
    MATH_TAN, MATH_ASIN, MATH_ACOS, MATH_ATAN, MATH_SINH, MATH_COSH, MATH_TANH, MATH_ASINH,
    MATH_ACOSH, MATH_ATANH, MATH_FROUND, MATH_CLZ32,
};

static double cube_root(double x)
{
    if (x == 0 || !isfinite(x))
        return x;
    double root = pow(fabs(x), 1.0 / 3);
    root -= (root * root * root - fabs(x)) / (3 * root * root); /* the last digits */
    return x < 0 ? -root : root;
}

static double area_sine(double x)
{
    double size = fabs(x);
    if (size < 1e-5)
        return x;
    double result = log(size + sqrt(size * size + 1));
    return x < 0 ? -result : result;
}

static double calculate(double x, int function)
{
    switch (function) {
    case MATH_ABS:
        return fabs(x);
    case MATH_FLOOR:
        return floor(x);
    case MATH_CEIL:
        return ceil(x);
    case MATH_ROUND: {
        double below = floor(x);
        double result = x - below >= 0.5 ? below + 1 : below;
        return result == 0 && (x < 0 || 1 / x < 0) ? -0.0 : result;
    }
    case MATH_TRUNC:
        return x < 0 ? ceil(x) : floor(x);
    case MATH_SIGN:
        return x > 0 ? 1 : x < 0 ? -1 : x;
    case MATH_SQRT:
        return sqrt(x);
    case MATH_CBRT:
        return cube_root(x);
    case MATH_EXP:
        return exp(x);
    case MATH_EXPM1:
        return fabs(x) < 1e-5 ? x + x * x / 2 : exp(x) - 1;
    case MATH_LOG:
        return x < 0 ? NAN : log(x);
    case MATH_LOG2:
        return x < 0 ? NAN : log2(x);
    case MATH_LOG10:
        return x < 0 ? NAN : log10(x);
    case MATH_LOG1P:
        return x < -1 ? NAN : fabs(x) < 1e-5 ? x - x * x / 2 : log(1 + x);
    case MATH_SIN:
        return isfinite(x) ? sin(x) : NAN;
    case MATH_COS:
        return isfinite(x) ? cos(x) : NAN;
    case MATH_TAN:
        return isfinite(x) ? tan(x) : NAN;
    case MATH_ASIN:
        return fabs(x) > 1 ? NAN : asin(x);
    case MATH_ACOS:
        return fabs(x) > 1 ? NAN : acos(x);
    case MATH_ATAN:
        return atan(x);
    case MATH_SINH:
        return fabs(x) < 1e-5 ? x : (exp(x) - exp(-x)) / 2;
    case MATH_COSH:
        return (exp(x) + exp(-x)) / 2;
    case MATH_TANH:
        return fabs(x) < 1e-5 ? x : x > 20 ? 1 : x < -20 ? -1 : 1 - 2 / (exp(2 * x) + 1);
    case MATH_ASINH:
        return isfinite(x) ? area_sine(x) : x;
    case MATH_ACOSH:
        return x < 1 ? NAN : log(x + sqrt(x * x - 1));
    case MATH_ATANH:
        return fabs(x) > 1 ? NAN : fabs(x) < 1e-5 ? x : log((1 + x) / (1 - x)) / 2;
    case MATH_FROUND:
        return (float)x;
    default: {
        uint32_t bits = (uint32_t)js_to_int32(js_number(x));
        return bits ? __builtin_clz(bits) : 32;
    }
    }
}

JS_FUNCTION(math_function)
{
    return js_number(calculate(js_to_number(arguments[0]), option));
}

JS_FUNCTION(math_atan2)
{
    double y = js_to_number(arguments[0]);
    return js_number(atan2(y, js_to_number(arguments[1])));
}

JS_FUNCTION(math_pow)
{
    double base = js_to_number(arguments[0]);
    return js_number(js_power(base, js_to_number(arguments[1])));
}

JS_FUNCTION(math_imul)
{
    int32_t a = js_to_int32(arguments[0]);
    return js_number(a * js_to_int32(arguments[1]));
}

/* With `option` the largest one. */
JS_FUNCTION(math_extreme)
{
    double result = option ? -INFINITY : INFINITY;
    for (int i = 0; i < count; i++) {
        double number = js_to_number(arguments[i]);
        if (number != number || result != result)
            result = NAN;
        else if (option ? number > result : number < result)
            result = number;
        else if (number == 0 && result == 0 && (1 / number < 0) != option)
            result = number;
    }
    return js_number(result);
}

JS_FUNCTION(math_hypot)
{
    double largest = 0, sum = 0;
    bool has_nan = false;
    for (int i = 0; i < count; i++) {
        double number = fabs(js_to_number(arguments[i]));
        has_nan |= number != number;
        if (number > largest)
            largest = number;
    }
    if (isinf(largest))
        return js_number(INFINITY);
    for (int i = 0; i < count && largest > 0; i++) {
        double number = js_to_number(arguments[i]) / largest;
        sum += number * number;
    }
    return js_number(has_nan ? NAN : largest * sqrt(sum));
}

/* A quick generator of random numbers, which starts somewhere else each time. */
static uint64_t random_state[2];

JS_FUNCTION(math_random)
{
    uint64_t a = random_state[0], b = random_state[1];
    random_state[0] = b;
    a ^= a << 23;
    random_state[1] = a ^ b ^ a >> 17 ^ b >> 26;
    return js_number((double)((random_state[1] + b) >> 11) / 9007199254740992.0);
}

void js_add_numbers(void)
{
    static const struct js_member functions[] = {
        { "abs", math_function, 1, MATH_ABS },
        { "floor", math_function, 1, MATH_FLOOR },
        { "ceil", math_function, 1, MATH_CEIL },
        { "round", math_function, 1, MATH_ROUND },
        { "trunc", math_function, 1, MATH_TRUNC },
        { "sign", math_function, 1, MATH_SIGN },
        { "sqrt", math_function, 1, MATH_SQRT },
        { "cbrt", math_function, 1, MATH_CBRT },
        { "exp", math_function, 1, MATH_EXP },
        { "expm1", math_function, 1, MATH_EXPM1 },
        { "log", math_function, 1, MATH_LOG },
        { "log2", math_function, 1, MATH_LOG2 },
        { "log10", math_function, 1, MATH_LOG10 },
        { "log1p", math_function, 1, MATH_LOG1P },
        { "sin", math_function, 1, MATH_SIN },
        { "cos", math_function, 1, MATH_COS },
        { "tan", math_function, 1, MATH_TAN },
        { "asin", math_function, 1, MATH_ASIN },
        { "acos", math_function, 1, MATH_ACOS },
        { "atan", math_function, 1, MATH_ATAN },
        { "sinh", math_function, 1, MATH_SINH },
        { "cosh", math_function, 1, MATH_COSH },
        { "tanh", math_function, 1, MATH_TANH },
        { "asinh", math_function, 1, MATH_ASINH },
        { "acosh", math_function, 1, MATH_ACOSH },
        { "atanh", math_function, 1, MATH_ATANH },
        { "fround", math_function, 1, MATH_FROUND },
        { "clz32", math_function, 1, MATH_CLZ32 },
        { "atan2", math_atan2, 2 },
        { "pow", math_pow, 2 },
        { "imul", math_imul, 2 },
        { "min", math_extreme, 2, 0 },
        { "max", math_extreme, 2, 1 },
        { "hypot", math_hypot, 2 },
        { "random", math_random, 0 },
    };
    static const struct {
        const char *name;
        double value;
    } constants[] = {
        { "PI", M_PI }, { "E", M_E }, { "LN2", 0.6931471805599453 }, { "LN10", 2.302585092994046 },
        { "LOG2E", 1.4426950408889634 }, { "LOG10E", 0.4342944819032518 },
        { "SQRT2", 1.4142135623730951 }, { "SQRT1_2", 0.7071067811865476 },
    };
    add_number();
    if (random_bytes(random_state, sizeof(random_state)) != 0)
        random_state[1] = uptime();
    random_state[0] |= 1; /* they must not both be 0 */
    js_value math = js_new_object();
    JS_ADD_MEMBERS(math, functions);
    for (size_t i = 0; i < sizeof(constants) / sizeof(constants[0]); i++)
        js_put_word(js_as_object(math), constants[i].name, js_number(constants[i].value), 0);
    js_put_word(js.global, "Math", math, PROPERTY_HIDDEN);
}
