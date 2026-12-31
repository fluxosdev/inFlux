#include "certificate.h"

#include <influx.h>
#include <network.h>

/* --- Reading --------------------------------------------------------------- */

static bool is_object(const struct span *span, const char *id, size_t size)
{
    return span->size == size && memcmp(span->data, id, size) == 0;
}

#define IS_OBJECT(span, id) is_object(span, id, sizeof(id) - 1)

/* What things are called in certificates. */
#define ID_RSA           "\x2A\x86\x48\x86\xF7\x0D\x01\x01\x01"
#define ID_RSA_SHA256    "\x2A\x86\x48\x86\xF7\x0D\x01\x01\x0B"
#define ID_RSA_SHA384    "\x2A\x86\x48\x86\xF7\x0D\x01\x01\x0C"
#define ID_RSA_SHA512    "\x2A\x86\x48\x86\xF7\x0D\x01\x01\x0D"
#define ID_EC            "\x2A\x86\x48\xCE\x3D\x02\x01"
#define ID_P256          "\x2A\x86\x48\xCE\x3D\x03\x01\x07"
#define ID_P384          "\x2B\x81\x04\x00\x22"
#define ID_ECDSA_SHA256  "\x2A\x86\x48\xCE\x3D\x04\x03\x02"
#define ID_ECDSA_SHA384  "\x2A\x86\x48\xCE\x3D\x04\x03\x03"
#define ID_ECDSA_SHA512  "\x2A\x86\x48\xCE\x3D\x04\x03\x04"
#define ID_KEY_USAGE     "\x55\x1D\x0F"
#define ID_NAMES         "\x55\x1D\x11"
#define ID_CONSTRAINTS   "\x55\x1D\x13"
#define ID_NAME_LIMITS   "\x55\x1D\x1E"
#define ID_POLICIES      "\x55\x1D\x20"
#define ID_PURPOSES      "\x55\x1D\x25"
#define ID_ANY_PURPOSE   "\x55\x1D\x25\x00"
#define ID_SERVERS       "\x2B\x06\x01\x05\x05\x07\x03\x01"

/* Bits of the first byte of the key usage. */
#define USAGE_SIGN              0x80
#define USAGE_SIGN_CERTIFICATES 0x04

/* The seconds since the start of the year 0, as if there always had been the same calendar. */
static uint64_t time_in_seconds(const struct date_time *time)
{
    /* Years start in March here, so that the day that is not always there is the last one. */
    uint64_t year = time->month > 2 ? time->year : time->year - 1;
    uint64_t month = time->month > 2 ? time->month - 3 : time->month + 9;
    uint64_t days = 365 * year + year / 4 - year / 100 + year / 400 + (153 * month + 2) / 5 +
                    time->day - 1;
    return ((days * 24 + time->hour) * 60 + time->minute) * 60 + time->second;
}

/* Read a number of two digits. Anything else gives something that is not possible. */
static unsigned two_digits(const uint8_t *text)
{
    unsigned high = (unsigned)text[0] - '0', low = (unsigned)text[1] - '0';
    return high < 10 && low < 10 ? high * 10 + low : 100;
}

static bool take_time(struct span *input, uint64_t *seconds)
{
    struct span text;
    struct date_time time;
    if (der_take(input, DER_UTC_TIME, &text)) {
        if (text.size != 13)
            return false;
        time.year = two_digits(text.data);
        time.year += time.year >= 50 ? 1900 : 2000;
        text.data += 2;
    } else {
        if (!der_take(input, DER_LONG_TIME, &text) || text.size != 15)
            return false;
        time.year = two_digits(text.data) * 100 + two_digits(text.data + 2);
        text.data += 4;
    }
    time.month = two_digits(text.data);
    time.day = two_digits(text.data + 2);
    time.hour = two_digits(text.data + 4);
    time.minute = two_digits(text.data + 6);
    time.second = two_digits(text.data + 8);
    *seconds = time_in_seconds(&time);
    return time.month >= 1 && time.month <= 12 && time.day >= 1 && time.day <= 31 &&
           time.hour < 24 && time.minute < 60 && time.second < 60 && text.data[10] == 'Z';
}

