#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "net/interface.h"

/* The Internet Protocol, version 4 (RFC 791), with splitting up large packets and putting them
 * together again. Packets for others are not passed on. */

#define IP_ICMP 1
#define IP_TCP  6
#define IP_UDP  17

struct ip_header {
    uint8_t version_size; /* the size counts in units of 4 bytes */
    uint8_t service;
    struct net16 size; /* with the data */
    struct net16 id;
    struct net16 fragment;
    uint8_t hops; /* that the packet may still take */
    uint8_t protocol;
    struct net16 checksum;
    struct net32 source, target;
};

/* What the next layer gets to know about a packet that has arrived. */
struct ip_info {
    struct interface *interface;
    uint32_t source, target;
    uint8_t protocol;
    bool broadcast;
    bool for_us; /* false only while the interface has no address, so this can be from DHCP */
    const struct ip_header *header; /* as it has arrived; the data is right after it */
};

/* The way to a computer. */
struct ip_route {
    struct interface *interface;
    uint32_t next_hop; /* where to send a packet first */
    uint32_t source;   /* our own address, as the other one sees it */
    bool broadcast;
};

/* Returns 0 or -ENETUNREACH. */
int ip_find_route(uint32_t target, struct ip_route *route);

/* Add the header and send a packet, which this takes over. Returns 0, or an error if it cannot be
 * sent. Getting lost on the way is no error. */
int ip_send(const struct ip_route *route, uint32_t source, uint32_t target, uint8_t protocol,
            struct packet *packet);

/* Take over a packet from an interface. */
void ip_receive(struct interface *interface, struct packet *packet);

/* Whether an address belongs to this computer. */
bool ip_is_own(uint32_t address);

/* Whether an address is in the network that an interface is connected to. */
bool ip_is_on_link(const struct interface *interface, uint32_t address);

/* Whether an address means all, or several, computers, so that it cannot be one end of a
 * connection. */
bool ip_is_group(uint32_t address);

/* Tell whoever has sent a packet that it did not arrive. The packet starts with its IP header, of
 * which `packet` can be a part that was sent back. It stays with the caller. */
void ip_report_lost(const struct packet *packet, int error);

/* Do what is due. Returns the timer tick at which to call it again. */
uint64_t ip_run_timers(void);
