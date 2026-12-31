#pragma once

#include <stdint.h>

#include "net/interface.h"

#define ETHERNET_MTU 1500

#define ETHERNET_TYPE_IP  0x0800
#define ETHERNET_TYPE_ARP 0x0806

struct ethernet_header {
    uint8_t target[HARDWARE_ADDRESS_SIZE], source[HARDWARE_ADDRESS_SIZE];
    struct net16 type;
};

/* A whole frame, without the checksum, which the card takes care of. */
#define ETHERNET_MIN_FRAME 60 /* shorter ones have to be filled up */
#define ETHERNET_MAX_FRAME (sizeof(struct ethernet_header) + ETHERNET_MTU)

/* The address that everybody listens to. */
extern const uint8_t ethernet_broadcast[HARDWARE_ADDRESS_SIZE];

/* Both take over the packet. */
void ethernet_send(struct interface *interface, const uint8_t *target, uint16_t type,
                   struct packet *packet);
void ethernet_receive(struct interface *interface, struct packet *packet);
