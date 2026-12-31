#pragma once

#include <stddef.h>
#include <stdint.h>

#include "net/ip.h"

struct socket;

/* Single messages between programs (UDP, RFC 768). */

/* Take over a packet. */
void udp_receive(struct packet *packet, const struct ip_info *info);

/* Send a message, taking over the packet with the data. Returns 0 or an error. */
int udp_send(const struct ip_route *route, const struct network_address *source,
             const struct network_address *target, struct packet *packet);

/* The same for a socket. */
int udp_send_message(const struct socket *socket, const struct network_address *target,
                     const void *data, size_t size);

/* See ip_report_lost(). */
void udp_report_lost(uint32_t local, uint32_t remote, const uint8_t *data, int error);
