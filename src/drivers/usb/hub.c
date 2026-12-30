#include "drivers/usb/hub.h"

#include <stddef.h>
#include <stdint.h>

#include "abi/errno.h"
#include "arch/x86_64/timer.h"
#include "drivers/terminal.h"
#include "drivers/usb/xhci.h"
#include "kernel/panic.h"
#include "lib/kprintf.h"
#include "mm/heap.h"
#include "proc/spinlock.h"
#include "proc/thread.h"

/*
 * What is connected where. The interrupt handlers only note which port something has happened
 * at. A thread then looks at these ports one after the other, and adds and removes devices.
 */

/* In milliseconds. */
#define DETECTION_TIME  100 /* until all devices have announced themselves */
#define STABLE_TIME     100 /* how long a plug has to stay in before the device is used */
#define STABLE_RECHECK  25
#define STABLE_TIMEOUT  2000
#define RESET_RECOVERY  10
#define RESET_RECHECK   10
#define RESET_TIMEOUT   800
#define CHECK_INTERVAL  1000 /* in case an interrupt gets lost */
#define CHECK_SOON      10

#define ATTEMPTS 3 /* to get a device to work */

static struct spinlock lock; /* protects which ports have changed, and changes of the list */
static struct wait_queue changed;
static struct usb_hub *hubs; /* in the order in which they were added */

/* --- Changes --------------------------------------------------------------- */

struct usb_hub *usb_create_hub(unsigned port_count)
{
    size_t size = sizeof(struct usb_hub) + (port_count + 1) * sizeof(struct usb_port);
    struct usb_hub *hub = kmalloc(size);
    if (!hub)
        return NULL;
    *hub = (struct usb_hub){ .port_count = port_count };
    for (unsigned i = 0; i <= port_count; i++)
        hub->ports[i] = (struct usb_port){ .changed = i > 0, .is_new = true };
    return hub;
}

void usb_add_hub(struct usb_hub *hub)
{
    uint64_t flags = spin_lock(&lock);
    struct usb_hub **link = &hubs;
    while (*link)
        link = &(*link)->next;
    *link = hub;
    spin_unlock(&lock, flags);
}

static void remove_hub(struct usb_hub *hub)
{
    uint64_t flags = spin_lock(&lock);
    struct usb_hub **link = &hubs;
    while (*link != hub)
        link = &(*link)->next;
    *link = hub->next;
    spin_unlock(&lock, flags);
}

void usb_port_changed(struct usb_hub *hub, unsigned port)
{
    uint64_t flags = spin_lock(&lock);
    hub->ports[port].changed = true;
    spin_unlock(&lock, flags);
    usb_wake_thread();
}

void usb_wake_thread(void)
{
    wait_queue_wake_all(&changed);
}

/* Find a port that has changed, and if `take` is set, note that this has been dealt with. Needs
 * the lock. */
static struct usb_hub *find_change(unsigned *port, bool take)
{
    for (struct usb_hub *hub = hubs; hub; hub = hub->next) {
        for (unsigned i = 0; i <= hub->port_count; i++) {
            if (!hub->ports[i].changed)
                continue;
            if (take)
                hub->ports[i].changed = false;
            *port = i;
            return hub;
        }
    }
    return NULL;
}

/* --- Ports ----------------------------------------------------------------- */

/* Wait until a plug is all the way in. Returns false if it is not in at all any more. */
static bool wait_until_stable(struct usb_hub *hub, unsigned port)
{
    uint64_t deadline = timer_ticks_after(STABLE_TIMEOUT);
    for (unsigned time = 0; time < STABLE_TIME && timer_ticks() < deadline;) {
        thread_pause(STABLE_RECHECK);
        struct usb_port_status status;
        if (hub->operations->read_port(hub, port, &status) != 0 || !status.connected)
            return false;
        time = status.was_changed ? 0 : time + STABLE_RECHECK;
    }
    return true;
}

/* What is reported about devices can come at any time, such as while a command is being typed. */
static void start_new_line(void)
{
    if (terminal_get_info().cursor_column > 0)
        kprintf("\n");
}

static void connect(struct usb_hub *hub, unsigned port)
{
    for (int i = 0; i < ATTEMPTS; i++) {
        enum usb_speed speed;
        if (!wait_until_stable(hub, port))
            return;
        if (hub->operations->reset_port(hub, port, &speed) != 0)
            continue;
        thread_pause(RESET_RECOVERY);
        start_new_line();
        if (usb_create_device(hub, port, speed, &hub->ports[port].device) == 0)
            return;
    }
    start_new_line();
    if (hub->device)
        kprintf("usb: %s.%u: this device does not work\n", hub->device->name, port);
    else
        kprintf("usb: %u-%u: this device does not work\n", hub->controller_number, port);
}

