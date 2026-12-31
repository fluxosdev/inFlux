#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/network.h"
#include "net/ip.h"

struct socket;

/*
 * Connections (TCP, RFC 9293). What gets lost is sent again, and what arrives in the wrong order is
 * sorted. How much is sent at once depends on what the other side has room for, and on how much
 * gets lost on the way (RFC 5681 and 6582).
 */

#define TCP_MAX_RANGES 16

/* Data between two sequence numbers, without the second one. */
struct tcp_range {
    uint32_t start, end;
};

/*
 * Every byte has a sequence number, and so do the start and the end of a connection (SYN and FIN).
 * They wrap, so they can only be compared by their difference. A byte is in the buffers at its
 * sequence number, modulo their size.
 */
struct tcp_connection {
    struct tcp_connection *next;
    enum tcp_state state;
    struct network_address local, remote;
    struct socket *socket;   /* NULL if the program has closed it, or not accepted it yet */
    struct socket *listener; /* who can accept it, until that has happened */
    int error;               /* why it is closed, or 0 */

    /* Sending. */
    uint8_t *send_buffer;
    uint32_t first_sequence;  /* of the SYN */
    uint32_t unacknowledged;  /* the first one that the other side has not confirmed */
    uint32_t send_next;       /* what to send next; goes back if something got lost */
    uint32_t send_max;        /* what has never been sent yet */
    uint32_t send_end;        /* the end of the data in the buffer */
    bool fin_queued;          /* the end of the connection comes after that */
    uint32_t segment_size;    /* the largest that both sides can handle */
    uint32_t send_window;     /* how much the other side has room for */
    uint32_t max_window;      /* the largest that this has ever been */
    uint32_t window_sequence, window_acknowledgement; /* of the segment it is from */

    /* How much the network can take. */
    uint32_t congestion_window, threshold;
    unsigned duplicates; /* confirmations in a row that confirm nothing new */
    bool recovering;     /* from a loss, until everything up to `recover` is confirmed */
    uint32_t recover;

    /* How long it takes, in milliseconds. */
    bool timing; /* measuring when `timed_sequence` gets confirmed */
    uint32_t timed_sequence;
    uint64_t timed_since;
    uint32_t round_trip, variation; /* times 8 and 4; 0 if there is no measurement yet */
    uint32_t timeout;
    unsigned backoff; /* how often the timeout has been doubled */
    unsigned retries; /* since the other side was last heard from */
    bool probing;     /* there is no room on the other side, and it has to be asked again */

    /* Receiving. */
    uint8_t *receive_buffer;
    uint32_t read_next;    /* what the program reads next */
    uint32_t receive_next; /* what has to arrive next */
    uint32_t window_end;   /* up to where the other side may send */
    uint32_t window_limit;
    uint64_t used_at; /* when data has arrived for the last time, or when it was created */
    struct tcp_range ranges[TCP_MAX_RANGES]; /* what has already arrived after a gap, sorted */
    unsigned range_count;
    bool fin_known, fin_received; /* where the end is, and that it has been reached */
    uint32_t fin_sequence;
    bool acknowledge_now;
    uint64_t last_challenge; /* a timer tick */

    /* Timer ticks at which something has to be done, or UINT64_MAX. */
    uint64_t retransmit_at, acknowledge_at, close_at;
};

/* Take over a packet. */
void tcp_receive(struct packet *packet, const struct ip_info *info);

/* See ip_report_lost(). */
void tcp_report_lost(uint32_t local, uint32_t remote, const uint8_t *data, int error);

/* Do what is due. Returns the timer tick at which to call it again. */
uint64_t tcp_run_timers(void);

/* All connections, in no order. */
struct tcp_connection *tcp_first(void);

/* Start to connect a socket, which has its addresses. */
int tcp_connect(struct socket *socket);

/* Take the connection that has waited for longest. Returns NULL if there is none. */
struct tcp_connection *tcp_accept(struct socket *listener);

/* Whether tcp_accept() would return one. */
bool tcp_can_accept(const struct socket *listener);

/* Abort all connections that a socket has not accepted. */
void tcp_stop_listening(struct socket *listener);

/* Put data in the queue, or take it out. These do not wait, so they can return less than asked for,
 * or 0. */
int64_t tcp_write(struct tcp_connection *connection, const void *data, size_t count);
size_t tcp_read(struct tcp_connection *connection, void *buffer, size_t count);

/* How much there is to read, and whether nothing more will arrive after that. */
size_t tcp_available(const struct tcp_connection *connection);
bool tcp_is_at_end(const struct tcp_connection *connection);

/* Send no more after what is in the queue. */
void tcp_finish_sending(struct tcp_connection *connection);

/* The program does not need the connection any more. What it has written is still sent. */
void tcp_close(struct tcp_connection *connection);

/* Forget connections that are over, and only kept in case that late packets arrive. This is for
 * when memory or ports run out, or for tests. */
void tcp_forget_finished(void);