static enum signature_scheme read_scheme(struct span algorithm)
{
    struct span id;
    if (!der_take(&algorithm, DER_OBJECT_ID, &id))
        return SIGNATURE_NONE;
    return IS_OBJECT(&id, ID_RSA_SHA256)   ? SIGNATURE_RSA_SHA256
         : IS_OBJECT(&id, ID_RSA_SHA384)   ? SIGNATURE_RSA_SHA384
         : IS_OBJECT(&id, ID_RSA_SHA512)   ? SIGNATURE_RSA_SHA512
         : IS_OBJECT(&id, ID_ECDSA_SHA256) ? SIGNATURE_ECDSA_SHA256
         : IS_OBJECT(&id, ID_ECDSA_SHA384) ? SIGNATURE_ECDSA_SHA384
         : IS_OBJECT(&id, ID_ECDSA_SHA512) ? SIGNATURE_ECDSA_SHA512
                                           : SIGNATURE_NONE;
}

/* Returns false if it is damaged or of another kind. */
static bool read_key(struct public_key *key, struct span info)
{
    struct span algorithm, id, curve, bits, numbers;
    if (!der_take(&info, DER_SEQUENCE, &algorithm) || !der_take_bits(&info, &bits) ||
        !der_take(&algorithm, DER_OBJECT_ID, &id))
        return false;
    if (IS_OBJECT(&id, ID_RSA)) {
        key->kind = KEY_RSA;
        return der_take(&bits, DER_SEQUENCE, &numbers) &&
               der_take_integer(&numbers, &key->modulus) &&
               der_take_integer(&numbers, &key->exponent);
    }
    if (!IS_OBJECT(&id, ID_EC) || !der_take(&algorithm, DER_OBJECT_ID, &curve))
        return false;
    if (!IS_OBJECT(&curve, ID_P256) && !IS_OBJECT(&curve, ID_P384))
        return false;
    key->kind = IS_OBJECT(&curve, ID_P256) ? KEY_P256 : KEY_P384;
    if (bits.size == 0 || bits.data[0] != 4) /* followed by both coordinates */
        return false;
    key->point = (struct span){ bits.data + 1, bits.size - 1 };
    return key->point.size == (key->kind == KEY_P256 ? 64 : 96);
}

static bool read_constraints(struct certificate *certificate, struct span value)
{
    struct span content, field;
    if (!der_take(&value, DER_SEQUENCE, &content))
        return false;
    if (der_is_next(&content, DER_BOOLEAN)) {
        if (!der_take(&content, DER_BOOLEAN, &field) || field.size != 1)
            return false;
        certificate->is_authority = field.data[0] != 0;
    }
    if (der_is_next(&content, DER_INTEGER)) {
        if (!der_take_integer(&content, &field))
            return false;
        certificate->max_below = field.size == 1 ? field.data[0] : 255;
    }
    return true;
}

static bool read_purposes(struct certificate *certificate, struct span value)
{
    struct span content, id;
    if (!der_take(&value, DER_SEQUENCE, &content))
        return false;
    certificate->is_for_servers = false;
    while (content.size > 0) {
        if (!der_take(&content, DER_OBJECT_ID, &id))
            return false;
        if (IS_OBJECT(&id, ID_SERVERS) || IS_OBJECT(&id, ID_ANY_PURPOSE))
            certificate->is_for_servers = true;
    }
    return true;
}

