#pragma once

#include <stddef.h>
#include <stdint.h>

#include "net/ip.h"

/* Messages about the network itself (ICMP, RFC 792): asking whether a computer is there, and
 * telling that a packet has not arrived. */

#define ICMP_UNREACHABLE          3
#define ICMP_UNREACHABLE_PROTOCOL 2
#define ICMP_UNREACHABLE_PORT     3

/* How much of a lost packet comes back after its IP header. */
#define ICMP_ERROR_DATA 8

struct socket;

/* Take over a packet. */
void icmp_receive(struct packet *packet, const struct ip_info *info);

/* Tell the sender of a packet that nobody wants it. */
void icmp_send_error(const struct ip_info *info, uint8_t type, uint8_t code);

/* Send a message of a socket for SOCKET_PING. Returns 0 or an error. */
int icmp_send_ping(const struct socket *socket, const struct network_address *target,
                   const void *data, size_t size);

/* See ip_report_lost(). `data` is the start of the ICMP message, of ICMP_ERROR_DATA bytes. */
void icmp_report_lost(uint32_t local, uint32_t remote, const uint8_t *data, int error);
