#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/network.h"
#include "fs/vfs.h"
#include "net/packet.h"
#include "proc/spinlock.h"
#include "proc/thread.h"

struct file;
struct tcp_connection;

/*
 * Sockets, through which programs use the network. They are files without a name. The functions in
 * the first part take the lock of the network code themselves, and those that wait can be
 * interrupted. All return a negated error number on failure.
 */

struct socket {
    struct inode inode;
    enum socket_type type;
    struct network_address local, remote; /* 0 is what has not been chosen yet */
    bool connected; /* `remote` is valid */
    int error;      /* that has not been reported yet, for all but SOCKET_TCP */
    struct socket *next;

    /* For all but SOCKET_TCP: what has arrived. Each packet starts with a struct
     * network_address. */
    struct packet_queue messages;
    size_t message_memory;

    /* For SOCKET_TCP. */
    struct tcp_connection *connection;
    bool listening;
    unsigned backlog; /* how many connections can wait for being accepted */

    /* For those who wait. The lock only protects these, and is always taken last. */
    struct spinlock lock;
    uint64_t changes;
    struct wait_queue changed;
};

int socket_open(enum socket_type type, struct file **result);

/* The socket that an open file is, or NULL. */
struct socket *socket_from_file(const struct file *file);

/* Choose our own address, which can be ADDRESS_ANY, and port, which can be 0 for any. */
int socket_bind(struct socket *socket, const struct network_address *local);

/* Connect to another computer. For all but SOCKET_TCP, this just means that messages are only
 * exchanged with that one. */
int socket_connect(struct socket *socket, const struct network_address *remote);

int socket_listen(struct socket *socket, int backlog);

/* Wait for a connection, and open a new socket for it. */
int socket_accept(struct socket *socket, struct file **result, struct network_address *remote);

/* Send data, all of it unless something goes wrong. Without `target`, the socket has to be
 * connected. */
int64_t socket_send(struct socket *socket, const void *data, size_t count,
                    const struct network_address *target);

/* Wait for data. At the end of a connection, this gives 0. What does not fit into the buffer stays
 * there for the next time, but only with SOCKET_TCP; from other messages it gets lost. */
int64_t socket_receive(struct socket *socket, void *buffer, size_t count,
                       struct network_address *source);

/* Tell the other side that nothing more will be sent. */
int socket_shutdown(struct socket *socket);

/* Describe the socket or connection with this number, counted from 0. Returns 1, or 0 if there
 * are fewer. */
int socket_get_info(unsigned index, struct socket_info *info);

/* The rest is for the protocols and needs the lock. */

struct socket *socket_first(void);

/* Something has changed that somebody could wait for. */
void socket_changed(struct socket *socket);

/* Take over a message, whose headers have been removed. */
void socket_add_message(struct socket *socket, struct packet *packet,
                        const struct network_address *source);

void socket_set_error(struct socket *socket, int error);
