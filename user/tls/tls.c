#include <network.h>
#include <tls.h>

#include "certificate.h"
#include "crypto.h"

/*
 * The connection starts with the handshake. Both sides send a new public key, from which they get a
 * common secret (X25519), and all keys come from that and from a hash of all messages so far. From
 * there on, everything is encrypted. The server shows its certificate, and signs that hash to prove
 * that the certificate is its own.
 *
 * Everything is sent in records. The messages of the handshake can be split between several,
 * and one record can have several messages.
 */

#define VERSION_1_2 0x0303 /* what old programs on the way expect to see */
#define VERSION_1_3 0x0304

#define RECORD_HEADER 5
#define RECORD_MAX    16384 /* data in one record */
#define RECORD_EXTRA  256   /* how much larger encryption can make it */

enum record_type {
    RECORD_CHANGE_CIPHER = 20, /* has no meaning any more, but is still sent */
    RECORD_ALERT = 21,
    RECORD_HANDSHAKE = 22,
    RECORD_DATA = 23,
};

#define MESSAGE_HEADER 4
#define MESSAGE_MAX    0x20000 /* even large chains of certificates are smaller */

enum message_type {
    MESSAGE_CLIENT_HELLO = 1,
    MESSAGE_SERVER_HELLO = 2,
    MESSAGE_NEW_TICKET = 4,
    MESSAGE_EXTENSIONS = 8,
    MESSAGE_CERTIFICATE = 11,
    MESSAGE_CERTIFICATE_REQUEST = 13,
    MESSAGE_CERTIFICATE_VERIFY = 15,
    MESSAGE_FINISHED = 20,
    MESSAGE_KEY_UPDATE = 24,
};

enum extension_type {
    EXTENSION_SERVER_NAME = 0,
    EXTENSION_GROUPS = 10,
    EXTENSION_SIGNATURES = 13,
    EXTENSION_VERSIONS = 43,
    EXTENSION_KEY_SHARE = 51,
};

enum alert {
    ALERT_CLOSE = 0,
    ALERT_UNEXPECTED_MESSAGE = 10,
    ALERT_BAD_RECORD = 20,
    ALERT_RECORD_OVERFLOW = 22,
    ALERT_HANDSHAKE_FAILURE = 40,
    ALERT_BAD_CERTIFICATE = 42,
    ALERT_ILLEGAL_PARAMETER = 47,
    ALERT_DECODE_ERROR = 50,
    ALERT_DECRYPT_ERROR = 51,
    ALERT_PROTOCOL_VERSION = 70,
    ALERT_INTERNAL_ERROR = 80,
    ALERT_UNKNOWN_NAME = 112,
    ALERT_CERTIFICATE_REQUIRED = 116,
};

#define GROUP_X25519 0x001D

#define SUITE_AES128_GCM        0x1301
#define SUITE_CHACHA20_POLY1305 0x1303

#define SESSION_ID_SIZE 32
#define RANDOM_SIZE     32

/* What encrypts one direction. */
struct direction {
    bool is_encrypted;
    struct cipher cipher;
    uint8_t secret[SHA256_SIZE]; /* the keys come from this */
    uint8_t nonce[CIPHER_NONCE_SIZE];
    uint64_t number; /* of the next record */
};

struct tls {
    int fd;
    const char *problem;
    char problem_text[96];
    bool is_ready; /* the handshake is over */
    bool has_ended; /* the server has said that nothing more comes */

    enum cipher_kind cipher;
    struct direction receiving, sending;
    struct hash transcript; /* all messages of the handshake */
    uint8_t secret[SHA256_SIZE]; /* the one of the current stage, from which the next one comes */
    uint8_t private_key[X25519_SIZE];
    uint8_t session_id[SESSION_ID_SIZE];

    /* The last record, and where the data in it is that has not been read yet. */
    uint8_t record[RECORD_HEADER + RECORD_MAX + RECORD_EXTRA];
    size_t data_start, data_end;

    /* Messages of the handshake, of which the last one can be incomplete. */
    uint8_t *messages;
    size_t messages_start, messages_end, messages_room;

    uint8_t output[RECORD_HEADER + RECORD_MAX + 1 + CIPHER_TAG_SIZE];

    struct certificate certificates[MAX_CERTIFICATES];
    int certificate_count;
};

/* --- Numbers --------------------------------------------------------------- */

static uint32_t get(const uint8_t *data, size_t size)
{
    uint32_t value = 0;
    for (size_t i = 0; i < size; i++)
        value = value << 8 | data[i];
    return value;
}

static void put(uint8_t *data, uint32_t value, size_t size)
{
    for (size_t i = 0; i < size; i++)
        data[i] = (uint8_t)(value >> 8 * (size - 1 - i));
}

