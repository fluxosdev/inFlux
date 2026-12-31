#include "net/interface.h"

#include "arch/x86_64/timer.h"
#include "kernel/panic.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "net/arp.h"
#include "net/dhcp.h"
#include "net/ethernet.h"
#include "net/ip.h"
#include "net/tcp.h"
#include "proc/mutex.h"
#include "proc/spinlock.h"
#include "proc/thread.h"

#define LOOPBACK_MTU   16384
#define LOOPBACK_LIMIT 256 /* packets that can be on their way at the same time */
#define LOOPBACK_BATCH 64  /* how many arrive before others get a chance to use the lock */

static struct mutex mutex;

static struct interface loopback;
static struct interface **last_link = &loopback.next;
static unsigned card_count;

/* --- The thread ------------------------------------------------------------ */

static struct spinlock wake_lock; /* protects what follows */
static bool has_work;
static uint64_t next_tick = UINT64_MAX; /* when a timer is due */
static struct wait_queue wake;

void net_lock(void)
{
    mutex_lock(&mutex);
}

void net_unlock(void)
{
    mutex_unlock(&mutex);
}

void net_wake(void)
{
    uint64_t flags = spin_lock(&wake_lock);
    has_work = true;
    wait_queue_wake_all(&wake);
    spin_unlock(&wake_lock, flags);
}

void net_schedule(uint64_t tick)
{
    uint64_t flags = spin_lock(&wake_lock);
    if (tick < next_tick) {
        next_tick = tick;
        wait_queue_wake_all(&wake);
    }
    spin_unlock(&wake_lock, flags);
}

static void wait_for_work(void)
{
    uint64_t flags = spin_lock(&wake_lock);
    while (!has_work && timer_ticks() < next_tick)
        wait_queue_sleep_until(&wake, &wake_lock, next_tick);
    has_work = false;
    next_tick = UINT64_MAX; /* from here on, others can set it again */
    spin_unlock(&wake_lock, flags);
}

static uint64_t earlier(uint64_t a, uint64_t b)
{
    return a < b ? a : b;
}

/* Do all that is due. Returns when to look again. */
static uint64_t run_timers(void)
{
    uint64_t next = earlier(arp_run_timers(), ip_run_timers());
    return earlier(next, earlier(tcp_run_timers(), dhcp_run_timers()));
}

_Noreturn static void run_network(void *argument)
{
    (void)argument;
    for (;;) {
        wait_for_work();
        net_lock();
        uint64_t next = UINT64_MAX;
        for (struct interface *interface = &loopback; interface; interface = interface->next) {
            interface->receive(interface);
            if (interface->check_interval > 0)
                next = earlier(next, timer_ticks_after(interface->check_interval));
        }
        next = earlier(next, run_timers());
        net_unlock();
        net_schedule(next);
    }
}

/* --- The loopback interface ------------------------------------------------ */

enum packet_fate (*loopback_filter)(struct packet *packet);

static struct packet_queue loopback_queue;

static struct packet *copy_packet(const struct packet *packet)
{
    struct packet *copy = packet_create(packet->size);
    if (copy)
        memcpy(copy->data, packet->data, packet->size);
    return copy;
}

/* Things sent here arrive later, from the thread. Otherwise the answer to a packet could arrive
 * while the code that sends it is not finished yet. */
static void loopback_send(struct interface *interface, struct packet *packet)
{
    enum packet_fate fate = loopback_filter ? loopback_filter(packet) : PACKET_ARRIVES;
    if (fate == PACKET_IS_LOST || loopback_queue.count >= LOOPBACK_LIMIT) {
        interface->errors++;
        packet_free(packet);
        return;
    }
    struct packet *copy = fate == PACKET_ARRIVES_TWICE ? copy_packet(packet) : NULL;
    if (fate == PACKET_OVERTAKES)
        packet_queue_add_first(&loopback_queue, packet);
    else
        packet_queue_add(&loopback_queue, packet);
    if (copy)
        packet_queue_add(&loopback_queue, copy);
    net_wake();
}

static void loopback_receive(struct interface *interface)
{
    struct packet *packet;
    for (int i = 0; i < LOOPBACK_BATCH && (packet = packet_queue_take(&loopback_queue)); i++)
        interface_receive(interface, packet);
    if (loopback_queue.count > 0)
        net_wake();
}

/* --- Interfaces ------------------------------------------------------------ */

struct interface *interface_first(void)
{
    return &loopback;
}

struct interface *interface_find(const char *name)
{
    struct interface *interface = &loopback;
    while (interface && strcmp(interface->name, name) != 0)
        interface = interface->next;
    return interface;
}

void interface_receive(struct interface *interface, struct packet *packet)
{
    interface->received_packets++;
    interface->received_bytes += packet->size;
    if (interface->is_loopback)
        ip_receive(interface, packet);
    else
        ethernet_receive(interface, packet);
}

void interface_send(struct interface *interface, struct packet *packet)
{
    if (interface->speed == 0) { /* it cannot go anywhere */
        packet_free(packet);
        return;
    }
    interface->sent_packets++;
    interface->sent_bytes += packet->size;
    interface->send(interface, packet);
}

void interface_configure(struct interface *interface, const struct network_settings *settings)
{
    bool moved = settings->address != interface->settings.address;
    interface->settings = *settings;
    if (moved && !interface->is_loopback) {
        arp_forget(interface);
        if (settings->address != ADDRESS_ANY)
            arp_announce(interface);
    }
}

void interface_get_info(const struct interface *interface, struct network_info *info)
{
    memset(info, 0, sizeof(*info));
    strcpy(info->name, interface->name);
    strcpy(info->model, interface->model);
    memcpy(info->hardware_address, interface->hardware_address, HARDWARE_ADDRESS_SIZE);
    info->settings = interface->settings;
    info->mtu = interface->mtu;
    info->speed = interface->speed;
    info->received_packets = interface->received_packets;
    info->received_bytes = interface->received_bytes;
    info->sent_packets = interface->sent_packets;
    info->sent_bytes = interface->sent_bytes;
    info->errors = interface->errors;
}

void interface_connected(struct interface *interface)
{
    if (interface->settings.mode == NETWORK_DHCP)
        dhcp_check(interface);
    else if (interface->settings.address != ADDRESS_ANY)
        arp_announce(interface);
}

void interface_add(struct interface *interface)
{
    net_lock();
    /* "eth0" and so on; there are never more than ten. */
    strcpy(interface->name, "eth0");
    interface->name[3] = (char)('0' + card_count++);
    interface->mtu = ETHERNET_MTU;
    *last_link = interface;
    last_link = &interface->next;
    const uint8_t *hardware = interface->hardware_address;
    kprintf("net: %s is %s, %02x:%02x:%02x:%02x:%02x:%02x\n", interface->name, interface->model,
            hardware[0], hardware[1], hardware[2], hardware[3], hardware[4], hardware[5]);
    dhcp_start(interface);
    net_unlock();
    net_wake();
}

void net_init(void)
{
    loopback = (struct interface){
        .name = "lo",
        .model = "loopback",
        .is_loopback = true,
        .burst = SIZE_MAX,
        .send = loopback_send,
        .receive = loopback_receive,
        .mtu = LOOPBACK_MTU,
        .speed = SPEED_UNKNOWN,
        .settings = {
            .mode = NETWORK_MANUAL,
            .address = ADDRESS_LOOPBACK,
            .mask = 0xFF000000,
        },
    };
    if (!thread_create("network", run_network, NULL))
        panic("net: out of memory while starting");
}
