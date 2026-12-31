#include "net/socket.h"

#include "abi/errno.h"
#include "abi/files.h"
#include "kernel/random.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "net/icmp.h"
#include "net/interface.h"
#include "net/tcp.h"
#include "net/udp.h"

/* Ports for sockets that do not choose one themselves. */
#define FIRST_FREE_PORT 49152
#define FREE_PORTS      (65536 - FIRST_FREE_PORT)

#define MAX_BACKLOG 64

/* How much memory messages that nobody has read yet can take up. The next one after that gets
 * lost. */
#define MAX_MESSAGE_MEMORY (256 * 1024)

static struct socket *sockets;

static struct socket *socket_of(struct inode *inode)
{
    return (struct socket *)((char *)inode - offsetof(struct socket, inode));
}

struct socket *socket_first(void)
{
    return sockets;
}

/* --- Waiting --------------------------------------------------------------- */

void socket_changed(struct socket *socket)
{
    uint64_t flags = spin_lock(&socket->lock);
    socket->changes++;
    wait_queue_wake_all(&socket->changed);
    spin_unlock(&socket->lock, flags);
    vfs_ready_changed();
}

/* Release the lock of the network code until something has changed. As changes need that lock, none
 * can be missed. Returns 0 or -EINTR. */
static int wait_for_change(struct socket *socket)
{
    uint64_t before = socket->changes;
    net_unlock();
    bool interrupted = false;
    uint64_t flags = spin_lock(&socket->lock);
    while (socket->changes == before && !interrupted)
        interrupted = !wait_queue_sleep_interruptible(&socket->changed, &socket->lock);
    spin_unlock(&socket->lock, flags);
    net_lock();
    return interrupted ? -EINTR : 0;
}

/* --- Messages -------------------------------------------------------------- */

static size_t memory_of(const struct packet *packet)
{
    return sizeof(*packet) + PACKET_HEADROOM + packet->size;
}

void socket_add_message(struct socket *socket, struct packet *packet,
                        const struct network_address *source)
{
    /* The headers that were there before took up more than this. */
    memcpy(packet_add_header(packet, sizeof(*source)), source, sizeof(*source));
    if (socket->message_memory >= MAX_MESSAGE_MEMORY) {
        packet_free(packet);
        return;
    }
    socket->message_memory += memory_of(packet);
    packet_queue_add(&socket->messages, packet);
    socket_changed(socket);
}

void socket_set_error(struct socket *socket, int error)
{
    socket->error = error;
    socket_changed(socket);
}

static int take_error(struct socket *socket)
{
    int error = socket->error;
    socket->error = 0;
    return error;
}

/* --- Ports ----------------------------------------------------------------- */

static bool overlaps(uint32_t a, uint32_t b)
{
    return a == b || a == ADDRESS_ANY || b == ADDRESS_ANY;
}

/* Whether another socket already gets what arrives at an address. */
static bool is_taken(const struct socket *socket, const struct network_address *local)
{
    for (const struct socket *other = sockets; other; other = other->next) {
        /* Connections that have been accepted share the port of the socket that listens. */
        bool counts = other->type != SOCKET_TCP || !other->connection;
        if (other != socket && other->type == socket->type && counts &&
            other->local.port == local->port && overlaps(other->local.address, local->address))
            return true;
    }
    return false;
}

static bool has_connection(uint16_t port)
{
    for (const struct tcp_connection *c = tcp_first(); c; c = c->next) {
        if (c->local.port == port)
            return true;
    }
    return false;
}

/* Returns 0 if all are in use. */
static uint16_t find_free_port(const struct socket *socket, uint32_t address)
{
    uint32_t start = random_number() % FREE_PORTS;
    for (uint32_t i = 0; i < FREE_PORTS; i++) {
        struct network_address local = {
            address, (uint16_t)(FIRST_FREE_PORT + (start + i) % FREE_PORTS),
        };
        if (!is_taken(socket, &local) &&
            !(socket->type == SOCKET_TCP && has_connection(local.port)))
            return local.port;
    }
    return 0;
}

static int bind(struct socket *socket, const struct network_address *local)
{
    if (socket->local.port != 0)
        return -EINVAL; /* this can only be done once */
    if (local->address != ADDRESS_ANY && !ip_is_own(local->address))
        return -EADDRNOTAVAIL;
    struct network_address chosen = *local;
    if (chosen.port == 0) {
        chosen.port = find_free_port(socket, chosen.address);
        if (chosen.port == 0) {
            tcp_forget_finished();
            chosen.port = find_free_port(socket, chosen.address);
        }
        if (chosen.port == 0)
            return -EADDRNOTAVAIL;
    } else if (is_taken(socket, &chosen)) {
        return -EADDRINUSE;
    }
    socket->local = chosen;
    return 0;
}

/* Make sure that a socket has a port, so that answers find it. */
static int bind_to_any(struct socket *socket)
{
    return socket->local.port != 0 ? 0 : bind(socket, &(struct network_address){ 0 });
}

int socket_bind(struct socket *socket, const struct network_address *local)
{
    net_lock();
    int error = bind(socket, local);
    net_unlock();
    return error;
}

