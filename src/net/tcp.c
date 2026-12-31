#include "net/tcp.h"

#include "abi/errno.h"
#include "arch/x86_64/timer.h"
#include "kernel/random.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "net/socket.h"

struct tcp_header {
    struct net16 source, target;
    struct net32 sequence, acknowledgement;
    uint8_t size; /* in the upper half, in units of 4 bytes */
    uint8_t flags;
    struct net16 window, checksum, urgent;
};

#define FLAG_FIN 0x01
#define FLAG_SYN 0x02
#define FLAG_RST 0x04
#define FLAG_PSH 0x08
#define FLAG_ACK 0x10

#define OPTION_END          0
#define OPTION_NOTHING      1
#define OPTION_SEGMENT_SIZE 2

struct segment_size_option {
    uint8_t kind, size;
    struct net16 value;
};

/* Powers of two, so that sequence numbers can wrap. */
#define SEND_SIZE    0x10000u
#define RECEIVE_SIZE 0x10000u

#define MAX_WINDOW 0xFFFFu /* that fits into the header */

#define DEFAULT_SEGMENT_SIZE 536 /* if the other side does not tell */
#define MIN_SEGMENT_SIZE     64
#define HEADERS (sizeof(struct ip_header) + sizeof(struct tcp_header))

#define INITIAL_SEGMENTS 10 /* how many are sent before it is known what the network can take */
#define DUPLICATES       3  /* that mean that something got lost */

/* In milliseconds. */
#define INITIAL_TIMEOUT 1000
#define MIN_TIMEOUT     200
#define MAX_TIMEOUT     60000
#define MAX_DELAY       40  /* for a confirmation, hoping that there will be data to go with it */
#define CHALLENGE_TIME  500 /* between answers to things that should not have been sent */
#define IN_USE          1000 /* since something arrived, for sharing the network card */
#define LINGER_TIME     60000 /* for waiting for late packets, or for the end */

/* How often something is sent again without any answer. */
#define MAX_RETRIES         12
#define MAX_RETRIES_CLOSED  8 /* when no program waits for it */
#define MAX_RETRIES_CONNECT 4

#define NEVER UINT64_MAX

static struct tcp_connection *connections;

/* What has arrived, in a more useful form. */
struct segment {
    struct network_address local, remote;
    uint32_t sequence, acknowledgement;
    uint32_t window;
    uint8_t flags;
    uint32_t segment_size; /* from the option, or the default */
    const uint8_t *data;
    uint32_t size;
};

/* --- Sequence numbers ------------------------------------------------------ */

static bool is_before(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) < 0;
}

static uint32_t smaller(uint32_t a, uint32_t b)
{
    return a < b ? a : b;
}

static uint32_t larger(uint32_t a, uint32_t b)
{
    return a > b ? a : b;
}

/* How many sequence numbers a segment takes up. */
static uint32_t segment_length(const struct segment *segment)
{
    return segment->size + (segment->flags & FLAG_SYN ? 1 : 0) +
           (segment->flags & FLAG_FIN ? 1 : 0);
}

/* Different for every connection and always growing, so that nothing from an earlier connection
 * between the same ports is taken for a part of this one (RFC 6528). */
static uint32_t choose_sequence(const struct network_address *local,
                                const struct network_address *remote)
{
    uint32_t ends[] = { local->address, local->port, remote->address, remote->port };
    return (uint32_t)(random_hash(ends, sizeof(ends)) + timer_ticks() * (250000 / TIMER_HZ));
}

/* --- Timers ---------------------------------------------------------------- */

static void set_timer(uint64_t *timer, uint64_t milliseconds)
{
    *timer = timer_ticks_after(milliseconds);
    net_schedule(*timer);
}

static uint32_t current_timeout(const struct tcp_connection *connection)
{
    uint64_t timeout = (uint64_t)connection->timeout << smaller(connection->backoff, 16);
    return timeout < MAX_TIMEOUT ? (uint32_t)timeout : MAX_TIMEOUT;
}

static void start_retransmit_timer(struct tcp_connection *connection)
{
    set_timer(&connection->retransmit_at, current_timeout(connection));
}

/* Take a new measurement into account (RFC 6298). */
static void update_timeout(struct tcp_connection *connection, uint64_t milliseconds)
{
    uint32_t time = milliseconds < MAX_TIMEOUT ? (uint32_t)milliseconds : MAX_TIMEOUT;
    if (connection->round_trip == 0) {
        connection->round_trip = time * 8;
        connection->variation = time * 2;
    } else {
        uint32_t average = connection->round_trip / 8;
        uint32_t difference = average > time ? average - time : time - average;
        connection->variation += difference - connection->variation / 4;
        connection->round_trip += time - average;
    }
    uint32_t timeout = connection->round_trip / 8 + larger(connection->variation, 1);
    connection->timeout = smaller(larger(timeout, MIN_TIMEOUT), MAX_TIMEOUT);
}

/* --- The list of connections ----------------------------------------------- */

struct tcp_connection *tcp_first(void)
{
    return connections;
}

static struct tcp_connection *find_connection(const struct network_address *local,
                                              const struct network_address *remote)
{
    for (struct tcp_connection *c = connections; c; c = c->next) {
        if (c->state != TCP_CLOSED && c->local.port == local->port &&
            c->remote.port == remote->port && c->local.address == local->address &&
            c->remote.address == remote->address)
            return c;
    }
    return NULL;
}

