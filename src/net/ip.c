#include "net/ip.h"

#include "abi/errno.h"
#include "arch/x86_64/timer.h"
#include "kernel/random.h"
#include "lib/string.h"
#include "net/arp.h"
#include "net/ethernet.h"
#include "net/icmp.h"
#include "net/tcp.h"
#include "net/udp.h"

#define VERSION   4
#define MAX_HOPS  64
#define MAX_SIZE  65535 /* of a packet with its header */

#define FRAGMENT_MORE   0x2000 /* this is not the last one */
#define FRAGMENT_OFFSET 0x1FFF /* in units of 8 bytes */

#define LOOPBACK_MASK 0xFF000000u
#define GROUP_START   0xE0000000u /* multicast, and above that, reserved */

/* --- Addresses ------------------------------------------------------------- */

static bool is_loopback(uint32_t address)
{
    return (address & LOOPBACK_MASK) == (ADDRESS_LOOPBACK & LOOPBACK_MASK);
}

bool ip_is_on_link(const struct interface *interface, uint32_t address)
{
    const struct network_settings *settings = &interface->settings;
    return settings->address != ADDRESS_ANY &&
           (address & settings->mask) == (settings->address & settings->mask);
}

/* Whether an address means all computers in the network of an interface. In networks of two there is
 * no such address. */
static bool is_broadcast(const struct interface *interface, uint32_t address)
{
    uint32_t others = ~interface->settings.mask;
    return address == ADDRESS_BROADCAST ||
           (!interface->is_loopback && others > 1 && ip_is_on_link(interface, address) &&
            (address & others) == others);
}

bool ip_is_own(uint32_t address)
{
    if (is_loopback(address))
        return true;
    for (struct interface *i = interface_first(); i; i = i->next) {
        if (address != ADDRESS_ANY && i->settings.address == address)
            return true;
    }
    return false;
}

bool ip_is_group(uint32_t address)
{
    if (address >= GROUP_START)
        return true;
    for (struct interface *i = interface_first(); i; i = i->next) {
        if (is_broadcast(i, address))
            return true;
    }
    return false;
}

/* --- Sending --------------------------------------------------------------- */

int ip_find_route(uint32_t target, struct ip_route *route)
{
    if (target == ADDRESS_ANY)
        return -ENETUNREACH;
    if (ip_is_own(target)) {
        *route = (struct ip_route){
            .interface = interface_first(),
            .next_hop = target,
            .source = is_loopback(target) ? ADDRESS_LOOPBACK : target,
        };
        return 0;
    }

    /* The smallest network that the target is in, or else the first way to all others. */
    struct interface *best = NULL;
    for (struct interface *i = interface_first()->next; i; i = i->next) {
        if ((ip_is_on_link(i, target) || (target == ADDRESS_BROADCAST && i->settings.address)) &&
            (!best || i->settings.mask > best->settings.mask))
            best = i;
    }
    uint32_t next_hop = target;
    for (struct interface *i = interface_first()->next; i && !best; i = i->next) {
        if (i->settings.address != ADDRESS_ANY && i->settings.gateway != ADDRESS_ANY) {
            best = i;
            next_hop = i->settings.gateway;
        }
    }
    if (!best || (target >= GROUP_START && target != ADDRESS_BROADCAST))
        return -ENETUNREACH;
    *route = (struct ip_route){
        .interface = best,
        .next_hop = next_hop,
        .source = best->settings.address,
        .broadcast = is_broadcast(best, target),
    };
    return 0;
}

/* Send a packet that has its header. */
static void send_packet(const struct ip_route *route, struct packet *packet)
{
    struct interface *interface = route->interface;
    if (interface->is_loopback)
        interface_send(interface, packet);
    else if (route->broadcast)
        ethernet_send(interface, ethernet_broadcast, ETHERNET_TYPE_IP, packet);
    else
        arp_send(interface, route->next_hop, packet);
}

static void add_header(struct packet *packet, const struct ip_header *template, unsigned fragment)
{
    struct ip_header *header = packet_add_header(packet, sizeof(*header));
    *header = *template;
    header->size = make16((unsigned)packet->size);
    header->fragment = make16(fragment);
    header->checksum = make16(checksum_finish(checksum_add(0, header, sizeof(*header))));
}

/* Send a packet in several parts. If memory is exhausted, the rest gets lost. */
static void send_fragments(const struct ip_route *route, const struct ip_header *template,
                           const struct packet *packet)
{
    size_t max = (route->interface->mtu - sizeof(*template)) & ~7ul;
    for (size_t offset = 0; offset < packet->size; offset += max) {
        size_t size = packet->size - offset < max ? packet->size - offset : max;
        struct packet *part = packet_create(size);
        if (!part)
            return;
        memcpy(part->data, packet->data + offset, size);
        bool more = offset + size < packet->size;
        add_header(part, template, (unsigned)(offset / 8) | (more ? FRAGMENT_MORE : 0));
        send_packet(route, part);
    }
}