static bool read_extensions(struct certificate *certificate, struct span input)
{
    struct span list, extension, id, field, value;
    int usage = 0xFF; /* everything, if it does not say what */
    if (!der_take(&input, DER_SEQUENCE, &list))
        return false;
    while (list.size > 0) {
        bool is_critical = false;
        if (!der_take(&list, DER_SEQUENCE, &extension) ||
            !der_take(&extension, DER_OBJECT_ID, &id))
            return false;
        if (der_is_next(&extension, DER_BOOLEAN)) {
            if (!der_take(&extension, DER_BOOLEAN, &field) || field.size != 1)
                return false;
            is_critical = field.data[0] != 0;
        }
        if (!der_take(&extension, DER_OCTET_STRING, &value))
            return false;

        if (IS_OBJECT(&id, ID_CONSTRAINTS)) {
            if (!read_constraints(certificate, value))
                return false;
        } else if (IS_OBJECT(&id, ID_KEY_USAGE)) {
            if (!der_take(&value, DER_BIT_STRING, &field) || field.size < 1)
                return false;
            usage = field.size > 1 ? field.data[1] : 0;
        } else if (IS_OBJECT(&id, ID_NAMES)) {
            if (!der_take(&value, DER_SEQUENCE, &certificate->names))
                return false;
        } else if (IS_OBJECT(&id, ID_PURPOSES)) {
            if (!read_purposes(certificate, value))
                return false;
        } else if (IS_OBJECT(&id, ID_NAME_LIMITS) ||
                   (is_critical && !IS_OBJECT(&id, ID_POLICIES))) {
            certificate->has_restrictions = true;
        }
    }
    certificate->is_authority &= (usage & USAGE_SIGN_CERTIFICATES) != 0;
    certificate->is_for_signing = usage & USAGE_SIGN;
    return true;
}

bool certificate_read(struct certificate *certificate, struct span data)
{
    struct span outer, content, field, algorithm, inner_algorithm, validity, key;
    memset(certificate, 0, sizeof(*certificate));
    certificate->max_below = -1;
    certificate->is_for_servers = certificate->is_for_signing = true;
    if (!der_take_whole(&data, DER_SEQUENCE, &outer, &certificate->whole) || data.size > 0 ||
        !der_take_whole(&outer, DER_SEQUENCE, &content, &certificate->signed_part) ||
        !der_take(&outer, DER_SEQUENCE, &algorithm) ||
        !der_take_bits(&outer, &certificate->signature) || outer.size > 0)
        return false;

    if (der_is_next(&content, DER_FIELD) && !der_take(&content, DER_FIELD, &field)) /* version */
        return false;
    if (!der_take(&content, DER_INTEGER, &field) || /* serial number */
        !der_take(&content, DER_SEQUENCE, &inner_algorithm) ||
        !der_take(&content, DER_SEQUENCE, &certificate->issuer) ||
        !der_take(&content, DER_SEQUENCE, &validity) ||
        !take_time(&validity, &certificate->not_before) ||
        !take_time(&validity, &certificate->not_after) ||
        !der_take(&content, DER_SEQUENCE, &certificate->subject) ||
        !der_take(&content, DER_SEQUENCE, &key))
        return false;
    /* This is there twice, but only one of them is signed. */
    if (algorithm.size != inner_algorithm.size ||
        memcmp(algorithm.data, inner_algorithm.data, algorithm.size) != 0)
        return false;
    certificate->scheme = read_scheme(algorithm);
    certificate->has_key = read_key(&certificate->key, key);

    for (unsigned tag = DER_FIELD + 1; tag <= DER_FIELD + 3; tag++) {
        /* The first two are other ways to name who it is from and for, and are not DER_FIELDs with
         * something inside, but just bytes. */
        unsigned actual = tag < DER_FIELD + 3 ? tag - 0x20 : tag;
        if (!der_is_next(&content, actual))
            continue;
        if (!der_take(&content, actual, &field) ||
            (tag == DER_FIELD + 3 && !read_extensions(certificate, field)))
            return false;
    }
    return content.size == 0;
}

/* --- Names ----------------------------------------------------------------- */

#define NAME_HOST    0x82
#define NAME_ADDRESS 0x87

