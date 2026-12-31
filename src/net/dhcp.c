#include "net/dhcp.h"

#include <stdbool.h>
#include <stddef.h>

#include "arch/x86_64/timer.h"
#include "kernel/random.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "net/ip.h"
#include "net/udp.h"

struct message {
    uint8_t operation, hardware_type, hardware_size, hops;
    struct net32 transaction;
    struct net16 seconds; /* for how long we have been asking */
    struct net16 flags;
    struct net32 client;   /* our address, if we have one */
    struct net32 offered;  /* what the server gives us */
    struct net32 server, relay;
    uint8_t hardware_address[16];
    uint8_t unused[192];
    struct net32 cookie;
    uint8_t options[];
};

#define OPERATION_REQUEST 1
#define OPERATION_REPLY   2
#define HARDWARE_ETHERNET 1
#define FLAG_BROADCAST    0x8000 /* the answer should go to everybody */
#define COOKIE            0x63825363u

/* Each option has a kind, a size, and so many bytes, except for these two. */
#define OPTION_PADDING 0
#define OPTION_END     255

#define OPTION_MASK         1
#define OPTION_ROUTER       3
#define OPTION_NAME_SERVERS 6
#define OPTION_ADDRESS      50
#define OPTION_LEASE_TIME   51
#define OPTION_TYPE         53
#define OPTION_SERVER       54
#define OPTION_PARAMETERS   55 /* what we want to know */
#define OPTION_RENEW_TIME   58
#define OPTION_REBIND_TIME  59
#define OPTION_CLIENT       61 /* who we are */

#define TYPE_DISCOVER 1
#define TYPE_OFFER    2
#define TYPE_REQUEST  3
#define TYPE_ACCEPT   5
#define TYPE_REFUSE   6

#define OPTIONS_SIZE 64 /* so that the whole message has the 300 bytes that some servers want */

/* In seconds. */
#define FIRST_RETRY    2 /* doubles each time */
#define MAX_RETRY      64
#define MIN_RENEWAL    60
#define DEFAULT_LEASE  3600

#define MAX_REQUESTS  4 /* then it starts from the beginning */
#define MANY_ATTEMPTS 3 /* without an answer; then we say so */

enum state {
    STATE_STOPPED,
    STATE_SEARCHING,  /* for a server */
    STATE_REQUESTING, /* the address that a server has offered */
    STATE_BOUND,
    STATE_RENEWING,   /* asking the server whether we can keep the address */
    STATE_REBINDING,  /* asking all servers */
};

struct client {
    struct client *next;
    struct interface *interface;
    enum state state;
    uint32_t transaction;
    uint32_t address, server;
    unsigned attempts;
    uint64_t asking_since; /* a timer tick */
    uint16_t seconds;      /* how long that was ago in the last message */
    bool broadcast;   /* whether to ask for an answer to everybody */
    unsigned ignored; /* how many messages did not fit to what we have asked */
    uint64_t deadline; /* the timer tick for the next step */
    uint64_t renew_at, rebind_at, expires_at;
};

static struct client *clients;

/* What a message of a server says. */
struct answer {
    uint8_t type;
    uint32_t address, server;
    struct network_settings settings;
    uint32_t lease_time, renew_time, rebind_time; /* in seconds, 0 if it does not say */
};

static uint64_t after_seconds(uint64_t seconds)
{
    return timer_ticks_after(seconds * 1000);
}

static void set_deadline(struct client *client, uint64_t tick)
{
    client->deadline = tick;
    net_schedule(tick);
}

static struct client *find_client(const struct interface *interface)
{
    struct client *client = clients;
    while (client && client->interface != interface)
        client = client->next;
    return client;
}

/* --- Sending --------------------------------------------------------------- */

static uint8_t *add_option(uint8_t *end, uint8_t kind, const void *data, uint8_t size)
{
    *end++ = kind;
    *end++ = size;
    memcpy(end, data, size);
    return end + size;
}

static uint8_t *add_address_option(uint8_t *end, uint8_t kind, uint32_t address)
{
    struct net32 value = make32(address);
    return add_option(end, kind, &value, sizeof(value));
}