static void free_buffers(struct tcp_connection *connection)
{
    kfree(connection->send_buffer);
    kfree(connection->receive_buffer);
    connection->send_buffer = NULL;
    connection->receive_buffer = NULL;
}

/* Returns NULL if memory is exhausted. */
static struct tcp_connection *create_connection(const struct network_address *local,
                                                const struct network_address *remote)
{
    struct tcp_connection *connection = kmalloc(sizeof(*connection));
    uint8_t *send_buffer = kmalloc(SEND_SIZE), *receive_buffer = kmalloc(RECEIVE_SIZE);
    if (!connection || !send_buffer || !receive_buffer) {
        kfree(connection);
        kfree(send_buffer);
        kfree(receive_buffer);
        return NULL;
    }
    uint32_t sequence = choose_sequence(local, remote);
    struct ip_route route;
    bool reachable = ip_find_route(remote->address, &route) == 0;
    size_t burst = reachable ? route.interface->burst : MAX_WINDOW;
    *connection = (struct tcp_connection){
        .next = connections,
        .local = *local,
        .remote = *remote,
        .send_buffer = send_buffer,
        .receive_buffer = receive_buffer,
        .first_sequence = sequence,
        .unacknowledged = sequence,
        .send_next = sequence,
        .send_max = sequence,
        .send_end = sequence + 1,
        .recover = sequence,
        .segment_size = DEFAULT_SEGMENT_SIZE,
        .threshold = UINT32_MAX,
        .timeout = INITIAL_TIMEOUT,
        .window_limit = burst < MAX_WINDOW ? (uint32_t)burst : MAX_WINDOW,
        .used_at = timer_ticks(),
        .retransmit_at = NEVER,
        .acknowledge_at = NEVER,
        .close_at = NEVER,
    };
    connections = connection;
    return connection;
}

/* Free a connection if nobody needs it any more. This has to be the last thing that is done with
 * it, because everything before that may close it. */
static void release_if_unused(struct tcp_connection *connection)
{
    if (connection->state != TCP_CLOSED || connection->socket)
        return;
    struct tcp_connection **link = &connections;
    while (*link != connection)
        link = &(*link)->next;
    *link = connection->next;
    free_buffers(connection);
    kfree(connection);
}

static void notify(struct tcp_connection *connection)
{
    if (connection->socket)
        socket_changed(connection->socket);
    else if (connection->listener)
        socket_changed(connection->listener);
}

/* The connection is over. What has arrived can still be read. */
static void end_connection(struct tcp_connection *connection, int error)
{
    connection->state = TCP_CLOSED;
    connection->error = error;
    connection->retransmit_at = NEVER;
    connection->acknowledge_at = NEVER;
    connection->close_at = NEVER;
    connection->acknowledge_now = false;
    notify(connection);
}

/* Both sides are done. But if our last confirmation got lost, the other side needs another one. */
static void enter_time_wait(struct tcp_connection *connection)
{
    connection->state = TCP_TIME_WAIT;
    connection->retransmit_at = NEVER;
    set_timer(&connection->close_at, LINGER_TIME);
    if (!connection->socket)
        free_buffers(connection);
    notify(connection);
}

void tcp_forget_finished(void)
{
    for (struct tcp_connection *c = connections, *next; c; c = next) {
        next = c->next;
        if (c->state == TCP_TIME_WAIT) {
            end_connection(c, 0);
            release_if_unused(c);
        }
    }
}

/* --- Sending segments ------------------------------------------------------ */

static uint32_t max_segment_size(uint32_t remote)
{
    struct ip_route route;
    if (ip_find_route(remote, &route) != 0)
        return DEFAULT_SEGMENT_SIZE;
    return route.interface->mtu - (uint32_t)HEADERS;
}

/* Send a segment, taking over the packet with the data. If it does not arrive, it has to be sent
 * again anyway, so there is no result. */
static void send_segment(const struct network_address *local, const struct network_address *remote,
                         uint32_t sequence, uint32_t acknowledgement, uint8_t flags,
                         uint32_t window, struct packet *packet)
{
    struct ip_route route;
    if (ip_find_route(remote->address, &route) != 0) {
        packet_free(packet);
        return;
    }
    size_t header_size = sizeof(struct tcp_header);
    if (flags & FLAG_SYN) {
        struct segment_size_option *option = packet_add_header(packet, sizeof(*option));
        option->kind = OPTION_SEGMENT_SIZE;
        option->size = sizeof(*option);
        option->value = make16(route.interface->mtu - (unsigned)HEADERS);
        header_size += sizeof(*option);
    }
    struct tcp_header *header = packet_add_header(packet, sizeof(*header));
    *header = (struct tcp_header){
        .source = make16(local->port),
        .target = make16(remote->port),
        .sequence = make32(sequence),
        .acknowledgement = make32(acknowledgement),
        .size = (uint8_t)(header_size / 4 << 4),
        .flags = flags,
        .window = make16(window),
    };
    uint32_t sum = checksum_start(local->address, remote->address, IP_TCP, packet->size);
    header->checksum = make16(checksum_finish(checksum_add(sum, packet->data, packet->size)));
    ip_send(&route, local->address, remote->address, IP_TCP, packet);
}

/* Answer a segment that belongs to no connection. */
static void refuse(const struct segment *segment)
{
    if (segment->flags & FLAG_RST)
        return;
    struct packet *packet = packet_create(0);
    if (!packet)
        return;
    if (segment->flags & FLAG_ACK)
        send_segment(&segment->local, &segment->remote, segment->acknowledgement, 0, FLAG_RST, 0,
                     packet);
    else
        send_segment(&segment->local, &segment->remote, 0,
                     segment->sequence + segment_length(segment), FLAG_RST | FLAG_ACK, 0, packet);
}

