#pragma once

#include <stdint.h>

#include "net/interface.h"

/* Getting an address from a server on the local network (DHCP, RFC 2131), and keeping it. */

#define DHCP_CLIENT_PORT 68
#define DHCP_SERVER_PORT 67

/* Give up the address of an interface, and ask for one until there is an answer. */
void dhcp_start(struct interface *interface);

/* The interface may be on another network now. Ask at once whether its address is still right, or
 * for one if it has none. */
void dhcp_check(struct interface *interface);

/* Leave the interface alone from now on. */
void dhcp_stop(struct interface *interface);

/* Take over a message, whose headers have been removed. */
void dhcp_receive(struct interface *interface, struct packet *packet);

/* Do what is due. Returns the timer tick at which to call it again. */
uint64_t dhcp_run_timers(void);