/* Take a number, or some bytes, or a list that has its size before it, from the start of what is
 * left of a message. Return false if there is not enough. */
static bool take_bytes(struct span *input, size_t size, struct span *bytes)
{
    if (input->size < size)
        return false;
    *bytes = (struct span){ input->data, size };
    input->data += size;
    input->size -= size;
    return true;
}

static bool take_number(struct span *input, size_t size, uint32_t *number)
{
    struct span bytes;
    if (!take_bytes(input, size, &bytes))
        return false;
    *number = get(bytes.data, size);
    return true;
}

static bool take_list(struct span *input, size_t size_size, struct span *list)
{
    uint32_t size;
    return take_number(input, size_size, &size) && take_bytes(input, size, list);
}

/* --- Records --------------------------------------------------------------- */

static bool send_record(struct tls *tls, enum record_type type, const void *data, size_t size);

/* Give up. The server is told why, unless it knows already. Always returns false. */
static bool fail(struct tls *tls, enum alert alert, const char *problem)
{
    if (!tls->problem) {
        send_record(tls, RECORD_ALERT, (uint8_t[]){ 2, (uint8_t)alert }, 2);
        tls->problem = problem;
    }
    return false;
}

static bool fail_silently(struct tls *tls, const char *problem)
{
    if (!tls->problem)
        tls->problem = problem;
    return false;
}

/* The server has said that it gives up. */
static bool report_alert(struct tls *tls, uint8_t alert)
{
    if (alert == ALERT_HANDSHAKE_FAILURE || alert == ALERT_PROTOCOL_VERSION)
        return fail_silently(tls, "the server has no encryption in common with inFlux (TLS 1.3)");
    if (alert == ALERT_UNKNOWN_NAME)
        return fail_silently(tls, "the server does not know this name");
    if (alert == ALERT_CERTIFICATE_REQUIRED)
        return fail_silently(tls, "the server only talks to those who have a certificate");
    snprintf(tls->problem_text, sizeof(tls->problem_text),
             "the server has ended the encrypted connection (alert %u)", alert);
    return fail_silently(tls, tls->problem_text);
}

/* The nonce of each record is another one, as its number is added to it. */
static void make_nonce(const struct direction *direction, uint8_t nonce[CIPHER_NONCE_SIZE])
{
    memcpy(nonce, direction->nonce, CIPHER_NONCE_SIZE);
    for (int i = 0; i < 8; i++)
        nonce[CIPHER_NONCE_SIZE - 1 - i] ^= (uint8_t)(direction->number >> 8 * i);
}

/* The size must not be more than RECORD_MAX. */
static bool send_record(struct tls *tls, enum record_type type, const void *data, size_t size)
{
    struct direction *direction = &tls->sending;
    uint8_t *output = tls->output, *body = output + RECORD_HEADER;
    bool is_encrypted = direction->is_encrypted && type != RECORD_CHANGE_CIPHER;
    memcpy(body, data, size);
    if (is_encrypted) /* the real type comes last */
        body[size++] = (uint8_t)type;
    output[0] = is_encrypted ? RECORD_DATA : (uint8_t)type;
    put(output + 1, VERSION_1_2, 2);
    put(output + 3, (uint32_t)(is_encrypted ? size + CIPHER_TAG_SIZE : size), 2);
    if (is_encrypted) {
        uint8_t nonce[CIPHER_NONCE_SIZE];
        make_nonce(direction, nonce);
        cipher_seal(&direction->cipher, nonce, output, RECORD_HEADER, body, size, body + size);
        size += CIPHER_TAG_SIZE;
        direction->number++;
    }
    int error = write_all(tls->fd, output, RECORD_HEADER + size);
    return error ? fail_silently(tls, error_text(error)) : true;
}

static bool receive_bytes(struct tls *tls, uint8_t *buffer, size_t size)
{
    while (size > 0) {
        int64_t count = read(tls->fd, buffer, size);
        if (count < 0)
            return fail_silently(tls, error_text((int)count));
        if (count == 0)
            return fail_silently(tls, "the connection has ended too early");
        buffer += count;
        size -= (size_t)count;
    }
    return true;
}