static void send(struct client *client, uint8_t type)
{
    static const uint8_t parameters[] = {
        OPTION_MASK, OPTION_ROUTER, OPTION_NAME_SERVERS, OPTION_LEASE_TIME, OPTION_RENEW_TIME,
        OPTION_REBIND_TIME,
    };
    struct packet *packet = packet_create(sizeof(struct message) + OPTIONS_SIZE);
    if (!packet)
        return; /* this is repeated anyway */
    memset(packet->data, 0, packet->size);
    bool has_address = client->state == STATE_RENEWING || client->state == STATE_REBINDING;
    struct message *message = (void *)packet->data;
    message->operation = OPERATION_REQUEST;
    message->hardware_type = HARDWARE_ETHERNET;
    message->hardware_size = HARDWARE_ADDRESS_SIZE;
    message->transaction = make32(client->transaction);
    /* Some networks only pass a message on if the server nearby seems to be silent. When asking for
     * what a server has offered, this has to be the same as before. */
    uint64_t seconds = (timer_ticks() - client->asking_since) / TIMER_HZ;
    if (client->state != STATE_REQUESTING)
        client->seconds = seconds < UINT16_MAX ? (uint16_t)seconds : UINT16_MAX;
    message->seconds = make16(client->seconds);
    message->flags = make16(client->broadcast && !has_address ? FLAG_BROADCAST : 0);
    message->client = make32(has_address ? client->address : ADDRESS_ANY);
    memcpy(message->hardware_address, client->interface->hardware_address, HARDWARE_ADDRESS_SIZE);
    message->cookie = make32(COOKIE);

    uint8_t *end = add_option(message->options, OPTION_TYPE, &type, sizeof(type));
    /* Most systems call themselves by the hardware address, so a server that knows this computer
     * from another one takes us for the same. */
    uint8_t identifier[1 + HARDWARE_ADDRESS_SIZE] = { HARDWARE_ETHERNET };
    memcpy(identifier + 1, client->interface->hardware_address, HARDWARE_ADDRESS_SIZE);
    end = add_option(end, OPTION_CLIENT, identifier, sizeof(identifier));
    end = add_option(end, OPTION_PARAMETERS, parameters, sizeof(parameters));
    if (client->state == STATE_REQUESTING) {
        end = add_address_option(end, OPTION_ADDRESS, client->address);
        end = add_address_option(end, OPTION_SERVER, client->server);
    }
    *end = OPTION_END;

    struct network_address source = { has_address ? client->address : ADDRESS_ANY,
                                      DHCP_CLIENT_PORT };
    struct network_address target = { ADDRESS_BROADCAST, DHCP_SERVER_PORT };
    struct ip_route route = { .interface = client->interface, .broadcast = true };
    if (client->state == STATE_RENEWING) {
        target.address = client->server;
        if (ip_find_route(client->server, &route) != 0) {
            packet_free(packet);
            return;
        }
    }
    udp_send(&route, &source, &target, packet);
}

/* --- States ---------------------------------------------------------------- */

/* Say how far we have got, as there are many possible reasons for having no address. */
static void report_silence(const struct client *client)
{
    struct interface *interface = client->interface;
    uint32_t server = client->server;
    if (interface->speed == 0)
        kprintf("net: %s has no connection, so it cannot ask for an address\n", interface->name);
    else if (client->state == STATE_SEARCHING)
        kprintf("net: %s gets no answer from a DHCP server\n", interface->name);
    else
        kprintf("net: %s was offered an address by %u.%u.%u.%u, but gets no answer any more\n",
                interface->name, server >> 24, server >> 16 & 0xFF, server >> 8 & 0xFF,
                server & 0xFF);
    kprintf("net: %s has sent %lu packets and received %lu, with %u useless ones for DHCP\n",
            interface->name, interface->sent_packets, interface->received_packets,
            client->ignored);
    uint32_t from = interface->heard_sender, to = interface->heard_target;
    if (interface->heard_requests > 0)
        kprintf("net: %s has heard %lu ARP requests, the last one from %u.%u.%u.%u for "
                "%u.%u.%u.%u\n", interface->name, interface->heard_requests, from >> 24,
                from >> 16 & 0xFF, from >> 8 & 0xFF, from & 0xFF, to >> 24, to >> 16 & 0xFF,
                to >> 8 & 0xFF, to & 0xFF);
    if (interface->report)
        interface->report(interface);
}

