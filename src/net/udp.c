#include "net/udp.h"

#include <stdbool.h>

#include "abi/errno.h"
#include "lib/string.h"
#include "net/dhcp.h"
#include "net/icmp.h"
#include "net/socket.h"

struct udp_header {
    struct net16 source, target;
    struct net16 size; /* with this header */
    struct net16 checksum; /* or 0 if there is none */
};

/* Find who gets a message. The more a socket has decided on, the better it fits. */
static struct socket *find_socket(uint32_t local, uint16_t port, bool broadcast,
                                  const struct network_address *remote)
{
    struct socket *best = NULL;
    int best_score = -1;
    for (struct socket *socket = socket_first(); socket; socket = socket->next) {
        if (socket->type != SOCKET_UDP || socket->local.port != port)
            continue;
        if (socket->local.address != ADDRESS_ANY && socket->local.address != local && !broadcast)
            continue;
        if (socket->connected && (socket->remote.address != remote->address ||
                                  socket->remote.port != remote->port))
            continue;
        int score = (socket->connected ? 2 : 0) + (socket->local.address != ADDRESS_ANY ? 1 : 0);
        if (score > best_score) {
            best = socket;
            best_score = score;
        }
    }
    return best;
}

void udp_receive(struct packet *packet, const struct ip_info *info)
{
    const struct udp_header *header = (const void *)packet->data;
    size_t size = packet->size >= sizeof(*header) ? get16(header->size) : 0;
    if (size < sizeof(*header) || size > packet->size) {
        packet_free(packet);
        return;
    }
    packet->size = size;
    if (get16(header->checksum) != 0 &&
        checksum_finish(checksum_add(checksum_start(info->source, info->target, IP_UDP, size),
                                     packet->data, size)) != 0) {
        packet_free(packet);
        return;
    }

    struct network_address source = { info->source, get16(header->source) };
    uint16_t port = get16(header->target);
    packet_remove_header(packet, sizeof(*header));
    if (port == DHCP_CLIENT_PORT && info->interface->settings.mode == NETWORK_DHCP) {
        dhcp_receive(info->interface, packet);
        return;
    }
    struct socket *socket = info->for_us
                                ? find_socket(info->target, port, info->broadcast, &source) : NULL;
    if (socket) {
        socket_add_message(socket, packet, &source);
        return;
    }
    icmp_send_error(info, ICMP_UNREACHABLE, ICMP_UNREACHABLE_PORT);
    packet_free(packet);
}

int udp_send(const struct ip_route *route, const struct network_address *source,
             const struct network_address *target, struct packet *packet)
{
    struct udp_header *header = packet_add_header(packet, sizeof(*header));
    size_t size = packet->size;
    if (size > UINT16_MAX) {
        packet_free(packet);
        return -EMSGSIZE;
    }
    header->source = make16(source->port);
    header->target = make16(target->port);
    header->size = make16((unsigned)size);
    header->checksum = make16(0);
    uint32_t sum = checksum_start(source->address, target->address, IP_UDP, size);
    uint16_t checksum = checksum_finish(checksum_add(sum, packet->data, size));
    header->checksum = make16(checksum ? checksum : 0xFFFF); /* which counts as the same */
    return ip_send(route, source->address, target->address, IP_UDP, packet);
}

int udp_send_message(const struct socket *socket, const struct network_address *target,
                     const void *data, size_t size)
{
    struct ip_route route;
    int error = ip_find_route(target->address, &route);
    if (error)
        return error;
    struct packet *packet = packet_create(size);
    if (!packet)
        return -ENOMEM;
    memcpy(packet->data, data, size);
    struct network_address source = socket->local;
    if (source.address == ADDRESS_ANY)
        source.address = route.source;
    return udp_send(&route, &source, target, packet);
}

void udp_report_lost(uint32_t local, uint32_t remote, const uint8_t *data, int error)
{
    const struct udp_header *header = (const void *)data;
    struct network_address target = { remote, get16(header->target) };
    struct socket *socket = find_socket(local, get16(header->source), false, &target);
    /* Others may send to many computers, and would not know which one this is about. */
    if (socket && socket->connected)
        socket_set_error(socket, error);
}