/* Get the next record, and decrypt it. */
static bool receive_record(struct tls *tls, enum record_type *type, struct span *data)
{
    struct direction *direction = &tls->receiving;
    uint8_t *header = tls->record, *body = tls->record + RECORD_HEADER;
    if (!receive_bytes(tls, header, RECORD_HEADER))
        return false;
    size_t size = get(header + 3, 2);
    *type = header[0];
    if (*type < RECORD_CHANGE_CIPHER || *type > RECORD_DATA || header[1] != 3)
        return fail(tls, ALERT_UNEXPECTED_MESSAGE, "the server does not use encryption");
    if (size > RECORD_MAX + (direction->is_encrypted ? RECORD_EXTRA : 0))
        return fail(tls, ALERT_RECORD_OVERFLOW, "the server has sent too much at once");
    if (!receive_bytes(tls, body, size))
        return false;

    if (direction->is_encrypted && *type != RECORD_CHANGE_CIPHER) {
        uint8_t nonce[CIPHER_NONCE_SIZE];
        /* Anybody could have sent something that is not encrypted. */
        if (*type != RECORD_DATA || size < CIPHER_TAG_SIZE + 1)
            return fail(tls, ALERT_UNEXPECTED_MESSAGE, "the server has sent something unencrypted");
        size -= CIPHER_TAG_SIZE;
        make_nonce(direction, nonce);
        if (!cipher_open(&direction->cipher, nonce, header, RECORD_HEADER, body, size,
                         body + size))
            return fail(tls, ALERT_BAD_RECORD, "what has arrived was damaged or changed");
        direction->number++;
        while (size > 0 && body[size - 1] == 0) /* there can be zeros to hide the size */
            size--;
        if (size == 0)
            return fail(tls, ALERT_UNEXPECTED_MESSAGE, "the server has sent an empty record");
        *type = body[--size];
        if (size > RECORD_MAX)
            return fail(tls, ALERT_RECORD_OVERFLOW, "the server has sent too much at once");
        if (*type == RECORD_CHANGE_CIPHER)
            return fail(tls, ALERT_UNEXPECTED_MESSAGE, "the server has sent an invalid record");
    }
    *data = (struct span){ body, size };
    if (*type == RECORD_ALERT) {
        if (size != 2)
            return fail(tls, ALERT_DECODE_ERROR, "the server has sent an invalid alert");
        if (body[1] != ALERT_CLOSE)
            return report_alert(tls, body[1]);
    }
    return true;
}

/* --- Keys ------------------------------------------------------------------ */

/* Get something from a secret, for a purpose that has a name, and depending on a hash. */
static void expand(const uint8_t secret[SHA256_SIZE], const char *label, const uint8_t *hash,
                   size_t hash_length, uint8_t *result, size_t size)
{
    uint8_t info[2 + 1 + 32 + 1 + SHA256_SIZE];
    size_t length = strlen("tls13 ") + strlen(label), used = 3;
    put(info, (uint32_t)size, 2);
    info[2] = (uint8_t)length;
    memcpy(info + used, "tls13 ", strlen("tls13 "));
    memcpy(info + used + strlen("tls13 "), label, strlen(label));
    used += length;
    info[used++] = (uint8_t)hash_length;
    memcpy(info + used, hash, hash_length);
    hkdf_expand(secret, info, used + hash_length, result, size);
}

static void hash_transcript(const struct tls *tls, uint8_t hash[SHA256_SIZE])
{
    struct hash copy = tls->transcript;
    hash_finish(&copy, hash);
}

/* Go on to the next stage, with a new secret. */
static void add_secret(struct tls *tls, const uint8_t secret[SHA256_SIZE])
{
    uint8_t empty[SHA256_SIZE], salt[SHA256_SIZE];
    hash_data(HASH_SHA256, NULL, 0, empty);
    expand(tls->secret, "derived", empty, sizeof(empty), salt, sizeof(salt));
    hkdf_extract(salt, sizeof(salt), secret, SHA256_SIZE, tls->secret);
}

/* Use the keys that belong to the secret of a direction from the next record on. */
static void use_secret(struct tls *tls, struct direction *direction)
{
    uint8_t key[CIPHER_MAX_KEY];
    expand(direction->secret, "key", NULL, 0, key, cipher_key_size(tls->cipher));
    expand(direction->secret, "iv", NULL, 0, direction->nonce, sizeof(direction->nonce));
    cipher_init(&direction->cipher, tls->cipher, key);
    memset(key, 0, sizeof(key));
    direction->number = 0;
    direction->is_encrypted = true;
}

/* Derive the secret of a direction from that of the current stage. */
static void set_secret(struct tls *tls, struct direction *direction, const char *label,
                       const uint8_t hash[SHA256_SIZE])
{
    expand(tls->secret, label, hash, SHA256_SIZE, direction->secret, SHA256_SIZE);
}

static void replace_secret(struct tls *tls, struct direction *direction)
{
    uint8_t next[SHA256_SIZE];
    expand(direction->secret, "traffic upd", NULL, 0, next, sizeof(next));
    memcpy(direction->secret, next, sizeof(next));
    use_secret(tls, direction);
}

/* --- Messages -------------------------------------------------------------- */