/* --- Connections ----------------------------------------------------------- */

static int connect_tcp(struct socket *socket, const struct network_address *remote)
{
    if (socket->listening)
        return -EINVAL;
    if (socket->connection)
        return -EISCONN;
    if (remote->port == 0)
        return -ECONNREFUSED;
    if (ip_is_group(remote->address))
        return -ENETUNREACH;
    struct ip_route route;
    int error = ip_find_route(remote->address, &route);
    if (!error)
        error = bind_to_any(socket);
    if (error)
        return error;
    if (socket->local.address == ADDRESS_ANY)
        socket->local.address = route.source;
    socket->remote = *remote;
    error = tcp_connect(socket);
    while (!error && (socket->connection->state == TCP_SYN_SENT ||
                      socket->connection->state == TCP_SYN_RECEIVED))
        error = wait_for_change(socket);
    if (!error)
        error = socket->connection->error;
    socket->connected = !error;
    return error;
}

int socket_connect(struct socket *socket, const struct network_address *remote)
{
    net_lock();
    int error;
    if (socket->type == SOCKET_TCP) {
        error = connect_tcp(socket, remote);
    } else {
        struct ip_route route;
        error = ip_find_route(remote->address, &route);
        if (!error)
            error = bind_to_any(socket);
        if (!error) {
            socket->remote = *remote;
            socket->connected = true;
        }
    }
    net_unlock();
    return error;
}

int socket_listen(struct socket *socket, int backlog)
{
    net_lock();
    int error = socket->type != SOCKET_TCP ? -EOPNOTSUPP
              : socket->connection ? -EISCONN : bind_to_any(socket);
    if (!error) {
        socket->listening = true;
        socket->backlog = backlog < 1 ? 1 : backlog > MAX_BACKLOG ? MAX_BACKLOG
                                                                  : (unsigned)backlog;
    }
    net_unlock();
    return error;
}

/* --- Files ----------------------------------------------------------------- */

static int64_t socket_read(struct inode *inode, void *buffer, size_t count, uint64_t *offset)
{
    (void)offset;
    return socket_receive(socket_of(inode), buffer, count, NULL);
}

static int64_t socket_write(struct inode *inode, const void *buffer, size_t count,
                            uint64_t *offset, bool append)
{
    (void)offset;
    (void)append;
    return socket_send(socket_of(inode), buffer, count, NULL);
}

static bool socket_is_ready(struct inode *inode)
{
    struct socket *socket = socket_of(inode);
    const struct tcp_connection *connection = socket->connection;
    net_lock();
    bool ready;
    if (socket->type != SOCKET_TCP)
        ready = socket->messages.count > 0 || socket->error;
    else if (socket->listening)
        ready = tcp_can_accept(socket);
    else /* without a connection, reading fails at once */
        ready = !connection || tcp_available(connection) > 0 || tcp_is_at_end(connection);
    net_unlock();
    return ready;
}

static void socket_release(struct inode *inode)
{
    struct socket *socket = socket_of(inode);
    net_lock();
    struct socket **link = &sockets;
    while (*link != socket)
        link = &(*link)->next;
    *link = socket->next;
    if (socket->listening)
        tcp_stop_listening(socket);
    if (socket->connection)
        tcp_close(socket->connection);
    packet_queue_clear(&socket->messages);
    net_unlock();
    kfree(socket);
}

static const struct inode_operations operations = {
    .read = socket_read,
    .write = socket_write,
    .is_ready = socket_is_ready,
    .release = socket_release,
};

struct socket *socket_from_file(const struct file *file)
{
    return file->inode->operations == &operations ? socket_of(file->inode) : NULL;
}

int socket_open(enum socket_type type, struct file **result)
{
    struct socket *socket = kmalloc(sizeof(*socket));
    if (!socket)
        return -ENOMEM;
    memset(socket, 0, sizeof(*socket));
    socket->inode = (struct inode){ &operations, INODE_PIPE, 1 };
    socket->type = type;
    net_lock();
    socket->next = sockets;
    sockets = socket;
    net_unlock();
    /* Even if this fails, it takes over the reference and so frees the socket. */
    return vfs_open_inode(&socket->inode, O_RDWR, result);
}

int socket_accept(struct socket *socket, struct file **result, struct network_address *remote)
{
    /* First get what can fail, so that no connection gets lost. */
    struct file *file;
    int error = socket_open(SOCKET_TCP, &file);
    if (error)
        return error;
    net_lock();
    struct tcp_connection *connection = NULL;
    if (!socket->listening)
        error = -EINVAL;
    while (!error && !(connection = tcp_accept(socket)))
        error = wait_for_change(socket);
    if (!error) {
        struct socket *accepted = socket_from_file(file);
        accepted->connection = connection;
        accepted->connected = true;
        accepted->local = connection->local;
        accepted->remote = connection->remote;
        connection->socket = accepted;
        *remote = connection->remote;
    }
    net_unlock();
    if (error)
        vfs_close(file);
    else
        *result = file;
    return error;
}

/* --- Data ------------------------------------------------------------------ */