/* How much may arrive at once. What the network card can take is shared by all connections that are
 * in use, as otherwise a part of it gets lost when several files are loaded at the same time. */
static uint32_t fair_window(const struct tcp_connection *connection)
{
    if (connection->window_limit == MAX_WINDOW)
        return MAX_WINDOW;
    uint32_t users = 0;
    for (const struct tcp_connection *c = connections; c; c = c->next) {
        uint64_t age = timer_ticks() - c->used_at;
        bool is_in_use = c->state != TCP_CLOSED && !c->fin_received &&
                         c->window_limit < MAX_WINDOW && age * 1000 / TIMER_HZ < IN_USE;
        users += c == connection || is_in_use;
    }
    uint32_t least = smaller(2 * connection->segment_size, connection->window_limit);
    return larger(connection->window_limit / users, least);
}

/* Up to where the other side may send now. This never goes back, and only goes on if that is worth
 * it, so that it does not send lots of tiny pieces. */
static uint32_t next_window_end(const struct tcp_connection *connection)
{
    uint32_t used = (uint32_t)tcp_available(connection);
    uint32_t window = smaller(RECEIVE_SIZE - used, fair_window(connection));
    uint32_t end = connection->receive_next + window, before = connection->window_end;
    if (is_before(before, connection->receive_next))
        before = connection->receive_next;
    uint32_t step = smaller(connection->segment_size, connection->window_limit / 2);
    return is_before(end, before + step) ? before : end;
}

/* Send some of the queue, or only flags. */
static void transmit(struct tcp_connection *connection, uint32_t sequence, uint32_t size,
                     uint8_t flags)
{
    struct packet *packet = packet_create(size);
    if (!packet)
        return;
    uint32_t start = sequence % SEND_SIZE, first = smaller(size, SEND_SIZE - start);
    if (size > 0) {
        memcpy(packet->data, connection->send_buffer + start, first);
        memcpy(packet->data + first, connection->send_buffer, size - first);
    }
    uint32_t window = 0;
    if (flags & FLAG_ACK) {
        connection->window_end = next_window_end(connection);
        window = connection->window_end - connection->receive_next;
        connection->acknowledge_now = false;
        connection->acknowledge_at = NEVER;
    } else if (flags & FLAG_SYN) {
        window = fair_window(connection);
    }
    send_segment(&connection->local, &connection->remote, sequence,
                 flags & FLAG_ACK ? connection->receive_next : 0, flags, window, packet);
}

static void send_syn(struct tcp_connection *connection)
{
    transmit(connection, connection->first_sequence, 0,
             connection->state == TCP_SYN_RECEIVED ? FLAG_SYN | FLAG_ACK : FLAG_SYN);
}

static void start_connecting(struct tcp_connection *connection, enum tcp_state state)
{
    connection->state = state;
    connection->send_next = connection->first_sequence + 1;
    connection->send_max = connection->send_next;
    connection->timing = true;
    connection->timed_sequence = connection->send_next;
    connection->timed_since = timer_ticks();
    send_syn(connection);
    start_retransmit_timer(connection);
}

/* Abort the connection on the other side too. */
static void send_reset(struct tcp_connection *connection)
{
    transmit(connection, connection->send_next, 0, FLAG_RST | FLAG_ACK);
}

/* Answer something that is probably from an earlier connection, or an attack. If it is not, this
 * tells the other side what it has to do. */
static void send_challenge(struct tcp_connection *connection)
{
    uint64_t now = timer_ticks();
    if (connection->last_challenge != 0 &&
        now - connection->last_challenge < CHALLENGE_TIME * TIMER_HZ / 1000)
        return;
    connection->last_challenge = now;
    connection->acknowledge_now = true;
}

/* Whether there may be something in the queue that can be sent. */
static bool can_send(const struct tcp_connection *connection)
{
    switch (connection->state) {
    case TCP_ESTABLISHED:
    case TCP_CLOSE_WAIT:
    case TCP_FIN_WAIT_1:
    case TCP_CLOSING:
    case TCP_LAST_ACK:
        return true;
    default:
        return false;
    }
}

/* What the sequence number will be after everything has been sent. */
static uint32_t final_sequence(const struct tcp_connection *connection)
{
    return connection->send_end + (connection->fin_queued ? 1 : 0);
}

/* Send the start of what has not been confirmed. Returns how many sequence numbers that are. */
static uint32_t transmit_queued(struct tcp_connection *connection, uint32_t sequence, uint32_t max)
{
    uint32_t available = connection->send_end - sequence;
    uint32_t size = smaller(smaller(available, max), connection->segment_size);
    bool last = size == available, fin = last && connection->fin_queued;
    transmit(connection, sequence, size,
             (uint8_t)(FLAG_ACK | (last && size > 0 ? FLAG_PSH : 0) | (fin ? FLAG_FIN : 0)));
    uint32_t end = sequence + size + (fin ? 1 : 0);
    if (is_before(connection->send_max, end))
        connection->send_max = end;
    return end - sequence;
}