/* Send a message of the handshake, before which there is room for its header. */
static bool send_message(struct tls *tls, enum message_type type, uint8_t *message, size_t size)
{
    message[0] = (uint8_t)type;
    put(message + 1, (uint32_t)size, 3);
    size += MESSAGE_HEADER;
    hash_add(&tls->transcript, message, size);
    return send_record(tls, RECORD_HANDSHAKE, message, size);
}

/* Keep a part of the handshake until its messages are complete. */
static bool add_messages(struct tls *tls, struct span data)
{
    if (data.size == 0)
        return fail(tls, ALERT_UNEXPECTED_MESSAGE, "the server has sent an empty record");
    size_t kept = tls->messages_end - tls->messages_start;
    if (tls->messages_start > 0) {
        memmove(tls->messages, tls->messages + tls->messages_start, kept);
        tls->messages_start = 0;
        tls->messages_end = kept;
    }
    if (kept + data.size > tls->messages_room) {
        size_t room = 2 * (kept + data.size);
        uint8_t *larger = malloc(room);
        if (!larger)
            return fail(tls, ALERT_INTERNAL_ERROR, error_text(ENOMEM));
        if (kept > 0)
            memcpy(larger, tls->messages, kept);
        free(tls->messages);
        tls->messages = larger;
        tls->messages_room = room;
    }
    memcpy(tls->messages + kept, data.data, data.size);
    tls->messages_end += data.size;
    return true;
}

/* Whether there is no part of another message, as there must be none when the keys change. */
static bool is_at_end(const struct tls *tls)
{
    return tls->messages_start == tls->messages_end;
}

/* Get the next message with its header, if it is complete. Otherwise `message` is empty. */
static bool take_message(struct tls *tls, struct span *message)
{
    size_t size = tls->messages_end - tls->messages_start;
    *message = (struct span){ tls->messages + tls->messages_start, 0 };
    if (size < MESSAGE_HEADER)
        return true;
    size_t needed = MESSAGE_HEADER + get(message->data + 1, 3);
    if (needed > MESSAGE_MAX)
        return fail(tls, ALERT_DECODE_ERROR, "the server has sent too large a message");
    if (size >= needed) {
        message->size = needed;
        tls->messages_start += needed;
    }
    return true;
}

/* Wait for a message of the handshake. It stays there until the next one is received. */
static bool receive_message(struct tls *tls, struct span *message)
{
    for (;;) {
        if (!take_message(tls, message))
            return false;
        if (message->size > 0)
            return true;
        enum record_type type;
        struct span data;
        if (!receive_record(tls, &type, &data))
            return false;
        if (type == RECORD_CHANGE_CIPHER && is_at_end(tls) && data.size == 1 && data.data[0] == 1)
            continue;
        if (type == RECORD_ALERT)
            return fail_silently(tls, "the server has ended the connection");
        if (type != RECORD_HANDSHAKE)
            return fail(tls, ALERT_UNEXPECTED_MESSAGE, "the server has sent an unexpected message");
        if (!add_messages(tls, data))
            return false;
    }
}

/* The same if only one type is possible, for its content. `hash` gets the one of all messages
 * before it, unless it is NULL. */
static bool expect_message(struct tls *tls, enum message_type type, struct span *content,
                           uint8_t *hash)
{
    struct span message;
    if (!receive_message(tls, &message))
        return false;
    if (message.data[0] != type)
        return fail(tls, ALERT_UNEXPECTED_MESSAGE, "the server has sent an unexpected message");
    if (hash)
        hash_transcript(tls, hash);
    hash_add(&tls->transcript, message.data, message.size);
    *content = (struct span){ message.data + MESSAGE_HEADER, message.size - MESSAGE_HEADER };
    return true;
}

/* --- The first messages ---------------------------------------------------- */

/* The start of an extension. Returns where its content goes. */
static uint8_t *start_extension(uint8_t *output, enum extension_type type, size_t size)
{
    put(output, type, 2);
    put(output + 2, (uint32_t)size, 2);
    return output + 4;
}

#define MAX_HOST 255

