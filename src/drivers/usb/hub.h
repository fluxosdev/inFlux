#pragma once

#include <stdbool.h>

#include "drivers/usb/usb.h"

/*
 * Something with ports for devices: either a hub or, as they work in a similar way, the ports of
 * a controller itself.
 */

struct usb_hub;

struct usb_port_status {
    bool connected;
    bool enabled; /* the device can be used */
    bool was_changed; /* it has been connected or disconnected since this was asked last */
};

struct usb_hub_operations {
    /* Get the status of a port, and be ready to report the next change. */
    int (*read_port)(struct usb_hub *hub, unsigned port, struct usb_port_status *status);
    /* Reset the device at a port, after which it can be given an address. */
    int (*reset_port)(struct usb_hub *hub, unsigned port, enum usb_speed *speed);
};

struct usb_port {
    struct usb_device *device; /* NULL if there is none, or it cannot be used */
    bool changed;              /* it has to be looked at; protected by the lock in hub.c */
    bool is_new;               /* nobody has ever done that */
};

struct usb_hub {
    const struct usb_hub_operations *operations;
    struct xhci *controller;
    unsigned controller_number; /* counted from 1 */
    struct usb_device *device;  /* NULL if these are the ports of the controller */
    struct usb_hub *next;
    unsigned port_count;
    struct usb_port ports[]; /* port 0 stands for the hub itself */
};

/* Create a hub without any information but the number of ports. Returns NULL if memory is
 * exhausted. */
struct usb_hub *usb_create_hub(unsigned port_count);

/* Start to look for devices that are connected to it. */
void usb_add_hub(struct usb_hub *hub);

/* Report that something has happened at a port. This can be called by interrupt handlers. */
void usb_port_changed(struct usb_hub *hub, unsigned port);

/* Let the thread that looks after hubs call xhci_maintain() now. The same applies here. */
void usb_wake_thread(void);

/* These two are in device.c. */

/* Start to use the device at a port, which has just been reset. */
int usb_create_device(struct usb_hub *hub, unsigned port, enum usb_speed speed,
                      struct usb_device **result);

/* Stop that, as it is not connected any more. */
void usb_destroy_device(struct usb_device *device);