/* Send the next segment if this is a good time for it. */
static bool send_next_segment(struct tcp_connection *connection)
{
    if (connection->send_next == final_sequence(connection))
        return false;
    uint32_t available = connection->send_end - connection->send_next;
    uint32_t in_flight = connection->send_next - connection->unacknowledged;
    uint32_t window = smaller(connection->send_window, connection->congestion_window);
    uint32_t room = window > in_flight ? window - in_flight : 0;
    uint32_t size = smaller(smaller(available, room), connection->segment_size);
    if (!(size == available && connection->fin_queued) && size < connection->segment_size) {
        /* Small pieces have to wait until everything before them has been confirmed, or there is
         * more room. Otherwise, they could stay that small for ever. */
        if (size == 0 || (size == available ? in_flight > 0 : size < connection->max_window / 2))
            return false;
    }

    /* What is sent a second time cannot be measured: it would not be known which one arrived. */
    if (!connection->timing && connection->send_next == connection->send_max) {
        connection->timing = true;
        connection->timed_sequence = connection->send_next + 1;
        connection->timed_since = timer_ticks();
    }
    connection->send_next += transmit_queued(connection, connection->send_next, size);
    if (connection->retransmit_at == NEVER || connection->probing) {
        connection->probing = false;
        start_retransmit_timer(connection);
    }
    return true;
}

/* Send whatever can be sent now. */
static void send_pending(struct tcp_connection *connection)
{
    if (can_send(connection)) {
        while (send_next_segment(connection))
            ;
        if (connection->send_next != final_sequence(connection) &&
            connection->send_next == connection->unacknowledged &&
            connection->retransmit_at == NEVER) {
            connection->probing = true;
            start_retransmit_timer(connection);
        }
    }
    if (connection->acknowledge_now)
        transmit(connection, connection->send_next, 0, FLAG_ACK);
}

/* --- Losses ---------------------------------------------------------------- */

/* The threshold after something got lost: half of what was on its way. */
static uint32_t lower_threshold(const struct tcp_connection *connection)
{
    uint32_t in_flight = connection->send_max - connection->unacknowledged;
    return larger(in_flight / 2, 2 * connection->segment_size);
}

static void handle_duplicate(struct tcp_connection *connection)
{
    connection->duplicates++;
    if (connection->recovering) {
        /* Something else has arrived, so there is room for more. */
        connection->congestion_window += connection->segment_size;
    } else if (connection->duplicates == DUPLICATES &&
               !is_before(connection->unacknowledged, connection->recover)) {
        connection->threshold = lower_threshold(connection);
        connection->congestion_window = connection->threshold +
                                        DUPLICATES * connection->segment_size;
        connection->recovering = true;
        connection->recover = connection->send_max;
        connection->timing = false;
        transmit_queued(connection, connection->unacknowledged, UINT32_MAX);
        start_retransmit_timer(connection);
    }
}

/* Some data has been confirmed for the first time. */
static void update_congestion(struct tcp_connection *connection, uint32_t confirmed)
{
    uint32_t segment = connection->segment_size, *window = &connection->congestion_window;
    connection->duplicates = 0;
    if (!connection->recovering) {
        *window += *window < connection->threshold ? smaller(confirmed, segment)
                                                   : larger(segment * segment / *window, 1);
        *window = smaller(*window, 2 * SEND_SIZE);
    } else if (is_before(connection->unacknowledged, connection->recover)) {
        /* The next one got lost as well. */
        *window -= smaller(*window, confirmed);
        *window += segment;
        connection->timing = false;
        if (connection->unacknowledged != final_sequence(connection))
            transmit_queued(connection, connection->unacknowledged, UINT32_MAX);
    } else {
        uint32_t in_flight = connection->send_next - connection->unacknowledged;
        *window = smaller(connection->threshold, larger(in_flight, segment) + segment);
        connection->recovering = false;
    }
}

/* There was no confirmation for too long. Start again from there, slowly. */
static void handle_timeout(struct tcp_connection *connection)
{
    unsigned max = connection->state == TCP_SYN_SENT || connection->state == TCP_SYN_RECEIVED
                       ? MAX_RETRIES_CONNECT
                 : connection->socket ? MAX_RETRIES : MAX_RETRIES_CLOSED;
    connection->retransmit_at = NEVER;
    connection->timing = false;
    if (connection->retries++ == max) {
        end_connection(connection, -ETIMEDOUT);
        return;
    }
    if (connection->state == TCP_SYN_SENT || connection->state == TCP_SYN_RECEIVED) {
        connection->backoff++;
        send_syn(connection);
        start_retransmit_timer(connection);
        return;
    }
    if (connection->probing) {
        connection->backoff++;
        transmit_queued(connection, connection->send_next, larger(connection->send_window, 1));
        start_retransmit_timer(connection);
        return;
    }
    if (connection->backoff++ == 0)
        connection->threshold = lower_threshold(connection);
    connection->congestion_window = connection->segment_size;
    connection->recovering = false;
    connection->recover = connection->send_max;
    connection->duplicates = 0;
    connection->send_next = connection->unacknowledged;
    send_pending(connection);
}

uint64_t tcp_run_timers(void)
{
    uint64_t now = timer_ticks(), next_tick = NEVER;
    for (struct tcp_connection *c = connections, *next; c; c = next) {
        next = c->next;
        if (c->close_at <= now)
            end_connection(c, 0);
        if (c->retransmit_at <= now)
            handle_timeout(c);
        if (c->acknowledge_at <= now) {
            c->acknowledge_now = true;
            send_pending(c);
        }
        const uint64_t timers[] = { c->close_at, c->retransmit_at, c->acknowledge_at };
        for (size_t i = 0; i < sizeof(timers) / sizeof(timers[0]); i++) {
            if (timers[i] < next_tick)
                next_tick = timers[i];
        }
        release_if_unused(c);
    }
    return next_tick;
}