static bool send_hello(struct tls *tls, const char *host)
{
    static const uint16_t suites[] = { SUITE_CHACHA20_POLY1305, SUITE_AES128_GCM };
    static const uint16_t schemes[] = {
        SIGNATURE_ECDSA_SHA256, SIGNATURE_ECDSA_SHA384, SIGNATURE_RSA_PSS_SHA256,
        SIGNATURE_RSA_PSS_SHA384, SIGNATURE_RSA_PSS_SHA512,
        SIGNATURE_RSA_SHA256, SIGNATURE_RSA_SHA384, SIGNATURE_RSA_SHA512, /* in certificates */
    };
    uint8_t message[MAX_HOST + 300], public_key[X25519_SIZE], *output = message + MESSAGE_HEADER;
    uint8_t random[RANDOM_SIZE];
    int error = random_bytes(random, sizeof(random));
    if (!error)
        error = random_bytes(tls->session_id, sizeof(tls->session_id));
    if (!error)
        error = random_bytes(tls->private_key, sizeof(tls->private_key));
    if (error)
        return fail_silently(tls, error_text(error));

    put(output, VERSION_1_2, 2);
    memcpy(output + 2, random, sizeof(random));
    output += 2 + sizeof(random);
    *output++ = SESSION_ID_SIZE;
    memcpy(output, tls->session_id, SESSION_ID_SIZE);
    output += SESSION_ID_SIZE;
    put(output, sizeof(suites), 2);
    output += 2;
    for (size_t i = 0; i < sizeof(suites) / sizeof(suites[0]); i++, output += 2)
        put(output, suites[i], 2);
    *output++ = 1; /* there is one way to compress, which is not to do that */
    *output++ = 0;

    uint8_t *extensions = output;
    output += 2;
    uint32_t address;
    size_t length = strlen(host);
    if (!parse_address(host, &address)) { /* those are not sent */
        output = start_extension(output, EXTENSION_SERVER_NAME, 5 + length);
        put(output, (uint32_t)(3 + length), 2);
        output[2] = 0;
        put(output + 3, (uint32_t)length, 2);
        memcpy(output + 5, host, length);
        output += 5 + length;
    }
    output = start_extension(output, EXTENSION_VERSIONS, 3);
    *output = 2;
    put(output + 1, VERSION_1_3, 2);
    output += 3;
    output = start_extension(output, EXTENSION_GROUPS, 4);
    put(output, 2, 2);
    put(output + 2, GROUP_X25519, 2);
    output += 4;
    output = start_extension(output, EXTENSION_SIGNATURES, 2 + sizeof(schemes));
    put(output, sizeof(schemes), 2);
    output += 2;
    for (size_t i = 0; i < sizeof(schemes) / sizeof(schemes[0]); i++, output += 2)
        put(output, schemes[i], 2);
    output = start_extension(output, EXTENSION_KEY_SHARE, 6 + X25519_SIZE);
    put(output, 4 + X25519_SIZE, 2);
    put(output + 2, GROUP_X25519, 2);
    put(output + 4, X25519_SIZE, 2);
    x25519_public_key(tls->private_key, public_key);
    memcpy(output + 6, public_key, X25519_SIZE);
    output += 6 + X25519_SIZE;
    put(extensions, (uint32_t)(output - extensions - 2), 2);
    return send_message(tls, MESSAGE_CLIENT_HELLO, message,
                        (size_t)(output - message) - MESSAGE_HEADER);
}

/* Read what the server has chosen. `key` gets its public key. */
static bool receive_hello(struct tls *tls, uint8_t key[X25519_SIZE])
{
    /* Instead of a random number, this says that the server wants another kind of key. */
    static const uint8_t retry[RANDOM_SIZE] = {
        0xCF, 0x21, 0xAD, 0x74, 0xE5, 0x9A, 0x61, 0x11, 0xBE, 0x1D, 0x8C, 0x02, 0x1E, 0x65, 0xB8,
        0x91, 0xC2, 0xA2, 0x11, 0x16, 0x7A, 0xBB, 0x8C, 0x5E, 0x07, 0x9E, 0x09, 0xE2, 0xC8, 0xA8,
        0x33, 0x9C,
    };
    static const char invalid[] = "the server has sent an invalid answer";
    static const char too_old[] = "the server only has older kinds of encryption than TLS 1.3";
    struct span content, random, session_id, extensions = { NULL, 0 }, data;
    uint32_t version, suite, compression, type, group;
    if (!expect_message(tls, MESSAGE_SERVER_HELLO, &content, NULL))
        return false;
    if (!take_number(&content, 2, &version) || !take_bytes(&content, RANDOM_SIZE, &random) ||
        !take_list(&content, 1, &session_id) || !take_number(&content, 2, &suite) ||
        !take_number(&content, 1, &compression) ||
        (content.size > 0 && (!take_list(&content, 2, &extensions) || content.size > 0)))
        return fail(tls, ALERT_DECODE_ERROR, invalid);
    if (memcmp(random.data, retry, sizeof(retry)) == 0)
        return fail(tls, ALERT_HANDSHAKE_FAILURE,
                    "the server has no encryption in common with inFlux (X25519)");

    bool is_1_3 = false, has_key = false;
    while (extensions.size > 0) {
        if (!take_number(&extensions, 2, &type) || !take_list(&extensions, 2, &data))
            return fail(tls, ALERT_DECODE_ERROR, invalid);
        if (type == EXTENSION_VERSIONS) {
            is_1_3 = data.size == 2 && get(data.data, 2) == VERSION_1_3;
        } else if (type == EXTENSION_KEY_SHARE) {
            struct span share;
            has_key = take_number(&data, 2, &group) && group == GROUP_X25519 &&
                      take_list(&data, 2, &share) && share.size == X25519_SIZE && data.size == 0;
            if (has_key)
                memcpy(key, share.data, X25519_SIZE);
        }
    }
    if (!is_1_3)
        return fail(tls, ALERT_PROTOCOL_VERSION, too_old);
    if (!has_key || version != VERSION_1_2 || compression != 0 ||
        session_id.size != SESSION_ID_SIZE ||
        memcmp(session_id.data, tls->session_id, SESSION_ID_SIZE) != 0 ||
        (suite != SUITE_AES128_GCM && suite != SUITE_CHACHA20_POLY1305))
        return fail(tls, ALERT_ILLEGAL_PARAMETER, invalid);
    tls->cipher = suite == SUITE_AES128_GCM ? CIPHER_AES128_GCM : CIPHER_CHACHA20_POLY1305;
    if (!is_at_end(tls))
        return fail(tls, ALERT_UNEXPECTED_MESSAGE, invalid);
    return true;
}