/* Send what fits to the state, and do so again if there is no answer. */
static void ask(struct client *client)
{
    bool has_address = client->state == STATE_RENEWING || client->state == STATE_REBINDING;
    if (client->attempts == MANY_ATTEMPTS && !has_address)
        report_silence(client);
    /* Some servers only know one way to answer, and stay silent if asked for the other one. */
    if (client->attempts > 0)
        client->broadcast = !client->broadcast;
    uint64_t delay = client->attempts < 5 ? FIRST_RETRY << client->attempts : MAX_RETRY;
    client->attempts++;
    send(client, client->state == STATE_SEARCHING ? TYPE_DISCOVER : TYPE_REQUEST);
    uint64_t retry = after_seconds(delay);
    /* While we have an address, what comes next has its own time. */
    if (client->state == STATE_RENEWING && client->rebind_at < retry)
        retry = client->rebind_at;
    if (client->state == STATE_REBINDING && client->expires_at < retry)
        retry = client->expires_at;
    set_deadline(client, retry);
}

static void enter(struct client *client, enum state state)
{
    if (state != STATE_REQUESTING) { /* that one goes on with the same transaction */
        client->transaction = random_number();
        client->asking_since = timer_ticks();
    }
    client->state = state;
    client->attempts = 0;
    ask(client);
}

/* Start from the beginning, without an address. */
static void search(struct client *client)
{
    interface_configure(client->interface, &(struct network_settings){ .mode = NETWORK_DHCP });
    client->broadcast = false;
    client->ignored = 0;
    enter(client, STATE_SEARCHING);
}

void dhcp_start(struct interface *interface)
{
    struct client *client = find_client(interface);
    if (!client) {
        client = kmalloc(sizeof(*client));
        if (!client) {
            kprintf("net: out of memory, so %s gets no address\n", interface->name);
            return;
        }
        *client = (struct client){ .next = clients, .interface = interface };
        clients = client;
    }
    search(client);
}

void dhcp_check(struct interface *interface)
{
    struct client *client = find_client(interface);
    if (!client || client->state == STATE_STOPPED)
        return;
    if (client->state == STATE_SEARCHING || client->state == STATE_REQUESTING)
        search(client);
    else
        enter(client, STATE_REBINDING); /* all servers, as it may be a different one */
}

void dhcp_stop(struct interface *interface)
{
    struct client *client = find_client(interface);
    if (client)
        client->state = STATE_STOPPED;
}

static void bind(struct client *client, const struct answer *answer)
{
    uint64_t lease = answer->lease_time > 0 ? answer->lease_time : DEFAULT_LEASE;
    if (lease < MIN_RENEWAL)
        lease = MIN_RENEWAL;
    uint64_t renew = answer->renew_time, rebind = answer->rebind_time;
    if (rebind == 0 || rebind >= lease)
        rebind = lease * 7 / 8;
    if (renew == 0 || renew >= rebind)
        renew = lease / 2;
    client->renew_at = after_seconds(renew);
    client->rebind_at = after_seconds(rebind);
    client->expires_at = after_seconds(lease);
    client->state = STATE_BOUND;
    set_deadline(client, client->renew_at);

    if (answer->address != client->interface->settings.address)
        kprintf("net: %s has the address %u.%u.%u.%u\n", client->interface->name,
                answer->address >> 24, answer->address >> 16 & 0xFF, answer->address >> 8 & 0xFF,
                answer->address & 0xFF);
    client->address = answer->address;
    interface_configure(client->interface, &answer->settings);
}

uint64_t dhcp_run_timers(void)
{
    uint64_t now = timer_ticks(), next = UINT64_MAX;
    for (struct client *client = clients; client; client = client->next) {
        if (client->state == STATE_STOPPED)
            continue;
        if (client->deadline <= now) {
            if (client->state == STATE_BOUND)
                enter(client, STATE_RENEWING);
            else if (client->state == STATE_RENEWING && client->rebind_at <= now)
                enter(client, STATE_REBINDING);
            else if ((client->state == STATE_REBINDING && client->expires_at <= now) ||
                     (client->state == STATE_REQUESTING && client->attempts == MAX_REQUESTS))
                search(client);
            else
                ask(client);
        }
        if (client->deadline < next)
            next = client->deadline;
    }
    return next;
}

