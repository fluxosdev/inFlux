#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * The cryptography for encrypted connections. What works with secret keys takes the same time and
 * uses the same addresses whatever the keys are, so that other programs cannot find them out by
 * measuring that. Numbers are in big-endian order, as they are sent, unless noted otherwise.
 */

/* --- hash.c: SHA-2 (FIPS 180-4), HMAC (RFC 2104) and HKDF (RFC 5869) ------- */

enum hash_kind {
    HASH_SHA256,
    HASH_SHA384,
    HASH_SHA512,
};

#define HASH_MAX_SIZE  64
#define HASH_MAX_BLOCK 128
#define SHA256_SIZE    32

struct hash {
    enum hash_kind kind;
    uint64_t length; /* of everything so far */
    uint64_t state[8]; /* SHA-256 only uses the lower halves */
    uint8_t block[HASH_MAX_BLOCK];
};

size_t hash_size(enum hash_kind kind);

void hash_start(struct hash *hash, enum hash_kind kind);
void hash_add(struct hash *hash, const void *data, size_t size);
/* Get the result. To go on afterwards, do this with a copy. */
void hash_finish(struct hash *hash, uint8_t *result);

/* All of that at once. */
void hash_data(enum hash_kind kind, const void *data, size_t size, uint8_t *result);

/* These use SHA-256. The size of the result of the last one is at most 255 times SHA256_SIZE. */
void hmac(const uint8_t *key, size_t key_size, const void *data, size_t size,
          uint8_t result[SHA256_SIZE]);
void hkdf_extract(const uint8_t *salt, size_t salt_size, const uint8_t *secret, size_t secret_size,
                  uint8_t result[SHA256_SIZE]);
void hkdf_expand(const uint8_t key[SHA256_SIZE], const uint8_t *info, size_t info_size,
                 uint8_t *result, size_t size);

/* Compare secrets, without revealing how much of them is the same. */
bool is_equal(const uint8_t *a, const uint8_t *b, size_t size);

/* --- cipher.c, chacha20poly1305.c (RFC 8439) and aes_gcm.c (SP 800-38D) ---- */

/* Ciphers that also notice if something has been changed. */
enum cipher_kind {
    CIPHER_CHACHA20_POLY1305,
    CIPHER_AES128_GCM,
};

#define CIPHER_MAX_KEY    32
#define CIPHER_NONCE_SIZE 12
#define CIPHER_TAG_SIZE   16

#define AES_ROUNDS 10

struct cipher {
    enum cipher_kind kind;
    union {
        uint32_t chacha20_key[8];
        struct {
            uint64_t keys[AES_ROUNDS + 1][8]; /* see aes_gcm.c */
            uint64_t hash_key[2];
        } aes;
    };
};

size_t cipher_key_size(enum cipher_kind kind);
void cipher_init(struct cipher *cipher, enum cipher_kind kind, const uint8_t *key);

/* Encrypt data in place. The tag protects that, and `extra`, which is not encrypted. The nonce must
 * never be the same again with the same key. */
void cipher_seal(const struct cipher *cipher, const uint8_t nonce[CIPHER_NONCE_SIZE],
                 const void *extra, size_t extra_size, uint8_t *data, size_t size,
                 uint8_t tag[CIPHER_TAG_SIZE]);

/* Decrypt it again. Returns false if anything is different. Then the data must not be used. */
bool cipher_open(const struct cipher *cipher, const uint8_t nonce[CIPHER_NONCE_SIZE],
                 const void *extra, size_t extra_size, uint8_t *data, size_t size,
                 const uint8_t tag[CIPHER_TAG_SIZE]);

/* For cipher.c. The first two both encrypt and decrypt. */
void chacha20_apply(const struct cipher *cipher, const uint8_t *nonce, uint8_t *data, size_t size);
void aes_init(struct cipher *cipher, const uint8_t *key);
void aes_apply(const struct cipher *cipher, const uint8_t *nonce, uint8_t *data, size_t size);
void poly1305_tag(const struct cipher *cipher, const uint8_t *nonce, const void *extra,
                  size_t extra_size, const uint8_t *data, size_t size, uint8_t *tag);
void gcm_tag(const struct cipher *cipher, const uint8_t *nonce, const void *extra,
             size_t extra_size, const uint8_t *data, size_t size, uint8_t *tag);

/* --- x25519.c (RFC 7748) --------------------------------------------------- */

#define X25519_SIZE 32

/* Two sides that send each other their public keys can both calculate the same secret, but nobody
 * else can. A private key is just random bytes. These numbers are in little-endian order. */
void x25519_public_key(const uint8_t private_key[X25519_SIZE], uint8_t public_key[X25519_SIZE]);

/* Returns false if the public key of the other side is one that would give a known secret. */
bool x25519(const uint8_t private_key[X25519_SIZE], const uint8_t other_key[X25519_SIZE],
            uint8_t secret[X25519_SIZE]);