/* Calculate the common secret, and start to encrypt. */
static bool agree_on_keys(struct tls *tls, const uint8_t other_key[X25519_SIZE])
{
    static const uint8_t zeros[SHA256_SIZE];
    uint8_t shared[X25519_SIZE], hash[SHA256_SIZE];
    bool is_secret = x25519(tls->private_key, other_key, shared);
    memset(tls->private_key, 0, sizeof(tls->private_key));
    if (!is_secret)
        return fail(tls, ALERT_ILLEGAL_PARAMETER, "the server has sent an invalid key");
    hkdf_extract(zeros, sizeof(zeros), zeros, sizeof(zeros), tls->secret);
    add_secret(tls, shared);
    memset(shared, 0, sizeof(shared));
    hash_transcript(tls, hash);
    set_secret(tls, &tls->receiving, "s hs traffic", hash);
    set_secret(tls, &tls->sending, "c hs traffic", hash);
    use_secret(tls, &tls->receiving);
    use_secret(tls, &tls->sending);
    return true;
}

/* --- Who the server is ----------------------------------------------------- */

static const char invalid_certificate[] = "the server has sent an invalid certificate";

/* The certificates point into `kept`, which has to be freed when they are not needed any more. */
static bool receive_certificates(struct tls *tls, struct span content, uint8_t **kept)
{
    struct span context, list, data, extensions;
    uint8_t *copy = malloc(content.size + 1);
    if (!copy)
        return fail(tls, ALERT_INTERNAL_ERROR, error_text(ENOMEM));
    memcpy(copy, content.data, content.size);
    *kept = copy;
    content.data = copy;
    if (!take_list(&content, 1, &context) || context.size > 0 || !take_list(&content, 3, &list) ||
        content.size > 0)
        return fail(tls, ALERT_DECODE_ERROR, invalid_certificate);
    while (list.size > 0) {
        if (!take_list(&list, 3, &data) || !take_list(&list, 2, &extensions))
            return fail(tls, ALERT_DECODE_ERROR, invalid_certificate);
        if (tls->certificate_count == MAX_CERTIFICATES)
            continue;
        /* The others may be of no use, but the first one has to be right. */
        if (certificate_read(&tls->certificates[tls->certificate_count], data))
            tls->certificate_count++;
        else if (tls->certificate_count == 0)
            return fail(tls, ALERT_BAD_CERTIFICATE, invalid_certificate);
    }
    if (tls->certificate_count == 0)
        return fail(tls, ALERT_DECODE_ERROR, "the server has sent no certificate");
    return true;
}