/* --- Connecting ------------------------------------------------------------ */

int tcp_connect(struct socket *socket)
{
    if (find_connection(&socket->local, &socket->remote))
        return -EADDRINUSE;
    struct tcp_connection *connection = create_connection(&socket->local, &socket->remote);
    if (!connection)
        return -ENOMEM;
    connection->socket = socket;
    socket->connection = connection;
    start_connecting(connection, TCP_SYN_SENT);
    return 0;
}

/* Learn from the first segment of the other side. */
static void take_syn(struct tcp_connection *connection, const struct segment *segment)
{
    connection->receive_next = segment->sequence + 1;
    connection->read_next = connection->receive_next;
    connection->window_end = connection->receive_next;
    connection->send_window = segment->window;
    connection->max_window = segment->window;
    connection->window_sequence = segment->sequence;
    connection->window_acknowledgement = segment->acknowledgement;
    connection->segment_size = smaller(segment->segment_size,
                                       max_segment_size(connection->remote.address));
    connection->congestion_window = INITIAL_SEGMENTS * connection->segment_size;
}

/* Our SYN has been confirmed. */
static void establish(struct tcp_connection *connection)
{
    connection->unacknowledged = connection->first_sequence + 1;
    connection->state = TCP_ESTABLISHED;
    connection->retransmit_at = NEVER;
    connection->backoff = 0;
    connection->retries = 0;
    if (connection->timing)
        update_timeout(connection, (timer_ticks() - connection->timed_since) * 1000 / TIMER_HZ);
    connection->timing = false;
    notify(connection);
}

static void receive_while_connecting(struct tcp_connection *connection,
                                     const struct segment *segment)
{
    bool confirms = segment->flags & FLAG_ACK;
    if (confirms && segment->acknowledgement != connection->first_sequence + 1) {
        refuse(segment);
        return;
    }
    if (segment->flags & FLAG_RST) {
        if (confirms)
            end_connection(connection, -ECONNREFUSED);
        return;
    }
    if (!(segment->flags & FLAG_SYN))
        return;
    take_syn(connection, segment);
    if (confirms) {
        establish(connection);
        connection->acknowledge_now = true;
        send_pending(connection);
    } else {
        /* Both sides connect to each other at the same time. */
        connection->state = TCP_SYN_RECEIVED;
        send_syn(connection);
    }
}

/* --- Listening ------------------------------------------------------------- */

static struct socket *find_listener(const struct network_address *local)
{
    struct socket *found = NULL;
    for (struct socket *socket = socket_first(); socket; socket = socket->next) {
        if (!socket->listening || socket->local.port != local->port)
            continue;
        if (socket->local.address == local->address)
            return socket;
        if (socket->local.address == ADDRESS_ANY)
            found = socket;
    }
    return found;
}

/* Make sure that there is room for one more. Those that do not go on connecting must not keep
 * others out. */
static bool make_room(const struct socket *listener)
{
    unsigned count = 0;
    struct tcp_connection *oldest = NULL; /* new ones are added at the start of the list */
    for (struct tcp_connection *c = connections; c; c = c->next) {
        if (c->listener != listener || c->state == TCP_CLOSED)
            continue;
        count++;
        if (c->state == TCP_SYN_RECEIVED)
            oldest = c;
    }
    if (count < listener->backlog)
        return true;
    if (!oldest)
        return false;
    end_connection(oldest, -ECONNRESET);
    release_if_unused(oldest);
    return true;
}

static void receive_while_listening(struct socket *listener, const struct segment *segment)
{
    if (segment->flags & FLAG_RST)
        return;
    if (segment->flags & FLAG_ACK) {
        refuse(segment);
        return;
    }
    if (!(segment->flags & FLAG_SYN) || !make_room(listener))
        return;
    struct tcp_connection *connection = create_connection(&segment->local, &segment->remote);
    if (!connection)
        return;
    connection->listener = listener;
    take_syn(connection, segment);
    start_connecting(connection, TCP_SYN_RECEIVED);
}

/* The connection that has waited for longest is the last one in the list. */
static struct tcp_connection *find_acceptable(const struct socket *listener)
{
    struct tcp_connection *found = NULL;
    for (struct tcp_connection *c = connections; c; c = c->next) {
        if (c->listener == listener && c->state != TCP_SYN_RECEIVED && c->state != TCP_CLOSED)
            found = c;
    }
    return found;
}

bool tcp_can_accept(const struct socket *listener)
{
    return find_acceptable(listener);
}

struct tcp_connection *tcp_accept(struct socket *listener)
{
    struct tcp_connection *connection = find_acceptable(listener);
    if (connection)
        connection->listener = NULL;
    return connection;
}

void tcp_stop_listening(struct socket *listener)
{
    for (struct tcp_connection *c = connections, *next; c; c = next) {
        next = c->next;
        if (c->listener != listener)
            continue;
        c->listener = NULL;
        send_reset(c);
        end_connection(c, -ECONNRESET);
        release_if_unused(c);
    }
}

/* --- Receiving ------------------------------------------------------------- */