/* --- modular.c ------------------------------------------------------------- */

/* Calculating with large numbers modulo another one, for signatures. This is only for public
 * numbers, as the time depends on them. They are arrays of 64-bit parts, the lowest one first. */
#define MAX_BITS  4096
#define MAX_PARTS (MAX_BITS / 64)

struct modulus {
    int parts;
    uint64_t number[MAX_PARTS];
    uint64_t square[MAX_PARTS]; /* what turns a number into the form for multiplying */
    uint64_t inverse;           /* of the lowest part, negated, modulo 2^64 */
};

/* Read a number into `parts` parts, or write it. The first one returns false if it is too large. */
bool number_read(uint64_t *number, int parts, const uint8_t *data, size_t size);
void number_write(const uint64_t *number, uint8_t *data, size_t size);

int number_compare(const uint64_t *a, const uint64_t *b, int parts);
bool number_is_zero(const uint64_t *number, int parts);
int number_bits(const uint64_t *number, int parts);
bool number_bit(const uint64_t *number, int bit);

/* Returns false if the modulus is not odd, too small or too large. */
bool modulus_init(struct modulus *modulus, const uint8_t *data, size_t size);

/* All numbers have to be less than the modulus. The result can be in the same place as an operand.
 * Numbers have to be brought into a special form before multiplying, and back afterwards. */
void modular_add(const struct modulus *modulus, uint64_t *result, const uint64_t *a,
                 const uint64_t *b);
void modular_subtract(const struct modulus *modulus, uint64_t *result, const uint64_t *a,
                      const uint64_t *b);
void modular_multiply(const struct modulus *modulus, uint64_t *result, const uint64_t *a,
                      const uint64_t *b);
void modular_enter(const struct modulus *modulus, uint64_t *result, const uint64_t *number);
void modular_leave(const struct modulus *modulus, uint64_t *result, const uint64_t *number);

/* Calculate a power, with the result and the base in the special form. The exponent is not 0. */
void modular_power(const struct modulus *modulus, uint64_t *result, const uint64_t *base,
                   const uint64_t *exponent, int exponent_parts);

/* --- signature.c: RSA (RFC 8017) and ECDSA (FIPS 186-5) -------------------- */

/* A part of something larger. */
struct span {
    const uint8_t *data;
    size_t size;
};

enum key_kind {
    KEY_RSA,
    KEY_P256,
    KEY_P384,
};

struct public_key {
    enum key_kind kind;
    struct span modulus, exponent; /* for KEY_RSA */
    struct span point;             /* for the others: x and then y */
};

/* The ways to sign something, by their numbers in TLS. */
enum signature_scheme {
    SIGNATURE_NONE = 0,
    SIGNATURE_RSA_SHA256 = 0x0401,
    SIGNATURE_RSA_SHA384 = 0x0501,
    SIGNATURE_RSA_SHA512 = 0x0601,
    SIGNATURE_ECDSA_SHA256 = 0x0403,
    SIGNATURE_ECDSA_SHA384 = 0x0503,
    SIGNATURE_ECDSA_SHA512 = 0x0603,
    SIGNATURE_RSA_PSS_SHA256 = 0x0804,
    SIGNATURE_RSA_PSS_SHA384 = 0x0805,
    SIGNATURE_RSA_PSS_SHA512 = 0x0806,
};

/* Whether the owner of the key has signed this. */
bool signature_is_valid(const struct public_key *key, enum signature_scheme scheme,
                        const void *data, size_t size, struct span signature);

/* --- der.c ----------------------------------------------------------------- */

/* The format of certificates and signatures (X.690): each element has a tag that tells what it is,
 * a size and the content, which can consist of other elements. */
enum der_tag {
    DER_BOOLEAN = 0x01,
    DER_INTEGER = 0x02,
    DER_BIT_STRING = 0x03,
    DER_OCTET_STRING = 0x04,
    DER_OBJECT_ID = 0x06,
    DER_UTC_TIME = 0x17,
    DER_LONG_TIME = 0x18,
    DER_SEQUENCE = 0x30,
    DER_FIELD = 0xA0, /* this and the following numbers are for optional parts */
};

/* Whether the next element has this tag. */
bool der_is_next(const struct span *input, unsigned tag);

/* Move on to what follows an element, whose content is stored in `content`, and all of it in
 * `whole`, unless that is NULL. Return false if it is another one or damaged. */
bool der_take(struct span *input, unsigned tag, struct span *content);
bool der_take_whole(struct span *input, unsigned tag, struct span *content, struct span *whole);

/* The same for an integer that is not negative, without zeros at the start, and for a bit string
 * that consists of whole bytes. */
bool der_take_integer(struct span *input, struct span *number);
bool der_take_bits(struct span *input, struct span *bits);