/* Needs the lock. */
static int64_t send_stream(struct socket *socket, const void *data, size_t count)
{
    if (!socket->connection)
        return -ENOTCONN;
    size_t done = 0;
    int64_t result = 0;
    while (done < count) {
        result = tcp_write(socket->connection, (const char *)data + done, count - done);
        if (result == 0)
            result = wait_for_change(socket);
        else if (result > 0)
            done += (size_t)result;
        if (result < 0)
            break;
    }
    return done > 0 ? (int64_t)done : result; /* the next attempt gets the error */
}

/* Needs the lock. */
static int64_t send_message(struct socket *socket, const void *data, size_t count,
                            const struct network_address *target)
{
    if (!target && !socket->connected)
        return -EDESTADDRREQ;
    if (count > MAX_MESSAGE)
        return -EMSGSIZE;
    int error = take_error(socket);
    if (!error)
        error = bind_to_any(socket);
    if (!target)
        target = &socket->remote;
    if (!error)
        error = socket->type == SOCKET_PING ? icmp_send_ping(socket, target, data, count)
                                            : udp_send_message(socket, target, data, count);
    return error ? error : (int64_t)count;
}

int64_t socket_send(struct socket *socket, const void *data, size_t count,
                    const struct network_address *target)
{
    net_lock();
    int64_t result;
    if (socket->type != SOCKET_TCP)
        result = send_message(socket, data, count, target);
    else
        result = target ? -EISCONN : send_stream(socket, data, count);
    net_unlock();
    return result;
}

/* Needs the lock. */
static int64_t receive_stream(struct socket *socket, void *buffer, size_t count)
{
    struct tcp_connection *connection = socket->connection;
    if (!connection)
        return -ENOTCONN;
    if (count == 0)
        return 0;
    for (;;) {
        size_t size = tcp_read(connection, buffer, count);
        if (size > 0)
            return (int64_t)size;
        if (tcp_is_at_end(connection))
            return connection->fin_received ? 0 : connection->error;
        int error = wait_for_change(socket);
        if (error)
            return error;
    }
}

/* Needs the lock. */
static int64_t receive_message(struct socket *socket, void *buffer, size_t count,
                               struct network_address *source)
{
    struct packet *packet;
    while (!(packet = packet_queue_take(&socket->messages))) {
        int error = take_error(socket);
        if (!error)
            error = wait_for_change(socket);
        if (error)
            return error;
    }
    socket->message_memory -= memory_of(packet);
    memcpy(source, packet->data, sizeof(*source));
    packet_remove_header(packet, sizeof(*source));
    if (count > packet->size)
        count = packet->size;
    memcpy(buffer, packet->data, count);
    packet_free(packet);
    return (int64_t)count;
}

int64_t socket_receive(struct socket *socket, void *buffer, size_t count,
                       struct network_address *source)
{
    struct network_address from = { 0 };
    net_lock();
    int64_t result;
    if (socket->type == SOCKET_TCP) {
        from = socket->remote;
        result = receive_stream(socket, buffer, count);
    } else {
        result = receive_message(socket, buffer, count, &from);
    }
    net_unlock();
    if (source)
        *source = from;
    return result;
}

int socket_shutdown(struct socket *socket)
{
    net_lock();
    int error = 0;
    if (socket->type != SOCKET_TCP)
        error = -EOPNOTSUPP;
    else if (!socket->connected)
        error = -ENOTCONN;
    else
        tcp_finish_sending(socket->connection);
    net_unlock();
    return error;
}

/* --- Information ----------------------------------------------------------- */

static void describe_connection(const struct tcp_connection *connection, struct socket_info *info)
{
    *info = (struct socket_info){
        .type = SOCKET_TCP,
        .state = connection->state,
        .local = connection->local,
        .remote = connection->remote,
        .receive_queue = tcp_available(connection),
    };
    uint32_t queued = connection->send_end - connection->unacknowledged;
    /* Before and after all of the data, these are one more or less than that. */
    if (connection->state != TCP_SYN_SENT && connection->state != TCP_SYN_RECEIVED &&
        queued != UINT32_MAX)
        info->send_queue = queued;
}

static void describe_socket(const struct socket *socket, struct socket_info *info)
{
    *info = (struct socket_info){
        .type = socket->type,
        .state = socket->listening ? TCP_LISTEN : TCP_CLOSED,
        .local = socket->local,
    };
    if (socket->connected)
        info->remote = socket->remote;
    for (const struct packet *packet = socket->messages.first; packet; packet = packet->next)
        info->receive_queue += packet->size - sizeof(struct network_address);
}

int socket_get_info(unsigned index, struct socket_info *info)
{
    int found = 0;
    net_lock();
    for (const struct socket *socket = sockets; socket && !found; socket = socket->next) {
        if (!socket->connection && index-- == 0) {
            describe_socket(socket, info);
            found = 1;
        }
    }
    for (const struct tcp_connection *c = tcp_first(); c && !found; c = c->next) {
        if (index-- == 0) {
            describe_connection(c, info);
            found = 1;
        }
    }
    net_unlock();
    return found;
}