/* Whether a segment has something that is expected now, or at least could be. */
static bool is_acceptable(const struct tcp_connection *connection, const struct segment *segment)
{
    uint32_t length = segment_length(segment);
    if (is_before(connection->window_end, segment->sequence))
        return false;
    return length == 0 ? !is_before(segment->sequence, connection->receive_next)
                       : is_before(connection->receive_next, segment->sequence + length);
}

/* The other side has confirmed everything before a sequence number for the first time. */
static void take_confirmation(struct tcp_connection *connection, uint32_t acknowledgement)
{
    uint32_t confirmed = acknowledgement - connection->unacknowledged;
    connection->unacknowledged = acknowledgement;
    if (is_before(connection->send_next, acknowledgement))
        connection->send_next = acknowledgement;
    if (connection->timing && !is_before(acknowledgement, connection->timed_sequence)) {
        update_timeout(connection, (timer_ticks() - connection->timed_since) * 1000 / TIMER_HZ);
        connection->timing = false;
    }
    connection->backoff = 0;
    connection->probing = false;
    if (connection->send_next == acknowledgement)
        connection->retransmit_at = NEVER;
    else
        start_retransmit_timer(connection);
    update_congestion(connection, confirmed);
    notify(connection);
}

static void update_window(struct tcp_connection *connection, const struct segment *segment)
{
    /* Not if this is older than the last one. */
    if (is_before(segment->sequence, connection->window_sequence) ||
        (segment->sequence == connection->window_sequence &&
         is_before(segment->acknowledgement, connection->window_acknowledgement)))
        return;
    connection->window_sequence = segment->sequence;
    connection->window_acknowledgement = segment->acknowledgement;
    if (connection->probing && segment->window > connection->send_window) {
        connection->probing = false;
        connection->backoff = 0;
        connection->retransmit_at = NEVER;
    }
    connection->send_window = segment->window;
    connection->max_window = larger(connection->max_window, segment->window);
}

/* Returns whether the rest of the segment is to be used. */
static bool receive_confirmation(struct tcp_connection *connection, const struct segment *segment)
{
    uint32_t acknowledgement = segment->acknowledgement;
    if (is_before(connection->send_max, acknowledgement) ||
        is_before(acknowledgement, connection->unacknowledged - connection->max_window)) {
        send_challenge(connection); /* it cannot have received that */
        return false;
    }
    if (is_before(acknowledgement, connection->unacknowledged))
        return true;
    connection->retries = 0;
    if (acknowledgement != connection->unacknowledged)
        take_confirmation(connection, acknowledgement);
    else if (segment_length(segment) == 0 && segment->window == connection->send_window &&
             connection->send_next != connection->unacknowledged)
        handle_duplicate(connection);
    update_window(connection, segment);

    if (!connection->fin_queued || connection->unacknowledged != final_sequence(connection))
        return true;
    /* The other side knows that we are done. */
    if (connection->state == TCP_FIN_WAIT_1) {
        connection->state = TCP_FIN_WAIT_2;
        if (!connection->socket)
            set_timer(&connection->close_at, LINGER_TIME);
    } else if (connection->state == TCP_CLOSING) {
        enter_time_wait(connection);
    } else if (connection->state == TCP_LAST_ACK) {
        end_connection(connection, 0);
        return false;
    }
    return true;
}

/* Remember that some data after a gap has arrived. Returns false if there are too many gaps. */
static bool add_range(struct tcp_connection *connection, uint32_t start, uint32_t end)
{
    struct tcp_range *ranges = connection->ranges;
    unsigned count = connection->range_count, first = 0;
    while (first < count && is_before(ranges[first].end, start))
        first++;
    unsigned after = first; /* those in between become one with the new one */
    for (; after < count && !is_before(end, ranges[after].start); after++) {
        if (is_before(ranges[after].start, start))
            start = ranges[after].start;
        if (is_before(end, ranges[after].end))
            end = ranges[after].end;
    }
    if (after == first && count == TCP_MAX_RANGES)
        return false;
    memmove(&ranges[first + 1], &ranges[after], (count - after) * sizeof(ranges[0]));
    ranges[first] = (struct tcp_range){ start, end };
    connection->range_count = count - (after - first) + 1;
    return true;
}

static void store(struct tcp_connection *connection, uint32_t sequence, const uint8_t *data,
                  uint32_t size)
{
    uint32_t start = sequence % RECEIVE_SIZE, first = smaller(size, RECEIVE_SIZE - start);
    memcpy(connection->receive_buffer + start, data, first);
    memcpy(connection->receive_buffer, data + first, size - first);
}

/* Go on to the end of what has arrived without a gap. */
static void advance(struct tcp_connection *connection, uint32_t end)
{
    struct tcp_range *ranges = connection->ranges;
    connection->receive_next = end;
    unsigned used = 0;
    while (used < connection->range_count && !is_before(end, ranges[used].start)) {
        if (is_before(connection->receive_next, ranges[used].end))
            connection->receive_next = ranges[used].end;
        end = connection->receive_next;
        used++;
    }
    connection->range_count -= used;
    memmove(ranges, ranges + used, connection->range_count * sizeof(ranges[0]));
}

