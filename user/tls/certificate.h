#pragma once

#include "crypto.h"

/*
 * Certificates (X.509, RFC 5280). Each one says which key belongs to which name, and is signed by
 * somebody else, who has a certificate as well. The last one in such a chain has to be on the list
 * of those that are trusted, a file that comes with the system.
 */

#define TRUSTED_CERTIFICATES "/etc/ssl/certificates.pem"

struct certificate {
    struct span whole, signed_part;
    struct span subject, issuer; /* whom it is for, and who has signed it */
    struct span names;           /* the computers it is for */
    struct public_key key;
    enum signature_scheme scheme; /* or SIGNATURE_NONE if it is not supported */
    struct span signature;
    uint64_t not_before, not_after; /* in seconds, see time_in_seconds() */
    bool has_key;          /* otherwise it is of a kind that is not supported */
    bool is_authority;     /* the key may be used to sign certificates */
    bool is_for_servers;   /* and for encrypted connections */
    bool is_for_signing;   /* and to sign other things */
    bool has_restrictions; /* there is something important in it that is not supported */
    int max_below; /* how many others can be between it and the last one, or -1 for any number */
};

/* Read a certificate, of which this then has pointers to its parts. */
bool certificate_read(struct certificate *certificate, struct span data);

/* The list of the trusted ones. The first one returns false if the file cannot be read. */
struct trusted {
    uint8_t *file; /* which has the certificates in it */
    struct certificate *list;
    int count;
};

bool trusted_read(struct trusted *trusted);
void trusted_free(struct trusted *trusted);

/* Whether it is for a computer with this name or address. */
bool certificate_has_name(const struct certificate *certificate, const char *name);

/* Make sure that the first certificate, which is that of the server, can be trusted now and is for
 * this name. The others are there to help with that. Returns NULL, or what is wrong. */
#define MAX_CERTIFICATES 10

const char *certificates_check(const struct certificate certificates[], int count,
                               const char *name);
