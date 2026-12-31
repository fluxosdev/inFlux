#pragma once

#include <influx.h>

/*
 * Getting files from web servers with HTTP/1.1, also encrypted with https://. Whatever goes wrong
 * is described in a text for the user.
 */

/* --- url.c ----------------------------------------------------------------- */

#define URL_SIZE 2048 /* of the longest address, with the terminator */

/* Whether an address starts with this scheme, such as "https". */
bool url_has_scheme(const char *address, const char *scheme);

/* Find out what an address means in a file that has the address `base`, which can be NULL. So
 * "../a.html" in "http://b.c/d/e.html" is "http://b.c/a.html". Characters that are not allowed are
 * encoded. `result` has room for URL_SIZE characters, and can be the same as `base`. Returns false
 * if there is no result, or it is too long. */
bool url_resolve(const char *base, const char *reference, char *result);

/* Replace codes such as %20 by the characters that they stand for. */
void url_decode(char *text);

/* The part after the #, or NULL if there is none. */
const char *url_fragment(const char *address);

/* --- http.c ---------------------------------------------------------------- */

struct http_request {
    const char *agent;  /* the name of the program */
    const char *accept; /* the types that it can use, such as "text/html" */
    /* What the user has filled in, or NULL to just get the file. */
    const char *form;
    size_t form_length;
};

struct http {
    char address[URL_SIZE]; /* where the server has sent us in the end */
    uint32_t status;        /* 200 if all went well */
    char type[128];         /* of the file, such as "text/html; charset=utf-8", or empty */
    char problem[512];      /* what has gone wrong, or empty */

    /* For http.c. */
    int fd;
    struct tls *tls; /* or NULL if it is not encrypted */
    char host[256];
    uint64_t left;   /* to be read of the file, or of this part of it */
    bool is_chunked; /* the file comes in parts, as the server did not know its size at first */
    bool is_first;   /* there has not been a part yet */
    bool is_done;
    char input[0x10000]; /* what has arrived but has not been used yet */
    size_t start, end;
};

/* Ask a server for a file, and go to where it sends us. Returns false if there is a problem, but
 * not if the server answers with an error, which `status` tells. */
bool http_open(struct http *http, const char *address, const struct http_request *request);

/* Read the file. Returns how much that was, 0 at its end, or -1 if there is a problem. That is also
 * so if the connection ends before the file is complete. */
int64_t http_read(struct http *http, void *buffer, size_t size);

/* This is also possible after a problem, or if nothing has been opened. */
void http_close(struct http *http);