static void check_port(struct usb_hub *hub, unsigned number)
{
    struct usb_port *port = &hub->ports[number];
    struct usb_port_status status;
    if (hub->operations->read_port(hub, number, &status) != 0 || number == 0)
        return;
    bool wanted = status.was_changed || port->is_new;
    port->is_new = false;
    /* A port that has been disabled had a problem with its device, so start again with that. */
    if (port->device && (status.was_changed || !status.connected || !status.enabled)) {
        struct usb_device *device = port->device;
        port->device = NULL;
        start_new_line();
        kprintf("usb: %s: disconnected\n", device->name);
        usb_destroy_device(device);
        wanted = true;
    }
    if (status.connected && wanted)
        connect(hub, number);
}

/* Returns whether there was something to do. */
static bool handle_change(void)
{
    unsigned port;
    uint64_t flags = spin_lock(&lock);
    struct usb_hub *hub = find_change(&port, true);
    spin_unlock(&lock, flags);
    if (!hub)
        return false;
    check_port(hub, port); /* only this thread removes hubs, so it still exists */
    return true;
}

static void watch(void *argument)
{
    (void)argument;
    for (;;) {
        while (handle_change())
            ;
        uint64_t interval = xhci_maintain() ? CHECK_SOON : CHECK_INTERVAL;
        unsigned port;
        uint64_t flags = spin_lock(&lock);
        if (!find_change(&port, false))
            wait_queue_sleep_until(&changed, &lock, timer_ticks_after(interval));
        spin_unlock(&lock, flags);
    }
}

/* --- Hubs as devices ------------------------------------------------------- */

#define CLASS_HUB 0x09

struct hub_descriptor {
    uint8_t length;
    uint8_t type;
    uint8_t port_count;
    uint16_t characteristics;
    uint8_t power_delay; /* in units of 2 ms */
    uint8_t current;
} __attribute__((packed));

#define DESCRIPTOR_HUB       0x29
#define DESCRIPTOR_SUPER_HUB 0x2A

#define REQUEST_SET_DEPTH 0x0C

/* In the characteristics. */
#define THINK_TIME_SHIFT 5
#define THINK_TIME_MASK  3

#define FEATURE_PORT_RESET 4
#define FEATURE_PORT_POWER 8

#define MAX_DEPTH 5 /* of hubs behind each other */

struct status_reply {
    uint16_t status;
    uint16_t changes; /* until they are cleared as a feature */
} __attribute__((packed));

#define PORT_CONNECTED     0x0001
#define PORT_ENABLED       0x0002
#define PORT_LOW_SPEED     0x0200 /* these two only exist for hubs slower than USB_SUPER */
#define PORT_HIGH_SPEED    0x0400
#define CHANGED_CONNECTION 0x0001
#define CHANGED_RESET      0x0010

/* The features that clear the bits of `changes`, or 0 if a bit has no meaning. */
static const uint8_t port_changes[] = { 16, 17, 18, 19, 20, 29, 25, 26 };
static const uint8_t hub_changes[] = { 0, 1 };

static int clear_changes(struct usb_hub *hub, unsigned port, uint16_t changes)
{
    size_t count = port ? sizeof(port_changes) : sizeof(hub_changes);
    for (size_t i = 0; i < count; i++) {
        if (!(changes & 1u << i))
            continue;
        int error = usb_request(hub->device, USB_CLASS | (port ? USB_TO_OTHER : 0),
                                USB_CLEAR_FEATURE, port ? port_changes[i] : hub_changes[i],
                                (uint16_t)port, NULL, 0);
        if (error < 0)
            return error;
    }
    return 0;
}

static int get_status(struct usb_hub *hub, unsigned port, struct status_reply *reply)
{
    int size = usb_request(hub->device, USB_IN | USB_CLASS | (port ? USB_TO_OTHER : 0),
                           USB_GET_STATUS, 0, (uint16_t)port, reply, sizeof(*reply));
    return size == sizeof(*reply) ? 0 : -EIO;
}

static int read_port(struct usb_hub *hub, unsigned port, struct usb_port_status *status)
{
    struct status_reply reply;
    int error = get_status(hub, port, &reply);
    if (!error)
        error = clear_changes(hub, port, reply.changes);
    if (error)
        return error;
    *status = (struct usb_port_status){
        .connected = reply.status & PORT_CONNECTED,
        .enabled = reply.status & PORT_ENABLED,
        .was_changed = reply.changes & CHANGED_CONNECTION,
    };
    return 0;
}