/* The server signs everything so far, so nobody else can use its certificate. */
static bool check_signature(struct tls *tls, struct span content, const uint8_t hash[SHA256_SIZE])
{
    static const char purpose[] = "TLS 1.3, server CertificateVerify"; /* with a zero at the end */
    uint8_t message[64 + sizeof(purpose) + SHA256_SIZE];
    const struct public_key *key = &tls->certificates[0].key;
    uint32_t scheme;
    struct span signature;
    if (!take_number(&content, 2, &scheme) || !take_list(&content, 2, &signature) ||
        content.size > 0)
        return fail(tls, ALERT_DECODE_ERROR, invalid_certificate);
    if (!tls->certificates[0].has_key)
        return fail(tls, ALERT_BAD_CERTIFICATE,
                    "its certificate is of a kind that is not supported");
    memset(message, ' ', 64);
    memcpy(message + 64, purpose, sizeof(purpose));
    memcpy(message + 64 + sizeof(purpose), hash, SHA256_SIZE);
    /* The older kind of signatures is only for certificates. */
    bool is_allowed = key->kind == KEY_P256   ? scheme == SIGNATURE_ECDSA_SHA256
                      : key->kind == KEY_P384 ? scheme == SIGNATURE_ECDSA_SHA384
                                              : scheme >= SIGNATURE_RSA_PSS_SHA256 &&
                                                    scheme <= SIGNATURE_RSA_PSS_SHA512;
    if (!is_allowed)
        return fail(tls, ALERT_ILLEGAL_PARAMETER, invalid_certificate);
    if (!signature_is_valid(key, scheme, message, sizeof(message), signature))
        return fail(tls, ALERT_DECRYPT_ERROR, "the certificate does not belong to the server");
    return true;
}

static bool check_server(struct tls *tls, struct span content, const char *host)
{
    uint8_t *kept = NULL, hash[SHA256_SIZE];
    struct span verify;
    bool is_right = receive_certificates(tls, content, &kept) &&
                    expect_message(tls, MESSAGE_CERTIFICATE_VERIFY, &verify, hash) &&
                    check_signature(tls, verify, hash);
    if (is_right) {
        const char *problem = certificates_check(tls->certificates, tls->certificate_count, host);
        is_right = !problem || fail(tls, ALERT_BAD_CERTIFICATE, problem);
    }
    free(kept);
    return is_right;
}

/* --- The end of the handshake ---------------------------------------------- */

/* The last message of both sides proves that they have the same keys and have seen the same. */
static void make_proof(const struct direction *direction, const uint8_t hash[SHA256_SIZE],
                       uint8_t proof[SHA256_SIZE])
{
    uint8_t key[SHA256_SIZE];
    expand(direction->secret, "finished", NULL, 0, key, sizeof(key));
    hmac(key, sizeof(key), hash, SHA256_SIZE, proof);
}

static bool finish(struct tls *tls, bool wants_certificate)
{
    static const uint8_t zeros[SHA256_SIZE];
    uint8_t hash[SHA256_SIZE], proof[SHA256_SIZE];
    uint8_t message[MESSAGE_HEADER + SHA256_SIZE];
    struct span content;
    if (!expect_message(tls, MESSAGE_FINISHED, &content, hash))
        return false;
    make_proof(&tls->receiving, hash, proof);
    if (content.size != sizeof(proof) || !is_equal(content.data, proof, sizeof(proof)))
        return fail(tls, ALERT_DECRYPT_ERROR, "the start of the connection was changed on the way");
    if (!is_at_end(tls))
        return fail(tls, ALERT_UNEXPECTED_MESSAGE, "the server has sent an unexpected message");
    hash_transcript(tls, hash); /* the next keys only depend on the messages up to here */

    if (!send_record(tls, RECORD_CHANGE_CIPHER, (uint8_t[]){ 1 }, 1))
        return false;
    if (wants_certificate) { /* there is none, which most servers do not mind */
        memset(message + MESSAGE_HEADER, 0, 4);
        if (!send_message(tls, MESSAGE_CERTIFICATE, message, 4))
            return false;
    }
    uint8_t own_hash[SHA256_SIZE];
    hash_transcript(tls, own_hash);
    make_proof(&tls->sending, own_hash, message + MESSAGE_HEADER);
    if (!send_message(tls, MESSAGE_FINISHED, message, SHA256_SIZE))
        return false;

    add_secret(tls, zeros);
    set_secret(tls, &tls->receiving, "s ap traffic", hash);
    set_secret(tls, &tls->sending, "c ap traffic", hash);
    use_secret(tls, &tls->receiving);
    use_secret(tls, &tls->sending);
    memset(tls->secret, 0, sizeof(tls->secret));
    tls->is_ready = true;
    return true;
}

