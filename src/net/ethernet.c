#include "net/ethernet.h"

#include "lib/string.h"
#include "net/arp.h"
#include "net/ip.h"

const uint8_t ethernet_broadcast[HARDWARE_ADDRESS_SIZE] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

void ethernet_send(struct interface *interface, const uint8_t *target, uint16_t type,
                   struct packet *packet)
{
    struct ethernet_header *header = packet_add_header(packet, sizeof(*header));
    memcpy(header->target, target, HARDWARE_ADDRESS_SIZE);
    memcpy(header->source, interface->hardware_address, HARDWARE_ADDRESS_SIZE);
    header->type = make16(type);
    interface_send(interface, packet);
}

void ethernet_receive(struct interface *interface, struct packet *packet)
{
    const struct ethernet_header *header = (const void *)packet->data;
    /* The card should only let through what is for us. */
    if (packet->size < sizeof(*header) ||
        (memcmp(header->target, interface->hardware_address, HARDWARE_ADDRESS_SIZE) != 0 &&
         memcmp(header->target, ethernet_broadcast, HARDWARE_ADDRESS_SIZE) != 0)) {
        packet_free(packet);
        return;
    }
    uint16_t type = get16(header->type);
    packet_remove_header(packet, sizeof(*header));
    if (type == ETHERNET_TYPE_IP)
        ip_receive(interface, packet);
    else if (type == ETHERNET_TYPE_ARP)
        arp_receive(interface, packet);
    else
        packet_free(packet);
}
