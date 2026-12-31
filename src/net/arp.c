#include "net/arp.h"

#include <stdbool.h>

#include "abi/errno.h"
#include "arch/x86_64/timer.h"
#include "lib/string.h"
#include "net/ethernet.h"
#include "net/ip.h"

struct arp_packet {
    struct net16 hardware_type, protocol;
    uint8_t hardware_size, protocol_size;
    struct net16 operation;
    uint8_t sender_hardware[HARDWARE_ADDRESS_SIZE];
    struct net32 sender;
    uint8_t target_hardware[HARDWARE_ADDRESS_SIZE];
    struct net32 target;
};

#define HARDWARE_ETHERNET 1
#define OPERATION_REQUEST 1
#define OPERATION_REPLY   2

#define ENTRIES     32
#define MAX_WAITING 4 /* packets per address */

/* In milliseconds. */
#define RETRY    1000
#define LIFETIME 60000 /* then it is checked whether the address is still the same */
#define ATTEMPTS 3

enum state {
    STATE_FREE,
    STATE_ASKING,   /* nothing is known yet */
    STATE_KNOWN,
    STATE_CHECKING, /* as before, but there should be an answer soon */
};

static struct entry {
    enum state state;
    struct interface *interface;
    uint32_t address;
    uint8_t hardware[HARDWARE_ADDRESS_SIZE];
    uint64_t deadline; /* the timer tick for the next step */
    int attempts;      /* requests since the last answer */
    uint64_t last_used;
    struct packet_queue waiting;
} entries[ENTRIES];

static void send(struct interface *interface, unsigned operation, const uint8_t *ethernet_target,
                 const uint8_t *target_hardware, uint32_t target)
{
    struct packet *packet = packet_create(sizeof(struct arp_packet));
    if (!packet)
        return; /* requests are repeated */
    struct arp_packet *arp = (void *)packet->data;
    arp->hardware_type = make16(HARDWARE_ETHERNET);
    arp->protocol = make16(ETHERNET_TYPE_IP);
    arp->hardware_size = HARDWARE_ADDRESS_SIZE;
    arp->protocol_size = sizeof(struct net32);
    arp->operation = make16(operation);
    memcpy(arp->sender_hardware, interface->hardware_address, HARDWARE_ADDRESS_SIZE);
    arp->sender = make32(interface->settings.address);
    memcpy(arp->target_hardware, target_hardware, HARDWARE_ADDRESS_SIZE);
    arp->target = make32(target);
    ethernet_send(interface, ethernet_target, ETHERNET_TYPE_ARP, packet);
}

static void send_request(struct interface *interface, const uint8_t *ethernet_target,
                         uint32_t target)
{
    static const uint8_t unknown[HARDWARE_ADDRESS_SIZE];
    send(interface, OPERATION_REQUEST, ethernet_target, unknown, target);
}

void arp_announce(struct interface *interface)
{
    send_request(interface, ethernet_broadcast, interface->settings.address);
}

static void free_entry(struct entry *entry)
{
    packet_queue_clear(&entry->waiting);
    entry->state = STATE_FREE;
}

void arp_forget(struct interface *interface)
{
    for (int i = 0; i < ENTRIES; i++) {
        if (entries[i].state != STATE_FREE && entries[i].interface == interface)
            free_entry(&entries[i]);
    }
}

static struct entry *find(const struct interface *interface, uint32_t address)
{
    for (int i = 0; i < ENTRIES; i++) {
        struct entry *entry = &entries[i];
        if (entry->state != STATE_FREE && entry->interface == interface &&
            entry->address == address)
            return entry;
    }
    return NULL;
}

/* Get a free entry, if necessary by forgetting the one that has not been used for longest. */
static struct entry *allocate(void)
{
    struct entry *oldest = &entries[0];
    for (int i = 0; i < ENTRIES; i++) {
        if (entries[i].state == STATE_FREE)
            return &entries[i];
        if (entries[i].last_used < oldest->last_used)
            oldest = &entries[i];
    }
    free_entry(oldest);
    return oldest;
}

static void ask(struct entry *entry)
{
    entry->attempts++;
    entry->deadline = timer_ticks_after(RETRY);
    net_schedule(entry->deadline);
    /* Who is known already need not bother all others. */
    send_request(entry->interface,
                 entry->state == STATE_CHECKING ? entry->hardware : ethernet_broadcast,
                 entry->address);
}