/* Take the part of the data that is new and that there is room for. */
static void receive_data(struct tcp_connection *connection, const struct segment *segment)
{
    uint32_t sequence = segment->sequence, size = segment->size;
    const uint8_t *data = segment->data;
    if (is_before(sequence, connection->receive_next)) {
        uint32_t known = smaller(connection->receive_next - sequence, size);
        sequence += known;
        data += known;
        size -= known;
        connection->acknowledge_now = true;
    }
    if (is_before(connection->window_end, sequence + size)) {
        size = is_before(sequence, connection->window_end) ? connection->window_end - sequence : 0;
        connection->acknowledge_now = true;
    }
    if (size == 0)
        return;
    connection->used_at = timer_ticks();
    if (sequence != connection->receive_next) {
        connection->acknowledge_now = true; /* so that the other side notices the gap */
        if (add_range(connection, sequence, sequence + size))
            store(connection, sequence, data, size);
        return;
    }
    /* Every second segment is confirmed at once, and when a gap is closed. */
    if (connection->range_count > 0 || connection->acknowledge_at != NEVER)
        connection->acknowledge_now = true;
    else
        set_timer(&connection->acknowledge_at, MAX_DELAY);
    store(connection, sequence, data, size);
    advance(connection, sequence + size);
    notify(connection);
}

/* The other side has sent everything, and all of it has arrived. */
static void receive_end(struct tcp_connection *connection)
{
    connection->receive_next++;
    if (is_before(connection->window_end, connection->receive_next))
        connection->window_end = connection->receive_next;
    connection->fin_received = true;
    connection->acknowledge_now = true;
    if (connection->state == TCP_ESTABLISHED)
        connection->state = TCP_CLOSE_WAIT;
    else if (connection->state == TCP_FIN_WAIT_1)
        connection->state = TCP_CLOSING;
    else if (connection->state == TCP_FIN_WAIT_2)
        enter_time_wait(connection);
    notify(connection);
}

static void receive_contents(struct tcp_connection *connection, const struct segment *segment)
{
    if (connection->state != TCP_ESTABLISHED && connection->state != TCP_FIN_WAIT_1 &&
        connection->state != TCP_FIN_WAIT_2)
        return;
    uint32_t end = segment->sequence + segment->size;
    if (segment->size > 0 && !connection->socket && !connection->listener &&
        is_before(connection->receive_next, end)) {
        send_reset(connection); /* nobody is there to read it */
        end_connection(connection, -ECONNRESET);
        return;
    }
    if (segment->size > 0)
        receive_data(connection, segment);
    if (segment->flags & FLAG_FIN && !is_before(connection->window_end, end)) {
        connection->fin_known = true;
        connection->fin_sequence = end;
        connection->acknowledge_now = true;
    }
    if (connection->fin_known && connection->receive_next == connection->fin_sequence)
        receive_end(connection);
}

/* Handle a segment for a connection for which both sides have sent a SYN. */
static void receive_segment(struct tcp_connection *connection, const struct segment *segment)
{
    uint8_t flags = segment->flags;
    if (!is_acceptable(connection, segment)) {
        if (flags & FLAG_RST)
            return;
        if (connection->state == TCP_SYN_RECEIVED && (flags & (FLAG_SYN | FLAG_ACK)) == FLAG_SYN)
            send_syn(connection); /* the first one got lost */
        else if (segment_length(segment) == 0)
            send_challenge(connection);
        else
            connection->acknowledge_now = true; /* our confirmation got lost */
        if (connection->state == TCP_TIME_WAIT && flags & FLAG_FIN)
            set_timer(&connection->close_at, LINGER_TIME);
        return;
    }
    if (flags & FLAG_RST) {
        /* Only somebody who can see the connection knows the exact number (RFC 5961). */
        if (segment->sequence != connection->receive_next)
            send_challenge(connection);
        else if (connection->state != TCP_TIME_WAIT)
            end_connection(connection, connection->state == TCP_SYN_RECEIVED ? -ECONNREFUSED
                                                                             : -ECONNRESET);
        return;
    }
    if (flags & FLAG_SYN) {
        send_challenge(connection);
        return;
    }
    if (!(flags & FLAG_ACK))
        return;
    if (connection->state == TCP_SYN_RECEIVED) {
        if (segment->acknowledgement != connection->first_sequence + 1) {
            refuse(segment);
            return;
        }
        establish(connection);
    }
    if (receive_confirmation(connection, segment))
        receive_contents(connection, segment);
}

/* Look for the one option that matters. */
static uint32_t find_segment_size(const uint8_t *options, size_t size)
{
    while (size > 0 && options[0] != OPTION_END) {
        size_t length = options[0] == OPTION_NOTHING ? 1 : size >= 2 ? options[1] : 0;
        if (length == 0 || length > size || (length == 1 && options[0] != OPTION_NOTHING))
            break;
        if (options[0] == OPTION_SEGMENT_SIZE && length == sizeof(struct segment_size_option)) {
            struct segment_size_option option;
            memcpy(&option, options, sizeof(option));
            return larger(get16(option.value), MIN_SEGMENT_SIZE);
        }
        options += length;
        size -= length;
    }
    return DEFAULT_SEGMENT_SIZE;
}

/* Returns false if the packet is damaged. */
static bool parse(const struct packet *packet, const struct ip_info *info, struct segment *segment)
{
    const struct tcp_header *header = (const void *)packet->data;
    if (packet->size < sizeof(*header))
        return false;
    size_t header_size = (size_t)(header->size >> 4) * 4;
    uint32_t sum = checksum_start(info->source, info->target, IP_TCP, packet->size);
    if (header_size < sizeof(*header) || header_size > packet->size ||
        checksum_finish(checksum_add(sum, packet->data, packet->size)) != 0)
        return false;
    *segment = (struct segment){
        .local = { info->target, get16(header->target) },
        .remote = { info->source, get16(header->source) },
        .sequence = get32(header->sequence),
        .acknowledgement = get32(header->acknowledgement),
        .window = get16(header->window),
        .flags = header->flags,
        .segment_size = find_segment_size(packet->data + sizeof(*header),
                                          header_size - sizeof(*header)),
        .data = packet->data + header_size,
        .size = (uint32_t)(packet->size - header_size),
    };
    return true;
}

