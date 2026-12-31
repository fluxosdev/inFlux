#pragma once

#include <stdint.h>

/* Networking with version 4 of the Internet Protocol. Addresses are numbers whose highest byte is
 * the first one in the usual notation, so 10.0.2.15 is 0x0A00020F. */

#define ADDRESS_ANY       0x00000000u /* whichever the computer has */
#define ADDRESS_LOOPBACK  0x7F000001u /* the computer itself */
#define ADDRESS_BROADCAST 0xFFFFFFFFu /* all computers on the local network */

/* One end of a connection, or where a message comes from or goes to. */
struct network_address {
    uint32_t address;
    uint32_t port; /* up to 65535 */
};

/* What a socket is for. */
enum socket_type {
    SOCKET_TCP, /* a connection, which carries bytes in both directions */
    SOCKET_UDP, /* single messages, which can get lost or arrive in another order */
    /* Messages that other computers send back. Instead of a port, there is a number that the answer
     * has as well. */
    SOCKET_PING,
};

/* The most that fits into one message. */
#define MAX_MESSAGE 65507

/* The states of a connection, as the standard (RFC 9293) names them. */
enum tcp_state {
    TCP_CLOSED,
    TCP_LISTEN,
    TCP_SYN_SENT,
    TCP_SYN_RECEIVED,
    TCP_ESTABLISHED,
    TCP_FIN_WAIT_1,
    TCP_FIN_WAIT_2,
    TCP_CLOSE_WAIT,
    TCP_CLOSING,
    TCP_LAST_ACK,
    TCP_TIME_WAIT,
};

/* A socket, or a connection that goes on for a while after its socket has been closed. */
struct socket_info {
    enum socket_type type;
    enum tcp_state state; /* only for SOCKET_TCP */
    struct network_address local, remote;
    uint64_t receive_queue; /* bytes that the program has not read yet */
    uint64_t send_queue;    /* bytes that the other side has not confirmed yet */
};

#define INTERFACE_NAME_SIZE 16
#define HARDWARE_ADDRESS_SIZE 6
#define NAME_SERVERS 2

/* Where an interface has its address from. */
enum network_mode {
    NETWORK_OFF,    /* it has none and is not used */
    NETWORK_MANUAL, /* from SYS_NETWORK_CONFIGURE */
    NETWORK_DHCP,   /* from a server, for which it asks all the time until there is an answer */
};

struct network_settings {
    enum network_mode mode;
    uint32_t address; /* ADDRESS_ANY if there is none yet */
    uint32_t mask;    /* which bits are the same for all computers on the local network */
    uint32_t gateway; /* the way to all others, or ADDRESS_ANY */
    uint32_t name_servers[NAME_SERVERS]; /* ADDRESS_ANY for those that do not exist */
};

/* For a card that cannot tell whether there is a cable. */
#define SPEED_UNKNOWN 0xFFFFFFFFu

struct network_info {
    char name[INTERFACE_NAME_SIZE];
    char model[32];
    uint8_t hardware_address[HARDWARE_ADDRESS_SIZE]; /* zeros if it has none */
    struct network_settings settings;
    uint32_t mtu; /* the largest packet */
    uint32_t speed; /* in Mbit/s, 0 without a cable, or SPEED_UNKNOWN */
    uint64_t received_packets, received_bytes;
    uint64_t sent_packets, sent_bytes;
    uint64_t errors; /* packets that got lost or damaged on the way in or out, as far as known */
};
