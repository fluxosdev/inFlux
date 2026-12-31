#include "net/icmp.h"

#include "abi/errno.h"
#include "arch/x86_64/timer.h"
#include "lib/string.h"
#include "net/socket.h"

struct icmp_header {
    uint8_t type, code;
    struct net16 checksum;
    struct net16 id, sequence; /* only for the first two types; for errors, these are 0 */
};

_Static_assert(sizeof(struct icmp_header) == ICMP_ERROR_DATA, "all of it has to come back");

#define TYPE_ECHO_REPLY    0
#define TYPE_ECHO_REQUEST  8
#define TYPE_TIME_EXCEEDED 11

#define MAX_ERRORS 100 /* that are sent per second */

/* Fill in the checksum and send a message. */
static int send(const struct ip_route *route, uint32_t source, uint32_t target,
                struct packet *packet)
{
    struct icmp_header *header = (void *)packet->data;
    header->checksum = make16(0);
    header->checksum = make16(checksum_finish(checksum_add(0, packet->data, packet->size)));
    return ip_send(route, source, target, IP_ICMP, packet);
}

/* Answers and errors must not become a flood just because the packets that cause them are one. */
static bool may_send_error(void)
{
    static uint64_t second;
    static unsigned sent;
    uint64_t now = timer_ticks() / TIMER_HZ;
    if (now != second)
        sent = 0;
    second = now;
    return sent++ < MAX_ERRORS;
}

void icmp_send_error(const struct ip_info *info, uint8_t type, uint8_t code)
{
    struct ip_route route;
    size_t header_size = (size_t)(info->header->version_size & 0x0F) * 4;
    size_t available = get16(info->header->size) - header_size;
    if (info->broadcast || !info->for_us || available < ICMP_ERROR_DATA || !may_send_error() ||
        ip_find_route(info->source, &route) != 0)
        return;
    size_t size = header_size + ICMP_ERROR_DATA;
    struct packet *packet = packet_create(sizeof(struct icmp_header) + size);
    if (!packet)
        return;
    *(struct icmp_header *)packet->data = (struct icmp_header){ .type = type, .code = code };
    memcpy(packet->data + sizeof(struct icmp_header), info->header, size);
    send(&route, info->target, info->source, packet);
}

static void answer(struct packet *packet, const struct ip_info *info)
{
    struct ip_route route;
    if (info->broadcast || ip_find_route(info->source, &route) != 0) {
        packet_free(packet);
        return;
    }
    ((struct icmp_header *)packet->data)->type = TYPE_ECHO_REPLY;
    send(&route, info->target, info->source, packet);
}

/* The socket that has asked something. */
static struct socket *find_socket(uint32_t local, uint16_t id)
{
    for (struct socket *socket = socket_first(); socket; socket = socket->next) {
        if (socket->type == SOCKET_PING && socket->local.port == id &&
            (socket->local.address == ADDRESS_ANY || socket->local.address == local))
            return socket;
    }
    return NULL;
}

/* A part of a packet of ours has come back. */
static void handle_error(struct packet *packet, uint8_t type, uint8_t code)
{
    static const int errors[] = { ENETUNREACH, EHOSTUNREACH, ECONNREFUSED, ECONNREFUSED };
    int error = type == ICMP_UNREACHABLE && code < sizeof(errors) / sizeof(errors[0])
                    ? errors[code] : EHOSTUNREACH;
    if (ip_is_own(packet->size >= sizeof(struct ip_header)
                      ? get32(((const struct ip_header *)packet->data)->source) : ADDRESS_ANY))
        ip_report_lost(packet, -error);
}

void icmp_receive(struct packet *packet, const struct ip_info *info)
{
    const struct icmp_header *header = (const void *)packet->data;
    if (!info->for_us || packet->size < sizeof(*header) ||
        checksum_finish(checksum_add(0, packet->data, packet->size)) != 0) {
        packet_free(packet);
        return;
    }
    uint8_t type = header->type, code = header->code;
    uint16_t id = get16(header->id), sequence = get16(header->sequence);
    if (type == TYPE_ECHO_REQUEST) {
        answer(packet, info);
        return;
    }
    packet_remove_header(packet, sizeof(*header));
    struct socket *socket = type == TYPE_ECHO_REPLY ? find_socket(info->target, id) : NULL;
    if (socket) {
        socket_add_message(socket, packet, &(struct network_address){ info->source, sequence });
        return;
    }
    if (type == ICMP_UNREACHABLE || type == TYPE_TIME_EXCEEDED)
        handle_error(packet, type, code);
    packet_free(packet);
}

int icmp_send_ping(const struct socket *socket, const struct network_address *target,
                   const void *data, size_t size)
{
    struct ip_route route;
    int error = ip_find_route(target->address, &route);
    if (error)
        return error;
    struct packet *packet = packet_create(sizeof(struct icmp_header) + size);
    if (!packet)
        return -ENOMEM;
    *(struct icmp_header *)packet->data = (struct icmp_header){
        .type = TYPE_ECHO_REQUEST,
        .id = make16(socket->local.port),
        .sequence = make16(target->port),
    };
    memcpy(packet->data + sizeof(struct icmp_header), data, size);
    uint32_t source = socket->local.address != ADDRESS_ANY ? socket->local.address : route.source;
    return send(&route, source, target->address, packet);
}

void icmp_report_lost(uint32_t local, uint32_t remote, const uint8_t *data, int error)
{
    (void)remote;
    const struct icmp_header *header = (const void *)data;
    struct socket *socket = header->type == TYPE_ECHO_REQUEST
                                ? find_socket(local, get16(header->id)) : NULL;
    if (socket)
        socket_set_error(socket, error);
}