void tcp_receive(struct packet *packet, const struct ip_info *info)
{
    struct segment segment;
    if (info->broadcast || !info->for_us || !parse(packet, info, &segment)) {
        packet_free(packet);
        return;
    }
    struct tcp_connection *connection = find_connection(&segment.local, &segment.remote);
    struct socket *listener = find_listener(&segment.local);
    if (connection && connection->state == TCP_TIME_WAIT && listener &&
        (segment.flags & (FLAG_SYN | FLAG_ACK | FLAG_RST)) == FLAG_SYN &&
        is_before(connection->receive_next, segment.sequence)) {
        /* A new connection between the same ports. */
        end_connection(connection, 0);
        release_if_unused(connection);
        connection = NULL;
    }

    if (!connection && listener) {
        receive_while_listening(listener, &segment);
    } else if (!connection) {
        refuse(&segment);
    } else {
        if (connection->state == TCP_SYN_SENT)
            receive_while_connecting(connection, &segment);
        else
            receive_segment(connection, &segment);
        send_pending(connection);
        release_if_unused(connection);
    }
    packet_free(packet);
}

void tcp_report_lost(uint32_t local, uint32_t remote, const uint8_t *data, int error)
{
    struct {
        struct net16 source, target;
        struct net32 sequence;
    } start;
    memcpy(&start, data, sizeof(start));
    struct network_address source = { local, get16(start.source) };
    struct network_address target = { remote, get16(start.target) };
    struct tcp_connection *connection = find_connection(&source, &target);
    /* Later on, it may just be a problem that goes away, and anybody could claim this. */
    if (connection && connection->state == TCP_SYN_SENT &&
        get32(start.sequence) == connection->first_sequence) {
        end_connection(connection, error);
        release_if_unused(connection);
    }
}

/* --- What programs do ------------------------------------------------------ */

size_t tcp_available(const struct tcp_connection *connection)
{
    return connection->receive_next - connection->read_next - (connection->fin_received ? 1 : 0);
}

bool tcp_is_at_end(const struct tcp_connection *connection)
{
    return connection->fin_received || connection->state == TCP_CLOSED;
}

int64_t tcp_write(struct tcp_connection *connection, const void *data, size_t count)
{
    if (connection->error)
        return connection->error;
    if (connection->fin_queued ||
        (connection->state != TCP_ESTABLISHED && connection->state != TCP_CLOSE_WAIT))
        return -EPIPE;
    uint32_t used = connection->send_end - connection->unacknowledged;
    uint32_t size = count < SEND_SIZE - used ? (uint32_t)count : SEND_SIZE - used;
    uint32_t start = connection->send_end % SEND_SIZE, first = smaller(size, SEND_SIZE - start);
    memcpy(connection->send_buffer + start, data, first);
    memcpy(connection->send_buffer, (const uint8_t *)data + first, size - first);
    connection->send_end += size;
    send_pending(connection);
    return size;
}

size_t tcp_read(struct tcp_connection *connection, void *buffer, size_t count)
{
    size_t available = tcp_available(connection);
    uint32_t size = (uint32_t)(count < available ? count : available);
    if (size == 0)
        return 0;
    uint32_t start = connection->read_next % RECEIVE_SIZE;
    uint32_t first = smaller(size, RECEIVE_SIZE - start);
    memcpy(buffer, connection->receive_buffer + start, first);
    memcpy((uint8_t *)buffer + first, connection->receive_buffer, size - first);
    connection->read_next += size;

    /* Tell the other side when there is a good deal more room than it knows of. If less than a
     * whole segment is left, it may not send anything until then. */
    bool may_send = !connection->fin_received && connection->state != TCP_CLOSED;
    uint32_t step = smaller(2 * connection->segment_size, fair_window(connection) / 2);
    if (may_send && !is_before(next_window_end(connection), connection->window_end + step)) {
        connection->acknowledge_now = true;
        send_pending(connection);
    }
    return size;
}

void tcp_finish_sending(struct tcp_connection *connection)
{
    if (connection->state == TCP_ESTABLISHED)
        connection->state = TCP_FIN_WAIT_1;
    else if (connection->state == TCP_CLOSE_WAIT)
        connection->state = TCP_LAST_ACK;
    else
        return;
    connection->fin_queued = true;
    send_pending(connection);
}

void tcp_close(struct tcp_connection *connection)
{
    connection->socket = NULL;
    if (connection->state == TCP_SYN_SENT) {
        end_connection(connection, 0);
    } else if (connection->state == TCP_SYN_RECEIVED ||
               (connection->state != TCP_CLOSED && tcp_available(connection) > 0)) {
        /* The other side has to know that not everything it has sent was read. */
        send_reset(connection);
        end_connection(connection, 0);
    } else if (connection->state == TCP_FIN_WAIT_2) {
        set_timer(&connection->close_at, LINGER_TIME);
    } else if (connection->state == TCP_TIME_WAIT) {
        free_buffers(connection);
    } else {
        tcp_finish_sending(connection);
    }
    release_if_unused(connection);
}