static char to_lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 'a' - 'A') : c;
}

/* A name can start with "*.", which stands for exactly one part. */
static bool is_match(struct span pattern, const char *name)
{
    if (pattern.size > 2 && pattern.data[0] == '*' && pattern.data[1] == '.') {
        const char *rest = name;
        while (*rest && *rest != '.')
            rest++;
        if (rest == name)
            return false;
        name = rest;
        pattern.data++;
        pattern.size--;
    }
    if (strlen(name) != pattern.size)
        return false;
    for (size_t i = 0; i < pattern.size; i++) {
        if (to_lower((char)pattern.data[i]) != to_lower(name[i]))
            return false;
    }
    return true;
}

bool certificate_has_name(const struct certificate *certificate, const char *name)
{
    uint32_t address;
    bool is_address = parse_address(name, &address);
    struct span names = certificate->names, value;
    while (names.size > 0) {
        unsigned tag = names.data[0];
        if (!der_take(&names, tag, &value))
            return false;
        if (!is_address && tag == NAME_HOST && is_match(value, name))
            return true;
        if (is_address && tag == NAME_ADDRESS && value.size == 4 &&
            address == ((uint32_t)value.data[0] << 24 | (uint32_t)value.data[1] << 16 |
                        (uint32_t)value.data[2] << 8 | value.data[3]))
            return true;
    }
    return false;
}

/* --- The list of trusted ones ---------------------------------------------- */

#define START_LINE "-----BEGIN CERTIFICATE-----"

static int digit_value(char c)
{
    return c >= 'A' && c <= 'Z' ? c - 'A'
         : c >= 'a' && c <= 'z' ? c - 'a' + 26
         : c >= '0' && c <= '9' ? c - '0' + 52
         : c == '+' ? 62 : c == '/' ? 63 : -1;
}

/* Decode the text (Base64) up to the next line that starts with a dash, or the end, in place, as
 * the result is shorter. Returns the end of the text. */
static const char *decode(const char *text, struct span *result)
{
    uint8_t *start = (uint8_t *)text, *output = start;
    uint32_t bits = 0;
    int count = 0;
    for (; *text && *text != '-'; text++) {
        int value = digit_value(*text);
        if (value < 0) /* the end of a line, or what fills up the last one */
            continue;
        bits = bits << 6 | (uint32_t)value;
        count += 6;
        if (count >= 8) {
            count -= 8;
            *output++ = (uint8_t)(bits >> count);
        }
    }
    *result = (struct span){ start, (size_t)(output - start) };
    return text;
}

static const char *find_start(const char *text)
{
    for (; *text; text++) {
        if (*text == '-' && strncmp(text, START_LINE, strlen(START_LINE)) == 0)
            return text + strlen(START_LINE);
    }
    return NULL;
}

static uint8_t *read_file(const char *path)
{
    struct file_status status;
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return NULL;
    uint8_t *data = stat(path, &status) == 0 ? malloc(status.size + 1) : NULL;
    size_t size = 0;
    int64_t count = 0;
    while (data && size < status.size &&
           (count = read(fd, data + size, status.size - size)) > 0)
        size += (size_t)count;
    close(fd);
    if (data)
        data[size] = '\0';
    if (count < 0) {
        free(data);
        return NULL;
    }
    return data;
}

void trusted_free(struct trusted *trusted)
{
    free(trusted->file);
    free(trusted->list);
}

bool trusted_read(struct trusted *trusted)
{
    *trusted = (struct trusted){ .file = read_file(TRUSTED_CERTIFICATES) };
    if (!trusted->file)
        return false;
    int room = 0;
    for (const char *text = (const char *)trusted->file; (text = find_start(text));)
        room++;
    trusted->list = malloc((size_t)room * sizeof(*trusted->list) + 1);
    if (!trusted->list) {
        trusted_free(trusted);
        return false;
    }
    for (const char *text = (const char *)trusted->file; (text = find_start(text));) {
        struct span data;
        text = decode(text, &data);
        trusted->count += certificate_read(&trusted->list[trusted->count], data);
    }
    return true;
}

