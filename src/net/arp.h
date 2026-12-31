#pragma once

#include <stdint.h>

#include "net/interface.h"

/* Finding out which Ethernet address belongs to an IP address (ARP, RFC 826). */

/* Send an IP packet to a computer on the local network. Takes it over. If the address is not known
 * yet, the packet is sent once it is, or gets lost if there is no answer. */
void arp_send(struct interface *interface, uint32_t address, struct packet *packet);

/* Take over an ARP packet. */
void arp_receive(struct interface *interface, struct packet *packet);

/* Tell everybody the address of an interface. */
void arp_announce(struct interface *interface);

/* Forget everything about the network of an interface. */
void arp_forget(struct interface *interface);

/* Do what is due. Returns the timer tick at which to call it again. */
uint64_t arp_run_timers(void);