/* --- Receiving ------------------------------------------------------------- */

/* Get a number from an option, or 0 if it is too short. */
static uint32_t get_value(const uint8_t *data, size_t size, size_t index)
{
    struct net32 value;
    if (size < (index + 1) * sizeof(value))
        return 0;
    memcpy(&value, data + index * sizeof(value), sizeof(value));
    return get32(value);
}

static void parse_option(uint8_t kind, const uint8_t *data, size_t size, struct answer *answer)
{
    switch (kind) {
    case OPTION_TYPE:
        answer->type = size > 0 ? data[0] : 0;
        break;
    case OPTION_MASK:
        answer->settings.mask = get_value(data, size, 0);
        break;
    case OPTION_ROUTER:
        answer->settings.gateway = get_value(data, size, 0);
        break;
    case OPTION_NAME_SERVERS:
        for (size_t i = 0; i < NAME_SERVERS; i++)
            answer->settings.name_servers[i] = get_value(data, size, i);
        break;
    case OPTION_SERVER:
        answer->server = get_value(data, size, 0);
        break;
    case OPTION_LEASE_TIME:
        answer->lease_time = get_value(data, size, 0);
        break;
    case OPTION_RENEW_TIME:
        answer->renew_time = get_value(data, size, 0);
        break;
    case OPTION_REBIND_TIME:
        answer->rebind_time = get_value(data, size, 0);
        break;
    default:
        break;
    }
}

/* Whether the bits of a mask are all at the start. */
static bool is_mask(uint32_t mask)
{
    return mask != 0 && (~mask & (~mask + 1)) == 0;
}

/* The mask that goes with an address if the server does not say. */
static uint32_t default_mask(uint32_t address)
{
    return address >> 31 == 0 ? 0xFF000000 : address >> 30 == 2 ? 0xFFFF0000 : 0xFFFFFF00;
}

/* Returns false if this is not an answer to what the client has asked. */
static bool parse(const struct client *client, const struct packet *packet, struct answer *answer)
{
    const struct message *message = (const void *)packet->data;
    if (packet->size < sizeof(*message) || message->operation != OPERATION_REPLY ||
        get32(message->transaction) != client->transaction ||
        get32(message->cookie) != COOKIE ||
        memcmp(message->hardware_address, client->interface->hardware_address,
               HARDWARE_ADDRESS_SIZE) != 0)
        return false;
    *answer = (struct answer){ .address = get32(message->offered) };
    const uint8_t *option = message->options, *end = packet->data + packet->size;
    while (option < end && *option != OPTION_END) {
        if (*option == OPTION_PADDING) {
            option++;
            continue;
        }
        if (end - option < 2 || end - option - 2 < option[1])
            break;
        parse_option(option[0], option + 2, option[1], answer);
        option += 2 + option[1];
    }
    answer->settings.mode = NETWORK_DHCP;
    answer->settings.address = answer->address;
    if (!is_mask(answer->settings.mask))
        answer->settings.mask = default_mask(answer->address);
    return true;
}

static bool is_usable(uint32_t address)
{
    return address >> 24 != 0 && address >> 24 != ADDRESS_LOOPBACK >> 24 && address >> 29 != 7;
}

void dhcp_receive(struct interface *interface, struct packet *packet)
{
    struct client *client = find_client(interface);
    struct answer answer;
    bool valid = client && client->state != STATE_STOPPED && client->state != STATE_BOUND &&
                 parse(client, packet, &answer);
    packet_free(packet);
    if (!valid) {
        if (client)
            client->ignored++;
        return;
    }
    if (client->state == STATE_SEARCHING) {
        if (answer.type == TYPE_OFFER && is_usable(answer.address) && answer.server != 0) {
            client->address = answer.address;
            client->server = answer.server;
            enter(client, STATE_REQUESTING);
        }
    } else if (answer.type == TYPE_ACCEPT && is_usable(answer.address)) {
        if (answer.server != 0)
            client->server = answer.server;
        bind(client, &answer);
    } else if (answer.type == TYPE_REFUSE) {
        search(client);
    }
}