static int reset_port(struct usb_hub *hub, unsigned port, enum usb_speed *speed)
{
    struct status_reply reply;
    int error = usb_request(hub->device, USB_CLASS | USB_TO_OTHER, USB_SET_FEATURE,
                            FEATURE_PORT_RESET, (uint16_t)port, NULL, 0);
    uint64_t deadline = timer_ticks_after(RESET_TIMEOUT);
    do {
        if (error < 0 || timer_ticks() >= deadline)
            return -EIO;
        thread_pause(RESET_RECHECK);
        error = get_status(hub, port, &reply);
    } while (!error && !(reply.changes & CHANGED_RESET));
    /* If the connection has changed too, the hub continues to report that. */
    if (error || clear_changes(hub, port, CHANGED_RESET) != 0 || !(reply.status & PORT_ENABLED))
        return -EIO;
    if (hub->device->speed >= USB_SUPER)
        *speed = USB_SUPER;
    else if (reply.status & PORT_LOW_SPEED)
        *speed = USB_LOW;
    else
        *speed = reply.status & PORT_HIGH_SPEED ? USB_HIGH : USB_FULL;
    return 0;
}

static const struct usb_hub_operations hub_operations = {
    .read_port = read_port,
    .reset_port = reset_port,
};

/* The hub sends a bit for each port where something has changed, preceded by one for itself. */
static void on_status(void *context, const uint8_t *data, size_t size)
{
    struct usb_hub *hub = context;
    for (unsigned i = 0; i <= hub->port_count && i / 8 < size; i++) {
        if (data[i / 8] & 1u << i % 8)
            usb_port_changed(hub, i);
    }
}

static bool matches(const struct usb_interface *interface)
{
    return interface->class == CLASS_HUB;
}

/* Get a hub ready, and switch on the power for its ports. */
static int set_up_hub(struct usb_device *device, const struct hub_descriptor *descriptor)
{
    int error = 0;
    if (device->speed >= USB_SUPER)
        error = usb_request(device, USB_CLASS, REQUEST_SET_DEPTH, (uint16_t)device->depth, 0,
                            NULL, 0);
    if (error < 0)
        return error;
    error = xhci_set_hub(device, descriptor->port_count,
                         descriptor->characteristics >> THINK_TIME_SHIFT & THINK_TIME_MASK);
    for (unsigned i = 1; i <= descriptor->port_count && error >= 0; i++)
        error = usb_request(device, USB_CLASS | USB_TO_OTHER, USB_SET_FEATURE,
                            FEATURE_PORT_POWER, (uint16_t)i, NULL, 0);
    thread_pause(descriptor->power_delay * 2u + DETECTION_TIME);
    return error < 0 ? error : 0;
}

static bool attach(struct usb_interface *interface)
{
    struct usb_device *device = interface->device;
    struct usb_endpoint *endpoint = usb_find_endpoint(interface, USB_INTERRUPT, USB_IN);
    if (device->depth >= MAX_DEPTH) {
        kprintf("usb: %s: ignoring this hub, as there are too many behind each other\n",
                device->name);
        return false;
    }
    struct hub_descriptor descriptor;
    uint8_t type = device->speed >= USB_SUPER ? DESCRIPTOR_SUPER_HUB : DESCRIPTOR_HUB;
    int size = usb_request(device, USB_IN | USB_CLASS, USB_GET_DESCRIPTOR,
                           (uint16_t)(type << 8), 0, &descriptor, sizeof(descriptor));
    if (!endpoint || size != sizeof(descriptor) || set_up_hub(device, &descriptor) != 0 ||
        usb_open(endpoint) != 0) {
        kprintf("usb: %s: this hub does not work\n", device->name);
        return false;
    }
    struct usb_hub *hub = usb_create_hub(descriptor.port_count);
    if (!hub) {
        kprintf("usb: %s: out of memory for this hub\n", device->name);
        return false;
    }
    hub->operations = &hub_operations;
    hub->controller = device->controller;
    hub->device = device;
    if (usb_listen(endpoint, on_status, hub) != 0) {
        kprintf("usb: %s: out of memory for this hub\n", device->name);
        kfree(hub);
        return false;
    }
    interface->data = hub;
    kprintf("usb: %s: hub with %u ports\n", device->name, hub->port_count);
    usb_add_hub(hub);
    return true;
}

static void detach(struct usb_interface *interface)
{
    struct usb_hub *hub = interface->data;
    remove_hub(hub);
    for (unsigned i = 1; i <= hub->port_count; i++) {
        if (hub->ports[i].device)
            usb_destroy_device(hub->ports[i].device);
    }
    kfree(hub);
}

const struct usb_driver usb_hub_driver = {
    .matches = matches,
    .attach = attach,
    .detach = detach,
};

/* --------------------------------------------------------------------------- */

void (*usb_typed)(char c);

void usb_init(void (*on_typed)(char c))
{
    usb_typed = on_typed;
    if (!xhci_init())
        return;
    /* What is connected already should be there before anything else starts. */
    thread_pause(DETECTION_TIME);
    while (handle_change())
        ;
    if (!thread_create("usb", watch, NULL))
        panic("usb: out of memory while creating the thread");
}
