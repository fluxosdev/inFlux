#include "crypto.h"

#include "lib/string.h"

/* What the two ciphers have in common. */

size_t cipher_key_size(enum cipher_kind kind)
{
    return kind == CIPHER_AES128_GCM ? 16 : 32;
}

void cipher_init(struct cipher *cipher, enum cipher_kind kind, const uint8_t *key)
{
    cipher->kind = kind;
    if (kind == CIPHER_AES128_GCM)
        aes_init(cipher, key);
    else
        memcpy(cipher->chacha20_key, key, sizeof(cipher->chacha20_key));
}

static void apply(const struct cipher *cipher, const uint8_t *nonce, uint8_t *data, size_t size)
{
    if (cipher->kind == CIPHER_AES128_GCM)
        aes_apply(cipher, nonce, data, size);
    else
        chacha20_apply(cipher, nonce, data, size);
}

/* The tag is made from the encrypted data. */
static void make_tag(const struct cipher *cipher, const uint8_t *nonce, const void *extra,
                     size_t extra_size, const uint8_t *data, size_t size, uint8_t *tag)
{
    if (cipher->kind == CIPHER_AES128_GCM)
        gcm_tag(cipher, nonce, extra, extra_size, data, size, tag);
    else
        poly1305_tag(cipher, nonce, extra, extra_size, data, size, tag);
}

void cipher_seal(const struct cipher *cipher, const uint8_t nonce[CIPHER_NONCE_SIZE],
                 const void *extra, size_t extra_size, uint8_t *data, size_t size,
                 uint8_t tag[CIPHER_TAG_SIZE])
{
    apply(cipher, nonce, data, size);
    make_tag(cipher, nonce, extra, extra_size, data, size, tag);
}

bool cipher_open(const struct cipher *cipher, const uint8_t nonce[CIPHER_NONCE_SIZE],
                 const void *extra, size_t extra_size, uint8_t *data, size_t size,
                 const uint8_t tag[CIPHER_TAG_SIZE])
{
    uint8_t expected[CIPHER_TAG_SIZE];
    make_tag(cipher, nonce, extra, extra_size, data, size, expected);
    if (!is_equal(tag, expected, sizeof(expected)))
        return false;
    apply(cipher, nonce, data, size);
    return true;
}