int ip_send(const struct ip_route *route, uint32_t source, uint32_t target, uint8_t protocol,
            struct packet *packet)
{
    struct ip_header template = {
        .version_size = VERSION << 4 | sizeof(template) / 4,
        .id = make16(random_number() & 0xFFFF),
        .hops = MAX_HOPS,
        .protocol = protocol,
        .source = make32(source),
        .target = make32(target),
    };
    if (packet->size > MAX_SIZE - sizeof(template)) {
        packet_free(packet);
        return -EMSGSIZE;
    }
    if (packet->size + sizeof(template) <= route->interface->mtu) {
        add_header(packet, &template, 0);
        send_packet(route, packet);
    } else {
        send_fragments(route, &template, packet);
        packet_free(packet);
    }
    return 0;
}

/* --- Putting fragments together -------------------------------------------- */

#define MAX_REASSEMBLIES 8   /* at the same time */
#define MAX_FRAGMENTS    160 /* of one packet */
#define REASSEMBLY_TIME  15000 /* milliseconds */

static struct reassembly {
    struct packet *first; /* with their headers, sorted by offset; NULL if this is not in use */
    unsigned count;
    size_t data_size;  /* of all together */
    size_t total_size; /* 0 as long as the last one is missing */
    uint64_t deadline; /* a timer tick */
} reassemblies[MAX_REASSEMBLIES];

static const struct ip_header *header_of(const struct packet *packet)
{
    return (const void *)packet->data;
}

static size_t header_size(const struct ip_header *header)
{
    return (size_t)(header->version_size & 0x0F) * 4;
}

static size_t fragment_start(const struct packet *packet)
{
    return (size_t)(get16(header_of(packet)->fragment) & FRAGMENT_OFFSET) * 8;
}

static size_t fragment_size(const struct packet *packet)
{
    return packet->size - header_size(header_of(packet));
}

static bool has_more(const struct packet *packet)
{
    return get16(header_of(packet)->fragment) & FRAGMENT_MORE;
}

static void free_reassembly(struct reassembly *reassembly)
{
    for (struct packet *packet = reassembly->first, *next; packet; packet = next) {
        next = packet->next;
        packet_free(packet);
    }
    *reassembly = (struct reassembly){ 0 };
}

static bool same_packet(const struct ip_header *a, const struct ip_header *b)
{
    return get16(a->id) == get16(b->id) && a->protocol == b->protocol &&
           get32(a->source) == get32(b->source) && get32(a->target) == get32(b->target);
}

/* Find what a fragment belongs to. If that is something new, it can take the place of the oldest
 * one, which probably has lost something. */
static struct reassembly *find_reassembly(const struct packet *packet)
{
    struct reassembly *unused = NULL, *oldest = &reassemblies[0];
    for (int i = 0; i < MAX_REASSEMBLIES; i++) {
        struct reassembly *reassembly = &reassemblies[i];
        if (!reassembly->first)
            unused = reassembly;
        else if (same_packet(header_of(reassembly->first), header_of(packet)))
            return reassembly;
        else if (reassembly->deadline < oldest->deadline)
            oldest = reassembly;
    }
    if (!unused) {
        free_reassembly(oldest);
        unused = oldest;
    }
    unused->deadline = timer_ticks_after(REASSEMBLY_TIME);
    net_schedule(unused->deadline);
    return unused;
}

/* Put a fragment in its place. Returns false if it does not fit to the others. */
static bool insert_fragment(struct reassembly *reassembly, struct packet *packet)
{
    size_t start = fragment_start(packet), end = start + fragment_size(packet);
    struct packet **link = &reassembly->first, *previous = NULL;
    while (*link && fragment_start(*link) < start) {
        previous = *link;
        link = &previous->next;
    }
    const struct packet *next = *link;
    if (reassembly->count == MAX_FRAGMENTS ||
        (previous && fragment_start(previous) + fragment_size(previous) > start) ||
        (next && end > fragment_start(next)) || (!has_more(packet) && next) ||
        (reassembly->total_size > 0 && end > reassembly->total_size))
        return false;
    packet->next = *link;
    *link = packet;
    reassembly->count++;
    reassembly->data_size += end - start;
    if (!has_more(packet))
        reassembly->total_size = end;
    return true;
}

/* Copy all parts into a new packet, which has the header of the first one. */
static struct packet *join(const struct reassembly *reassembly)
{
    size_t header = header_size(header_of(reassembly->first));
    struct packet *result = packet_create(header + reassembly->total_size);
    if (!result)
        return NULL;
    memcpy(result->data, reassembly->first->data, header);
    for (const struct packet *part = reassembly->first; part; part = part->next)
        memcpy(result->data + header + fragment_start(part),
               part->data + header_size(header_of(part)), fragment_size(part));
    return result;
}