static bool shake_hands(struct tls *tls, const char *host)
{
    uint8_t key[X25519_SIZE];
    struct span content, message;
    hash_start(&tls->transcript, HASH_SHA256);
    if (!send_hello(tls, host) || !receive_hello(tls, key) || !agree_on_keys(tls, key) ||
        !expect_message(tls, MESSAGE_EXTENSIONS, &content, NULL))
        return false;

    if (!receive_message(tls, &message))
        return false;
    bool wants_certificate = message.data[0] == MESSAGE_CERTIFICATE_REQUEST;
    if (wants_certificate) {
        /* Ours is sent back with the same context, which is empty at this point. */
        if (message.size < MESSAGE_HEADER + 1 || message.data[MESSAGE_HEADER] != 0)
            return fail(tls, ALERT_DECODE_ERROR, "the server has sent an invalid request");
        hash_add(&tls->transcript, message.data, message.size);
        if (!receive_message(tls, &message))
            return false;
    }
    if (message.data[0] != MESSAGE_CERTIFICATE)
        return fail(tls, ALERT_UNEXPECTED_MESSAGE, "the server has sent an unexpected message");
    hash_add(&tls->transcript, message.data, message.size);
    content = (struct span){ message.data + MESSAGE_HEADER, message.size - MESSAGE_HEADER };
    return check_server(tls, content, host) && finish(tls, wants_certificate);
}

struct tls *tls_connect(int fd, const char *host)
{
    struct tls *tls = malloc(sizeof(*tls));
    if (!tls)
        return NULL;
    memset(tls, 0, sizeof(*tls));
    tls->fd = fd;
    /* A dot at the end just means that the name is complete. It is not a part of it here. */
    char name[MAX_HOST + 1];
    size_t length = strlen(host);
    if (length > 0 && host[length - 1] == '.')
        length--;
    if (length == 0 || length >= sizeof(name)) {
        fail_silently(tls, "this name is not possible");
        return tls;
    }
    memcpy(name, host, length);
    name[length] = '\0';
    shake_hands(tls, name);
    return tls;
}

const char *tls_problem(const struct tls *tls)
{
    return tls->problem;
}

/* --- Data ------------------------------------------------------------------ */

/* Handle messages that can come at any time after the handshake. */
static bool handle_messages(struct tls *tls, struct span data)
{
    struct span message;
    if (!add_messages(tls, data))
        return false;
    for (;;) {
        if (!take_message(tls, &message))
            return false;
        if (message.size == 0)
            return true;
        if (message.data[0] == MESSAGE_NEW_TICKET)
            continue; /* for connecting again more quickly, which is not supported */
        if (message.data[0] != MESSAGE_KEY_UPDATE || message.size != MESSAGE_HEADER + 1 ||
            message.data[MESSAGE_HEADER] > 1 || !is_at_end(tls))
            return fail(tls, ALERT_UNEXPECTED_MESSAGE, "the server has sent an unexpected message");
        bool is_requested = message.data[MESSAGE_HEADER];
        replace_secret(tls, &tls->receiving);
        if (is_requested) { /* the same for the other direction */
            uint8_t answer[MESSAGE_HEADER + 1] = { MESSAGE_KEY_UPDATE, 0, 0, 1, 0 };
            if (!send_record(tls, RECORD_HANDSHAKE, answer, sizeof(answer)))
                return false;
            replace_secret(tls, &tls->sending);
        }
    }
}

int64_t tls_read(struct tls *tls, void *buffer, size_t size)
{
    while (tls->data_start == tls->data_end) {
        enum record_type type;
        struct span data;
        if (tls->problem || !tls->is_ready)
            return -1;
        if (tls->has_ended || size == 0)
            return 0;
        if (!receive_record(tls, &type, &data))
            return -1;
        if (type != RECORD_HANDSHAKE && !is_at_end(tls)) {
            fail(tls, ALERT_UNEXPECTED_MESSAGE, "the server has sent an unexpected message");
        } else if (type == RECORD_DATA) {
            tls->data_start = (size_t)(data.data - tls->record);
            tls->data_end = tls->data_start + data.size;
        } else if (type == RECORD_ALERT) {
            tls->has_ended = true;
        } else if (type == RECORD_HANDSHAKE) {
            handle_messages(tls, data);
        } else {
            fail(tls, ALERT_UNEXPECTED_MESSAGE, "the server has sent an unexpected message");
        }
    }
    size_t count = tls->data_end - tls->data_start;
    if (count > size)
        count = size;
    memcpy(buffer, tls->record + tls->data_start, count);
    tls->data_start += count;
    return (int64_t)count;
}

bool tls_write(struct tls *tls, const void *data, size_t size)
{
    const uint8_t *bytes = data;
    if (tls->problem || !tls->is_ready)
        return false;
    while (size > 0) {
        size_t part = size < RECORD_MAX ? size : RECORD_MAX;
        if (!send_record(tls, RECORD_DATA, bytes, part))
            return false;
        bytes += part;
        size -= part;
    }
    return true;
}

void tls_close(struct tls *tls)
{
    if (!tls)
        return;
    if (tls->is_ready && !tls->problem)
        send_record(tls, RECORD_ALERT, (uint8_t[]){ 1, ALERT_CLOSE }, 2);
    free(tls->messages);
    memset(tls, 0, sizeof(*tls));
    free(tls);
}