void arp_send(struct interface *interface, uint32_t address, struct packet *packet)
{
    struct entry *entry = find(interface, address);
    if (!entry) {
        entry = allocate();
        entry->state = STATE_ASKING;
        entry->interface = interface;
        entry->address = address;
        entry->attempts = 0;
        ask(entry);
    }
    entry->last_used = timer_ticks();
    if (entry->state != STATE_ASKING) {
        ethernet_send(interface, entry->hardware, ETHERNET_TYPE_IP, packet);
        return;
    }
    if (entry->waiting.count == MAX_WAITING) /* newer ones are more useful */
        packet_free(packet_queue_take(&entry->waiting));
    packet_queue_add(&entry->waiting, packet);
}

static void set_hardware(struct entry *entry, const uint8_t *hardware)
{
    memcpy(entry->hardware, hardware, HARDWARE_ADDRESS_SIZE);
    entry->state = STATE_KNOWN;
    entry->attempts = 0;
    entry->deadline = timer_ticks_after(LIFETIME);
    net_schedule(entry->deadline);
    for (struct packet *packet; (packet = packet_queue_take(&entry->waiting));)
        ethernet_send(entry->interface, entry->hardware, ETHERNET_TYPE_IP, packet);
}

static bool is_valid(const struct arp_packet *arp)
{
    return get16(arp->hardware_type) == HARDWARE_ETHERNET &&
           get16(arp->protocol) == ETHERNET_TYPE_IP &&
           arp->hardware_size == HARDWARE_ADDRESS_SIZE &&
           arp->protocol_size == sizeof(struct net32) &&
           !(arp->sender_hardware[0] & 1); /* that would be a group */
}

void arp_receive(struct interface *interface, struct packet *packet)
{
    const struct arp_packet *arp = (const void *)packet->data;
    uint32_t own = interface->settings.address;
    if (packet->size >= sizeof(*arp) && is_valid(arp) &&
        get16(arp->operation) == OPERATION_REQUEST) {
        interface->heard_requests++;
        interface->heard_sender = get32(arp->sender);
        interface->heard_target = get32(arp->target);
    }
    if (packet->size >= sizeof(*arp) && is_valid(arp) && own != ADDRESS_ANY) {
        uint32_t sender = get32(arp->sender);
        bool for_us = get32(arp->target) == own;
        bool is_request = get16(arp->operation) == OPERATION_REQUEST;
        /* Only what somebody here has asked for is kept, or what will be needed for an answer. */
        struct entry *entry = sender != own ? find(interface, sender) : NULL;
        if (!entry && for_us && is_request && sender != own && ip_is_on_link(interface, sender)) {
            entry = allocate();
            entry->interface = interface;
            entry->address = sender;
            entry->last_used = timer_ticks();
        }
        if (entry)
            set_hardware(entry, arp->sender_hardware);
        if (for_us && is_request)
            send(interface, OPERATION_REPLY, arp->sender_hardware, arp->sender_hardware, sender);
    }
    packet_free(packet);
}

/* Nobody has answered. */
static void give_up(struct entry *entry)
{
    struct packet_queue waiting = entry->waiting;
    entry->waiting = (struct packet_queue){ 0 };
    free_entry(entry);
    for (struct packet *packet; (packet = packet_queue_take(&waiting));) {
        ip_report_lost(packet, -EHOSTUNREACH);
        packet_free(packet);
    }
}

uint64_t arp_run_timers(void)
{
    uint64_t now = timer_ticks(), next = UINT64_MAX;
    for (int i = 0; i < ENTRIES; i++) {
        struct entry *entry = &entries[i];
        if (entry->state != STATE_FREE && entry->deadline <= now) {
            if (entry->attempts == ATTEMPTS) {
                give_up(entry);
            } else if (entry->state == STATE_KNOWN &&
                       now - entry->last_used > LIFETIME * TIMER_HZ / 1000) {
                free_entry(entry); /* nobody needs it any more */
            } else {
                if (entry->state == STATE_KNOWN)
                    entry->state = STATE_CHECKING;
                ask(entry);
            }
        }
        if (entry->state != STATE_FREE && entry->deadline < next)
            next = entry->deadline;
    }
    return next;
}