/* Take over a fragment. Returns the whole packet if this was the last one that was missing. */
static struct packet *add_fragment(struct packet *packet)
{
    size_t start = fragment_start(packet), size = fragment_size(packet);
    if (size == 0 || (has_more(packet) && size % 8 != 0) ||
        start + size > MAX_SIZE - sizeof(struct ip_header)) {
        packet_free(packet);
        return NULL;
    }
    struct reassembly *reassembly = find_reassembly(packet);
    for (const struct packet *other = reassembly->first; other; other = other->next) {
        if (fragment_start(other) == start && fragment_size(other) == size) {
            packet_free(packet); /* it has arrived twice */
            return NULL;
        }
    }
    if (!insert_fragment(reassembly, packet)) {
        /* Somebody tries to confuse us, so none of it can be trusted. */
        packet_free(packet);
        free_reassembly(reassembly);
        return NULL;
    }
    if (reassembly->data_size != reassembly->total_size)
        return NULL;
    struct packet *result = join(reassembly);
    free_reassembly(reassembly);
    return result;
}

uint64_t ip_run_timers(void)
{
    uint64_t now = timer_ticks(), next = UINT64_MAX;
    for (int i = 0; i < MAX_REASSEMBLIES; i++) {
        struct reassembly *reassembly = &reassemblies[i];
        if (reassembly->first && reassembly->deadline <= now)
            free_reassembly(reassembly);
        if (reassembly->first && reassembly->deadline < next)
            next = reassembly->deadline;
    }
    return next;
}

/* --- Receiving ------------------------------------------------------------- */

/* Check the header, and remove what may come after the packet. */
static bool check_header(struct packet *packet)
{
    const struct ip_header *header = header_of(packet);
    if (packet->size < sizeof(*header) || header->version_size >> 4 != VERSION)
        return false;
    size_t size = header_size(header), total = get16(header->size);
    if (size < sizeof(*header) || total < size || total > packet->size ||
        checksum_finish(checksum_add(0, header, size)) != 0)
        return false;
    packet->size = total;
    return true;
}

/* Whether a packet is for us, and can come from where it claims to be from. Fills in `info`. */
static bool check_addresses(struct interface *interface, const struct packet *packet,
                            struct ip_info *info)
{
    const struct ip_header *header = header_of(packet);
    uint32_t source = get32(header->source), target = get32(header->target);
    bool broadcast = !interface->is_loopback && is_broadcast(interface, target);
    *info = (struct ip_info){
        .interface = interface,
        .source = source,
        .target = target,
        .protocol = header->protocol,
        .broadcast = broadcast,
        .for_us = broadcast || ip_is_own(target),
    };
    if (interface->is_loopback)
        return info->for_us;
    if (is_loopback(source) || is_loopback(target) || ip_is_own(source) || ip_is_group(source))
        return false;
    return info->for_us ||
           (interface->settings.address == ADDRESS_ANY && header->protocol == IP_UDP);
}

void ip_receive(struct interface *interface, struct packet *packet)
{
    struct ip_info info;
    if (!check_header(packet) || !check_addresses(interface, packet, &info)) {
        packet_free(packet);
        return;
    }
    if (get16(header_of(packet)->fragment) & (FRAGMENT_MORE | FRAGMENT_OFFSET)) {
        packet = add_fragment(packet);
        if (!packet)
            return;
    }

    info.header = header_of(packet);
    packet_remove_header(packet, header_size(info.header));
    if (info.protocol == IP_UDP) {
        udp_receive(packet, &info);
    } else if (info.protocol == IP_TCP) {
        tcp_receive(packet, &info);
    } else if (info.protocol == IP_ICMP) {
        icmp_receive(packet, &info);
    } else {
        icmp_send_error(&info, ICMP_UNREACHABLE, ICMP_UNREACHABLE_PROTOCOL);
        packet_free(packet);
    }
}

void ip_report_lost(const struct packet *packet, int error)
{
    const struct ip_header *header = header_of(packet);
    if (packet->size < sizeof(*header) || header_size(header) < sizeof(*header) ||
        packet->size < header_size(header) + ICMP_ERROR_DATA ||
        get16(header->fragment) & FRAGMENT_OFFSET)
        return;
    const uint8_t *data = packet->data + header_size(header);
    uint32_t local = get32(header->source), remote = get32(header->target);
    if (header->protocol == IP_UDP)
        udp_report_lost(local, remote, data, error);
    else if (header->protocol == IP_TCP)
        tcp_report_lost(local, remote, data, error);
    else if (header->protocol == IP_ICMP)
        icmp_report_lost(local, remote, data, error);
}
