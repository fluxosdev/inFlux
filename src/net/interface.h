#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/network.h"
#include "net/packet.h"

/*
 * Network interfaces, and the thread that does what no program waits for: it takes what has
 * arrived, and does what is due at a certain time. One lock protects everything in src/net, and is
 * needed for all functions there unless noted otherwise. Interrupt handlers cannot take it; they
 * only wake up the thread.
 */

struct interface {
    /* What the driver fills in before it calls interface_add(). */
    char model[32];
    uint8_t hardware_address[HARDWARE_ADDRESS_SIZE];
    size_t burst; /* how many bytes can arrive in a row without any getting lost */
    /* How often to look for packets, in milliseconds, even if there was no interrupt. */
    unsigned check_interval;
    /* In Mbit/s, 0 as long as there is no cable, or SPEED_UNKNOWN. The driver keeps this up to date,
     * and calls interface_connected() when there is a cable again. */
    uint32_t speed;
    /* Send a frame, or on the loopback interface, a packet. Takes it over. Both of these are called
     * with the lock. */
    void (*send)(struct interface *interface, struct packet *packet);
    /* Give everything that has arrived to interface_receive(). */
    void (*receive)(struct interface *interface);
    /* Say in the kernel messages what the card knows about its state, for finding out why nothing
     * arrives. This can be NULL. */
    void (*report)(struct interface *interface);

    /* The rest is for the network code, but a driver counts errors. */
    char name[INTERFACE_NAME_SIZE];
    bool is_loopback;
    uint32_t mtu;
    uint64_t next_check; /* a timer tick */
    struct network_settings settings;
    uint64_t received_packets, received_bytes, sent_packets, sent_bytes, errors;
    /* What others have asked each other. This tells which network it is if we have no address. */
    uint64_t heard_requests;
    uint32_t heard_sender, heard_target; /* the latest one */
    struct interface *next;
};

/* Start networking, with just the loopback interface. */
void net_init(void);

void net_lock(void);
void net_unlock(void);

/* Have the thread look for packets. Needs no lock and can be called by interrupt handlers. */
void net_wake(void);

/* Have the thread run all timers when timer_ticks() reaches `tick`, or before. Needs no lock. */
void net_schedule(uint64_t tick);

/* Add an Ethernet card, which must stay there for ever, and ask for an address for it. Must be
 * called without the lock. */
void interface_add(struct interface *interface);

/* There is a cable now, maybe to another network than before. */
void interface_connected(struct interface *interface);

/* All interfaces, starting with the loopback interface. */
struct interface *interface_first(void);
struct interface *interface_find(const char *name);

/* Take over a packet that has arrived. */
void interface_receive(struct interface *interface, struct packet *packet);

/* Take over a packet to be sent. */
void interface_send(struct interface *interface, struct packet *packet);

/* Use other settings. The mode decides whether DHCP goes on to change them. */
void interface_configure(struct interface *interface, const struct network_settings *settings);

void interface_get_info(const struct interface *interface, struct network_info *info);

/* For tests: decide what happens to each packet on the loopback interface, which can also be
 * changed. If this is NULL, everything arrives. */
enum packet_fate {
    PACKET_ARRIVES,
    PACKET_IS_LOST,
    PACKET_ARRIVES_TWICE,
    PACKET_OVERTAKES, /* all those that are already on their way */
};

extern enum packet_fate (*loopback_filter)(struct packet *packet);
