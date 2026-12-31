#pragma once

#include <influx.h>

/*
 * Encrypted connections (TLS 1.3, RFC 8446), as with https://. Nobody on the way can read or change
 * what is sent, and the other side has to prove with a certificate that it is who it should be.
 * This is only for the side that connects to a server.
 */
struct tls;

/* Start encryption on a socket that is connected already. `host` is the name that the certificate
 * has to be for. This waits for the server. Returns NULL if there is not enough memory. Otherwise
 * tls_problem() tells whether it has worked. */
struct tls *tls_connect(int fd, const char *host);

/* Describe what has gone wrong with the connection. Returns NULL if nothing has. */
const char *tls_problem(const struct tls *tls);

/* Get what the server has sent, but not always as much as asked for. Returns how much, 0 when the
 * server has said that this is all, or -1 if there is a problem. That is also so if the connection
 * just ends, as then somebody else could have cut it off. */
int64_t tls_read(struct tls *tls, void *buffer, size_t size);

/* Send all of this. Returns false if there is a problem. */
bool tls_write(struct tls *tls, const void *data, size_t size);

/* Say that nothing more will be sent, and forget the keys. The socket stays open. `tls` can be
 * NULL. */
void tls_close(struct tls *tls);
