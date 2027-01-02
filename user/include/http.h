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

/* Canonical origin of a supported HTTP(S) URL. `port` can be NULL. */
bool http_origin(const char *address, char origin[URL_SIZE], uint32_t *port);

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

#define MAX_COOKIES_SENT 8192 /* bytes for one request, with the terminator */
#define MAX_COOKIE       4400 /* as it comes from a server, with the terminator */

struct http_request {
    const char *agent;  /* the name of the program */
    const char *accept; /* the types that it can use, such as "text/html" */
    /* What the user has filled in, or NULL to just get the file. */
    const char *form;
    size_t form_length;
    const char *form_page; /* the address of the page with the form, or NULL if that is unknown */
    bool may_compress;     /* the server can send the file compressed, which is undone here */
    /* For callers that manage redirects and supply their own validated HTTP request fields. */
    const char *method;
    const char *headers; /* complete field lines ending in CRLF */
    const void *body;
    size_t body_length;
    bool no_redirects;

    /* For cookies, or NULL. The first function puts together what to send to an address, such as
     * "a=1; b=2", or an empty text. The second one is called for each that comes from there, with
     * the time that it is for the server, or 0. This is also done for each address on the way to
     * the last one. */
    void (*get_cookies)(const char *address, bool with_form, char text[MAX_COOKIES_SENT]);
    void (*set_cookie)(const char *address, const char *text, int64_t server_time);
};

/* Read the time in a header, such as "Sun, 06 Nov 1994 08:49:37 GMT", in seconds since the start of
 * 1970. Returns 0 if it is none. */
int64_t http_time(const char *text);
/* The same for the time that it is for this computer, which can be in any time zone. */
int64_t http_now(void);

struct http {
    char address[URL_SIZE]; /* where the server has sent us in the end */
    uint32_t status;        /* 200 if all went well */
    char status_text[128];
    char location[URL_SIZE];
    char type[128];         /* of the file, such as "text/html; charset=utf-8", or empty */
    char problem[512];      /* what has gone wrong, or empty */
    const char *stage;      /* which part of the request was being processed */
    size_t problem_detail;  /* offset of the message after the address in `problem` */

    /* For http.c. */
    int fd;
    struct tls *tls; /* or NULL if it is not encrypted */
    char host[256];
    uint64_t left;   /* to be read of the file, or of this part of it */
    bool is_chunked; /* the file comes in parts, as the server did not know its size at first */
    bool is_first;   /* there has not been a part yet */
    bool is_done;
    struct inflate *inflate; /* or NULL if the file is not compressed */
    bool is_inflating;       /* its header has been read */
    char input[0x10000]; /* what has arrived but has not been used yet */
    size_t start, end;
};

/* Ask a server for a file, and go to where it sends us. Returns false if there is a problem, but
 * not if the server answers with an error, which `status` tells. */
bool http_open(struct http *http, const char *address, const struct http_request *request);

/* Borrow the last HTTP response's field lines until the next http_open(). */
const char *http_response_fields(void);

/* Read the file. Returns how much that was, 0 at its end, or -1 if there is a problem. That is also
 * so if the connection ends before the file is complete. */
int64_t http_read(struct http *http, void *buffer, size_t size);

/* This is also possible after a problem, or if nothing has been opened. */
void http_close(struct http *http);