/* --- Checking -------------------------------------------------------------- */

/* The clock shows the local time, but nobody knows which time zone that is. */
#define CLOCK_TOLERANCE (14 * 60 * 60)

/* So that nobody can keep us busy with certificates that fit in many ways. */
#define MAX_SIGNATURES 32

struct check {
    const struct certificate *certificates;
    int count;
    struct trusted trusted;
    uint64_t now;
    int signatures;
    uint32_t used; /* a bit for each certificate that is in the chain already */
};

static bool is_same(struct span a, struct span b)
{
    return a.size == b.size && memcmp(a.data, b.data, a.size) == 0;
}

static bool is_valid_now(const struct check *check, const struct certificate *certificate)
{
    return certificate->not_before <= check->now + CLOCK_TOLERANCE &&
           certificate->not_after + CLOCK_TOLERANCE >= check->now;
}

/* Whether `issuer`, below which there are already some that are not the last one, may sign this
 * certificate and has done so. */
static bool has_signed(struct check *check, const struct certificate *issuer,
                       const struct certificate *certificate, int below)
{
    return is_same(issuer->subject, certificate->issuer) && issuer->has_key &&
           issuer->is_authority && issuer->is_for_servers && !issuer->has_restrictions &&
           (issuer->max_below < 0 || below <= issuer->max_below) &&
           is_valid_now(check, issuer) && check->signatures++ < MAX_SIGNATURES &&
           signature_is_valid(&issuer->key, certificate->scheme, certificate->signed_part.data,
                              certificate->signed_part.size, certificate->signature);
}

/* Look for a way from a certificate to one that is trusted. */
static bool find_chain(struct check *check, const struct certificate *certificate, int below)
{
    for (int i = 0; i < check->trusted.count; i++) {
        if (has_signed(check, &check->trusted.list[i], certificate, below))
            return true;
    }
    for (int i = 1; i < check->count; i++) {
        const struct certificate *issuer = &check->certificates[i];
        if (check->used & 1u << i || !has_signed(check, issuer, certificate, below))
            continue;
        check->used |= 1u << i;
        if (find_chain(check, issuer, below + 1))
            return true;
        check->used &= ~(1u << i);
    }
    return false;
}

/* Somebody can also have put just this one on the list. */
static bool is_trusted_itself(const struct check *check, const struct certificate *certificate)
{
    for (int i = 0; i < check->trusted.count; i++) {
        if (is_same(check->trusted.list[i].whole, certificate->whole))
            return true;
    }
    return false;
}

const char *certificates_check(const struct certificate certificates[], int count,
                               const char *name)
{
    struct check check = { .certificates = certificates, .count = count };
    struct date_time now;
    int error = current_time(&now);
    if (error)
        return error_text(error);
    check.now = time_in_seconds(&now);
    if (!certificate_has_name(&certificates[0], name))
        return "its certificate is for another name";
    if (check.now + CLOCK_TOLERANCE < certificates[0].not_before)
        return "its certificate is not valid yet, unless the clock of this computer is wrong";
    if (!is_valid_now(&check, &certificates[0]))
        return "its certificate has expired, unless the clock of this computer is wrong";
    if (!certificates[0].is_for_servers || !certificates[0].is_for_signing ||
        certificates[0].has_restrictions)
        return "its certificate is for something else";
    if (!trusted_read(&check.trusted))
        return "the list of trusted certificates, " TRUSTED_CERTIFICATES ", cannot be read";
    bool is_trusted = is_trusted_itself(&check, &certificates[0]) ||
                      find_chain(&check, &certificates[0], 0);
    trusted_free(&check.trusted);
    return is_trusted ? NULL : "its certificate is not from anybody that is trusted";
}
