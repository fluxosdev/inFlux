#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "proc/mutex.h"
#include "proc/thread.h"

/*
 * USB devices, from the point of view of their drivers.
 *
 * A device has one or more interfaces, such as the keyboard and the mouse that share a receiver,
 * and each of them can have its own driver. An interface has endpoints, which are the ends of
 * the connections that data goes through. Besides, every device has endpoint 0, for requests.
 *
 *   xhci.c      the controller: transfers, and the devices as far as it has to know them
 *   hub.c       what is connected where, and noticing when that changes
 *   device.c    asking a device what it is, and finding its drivers
 *   keyboard.c, storage.c, and hub.c again: the drivers
 *
 * Functions return a negated error number on failure: -EPIPE if the device has refused what it
 * was asked for, and -EIO if anything else went wrong, or if it is not connected any more.
 */

struct usb_device;
struct xhci;

/* These are the numbers that the controller uses. Larger ones are faster kinds of USB_SUPER. */
enum usb_speed {
    USB_FULL = 1,
    USB_LOW,
    USB_HIGH,
    USB_SUPER,
};

enum usb_endpoint_type {
    USB_CONTROL,
    USB_ISOCHRONOUS,
    USB_BULK,
    USB_INTERRUPT,
};

#define USB_IN 0x80 /* in the address of an endpoint, and in the type of a request: to us */

/* A list of what the controller should do, which starts again at the front after its end. */
struct usb_ring {
    uint64_t frame; /* physical address, or 0 if there is none */
    unsigned next;  /* the place for the next entry */
    uint32_t cycle; /* the value that marks an entry as valid; this changes at the end */
};

struct usb_endpoint {
    struct usb_device *device;
    uint8_t address; /* the number, plus USB_IN */
    enum usb_endpoint_type type;
    uint16_t packet_size;
    uint8_t interval; /* of USB_INTERRUPT, in a unit that depends on the speed */
    uint8_t burst;    /* how many packets can follow the first one immediately */

    /* The rest is for xhci.c. */
    struct usb_ring ring;

    /* The current transfer. Protected by the lock of the controller. */
    bool busy;
    unsigned first, last; /* its entries in the ring */
    unsigned result;
    size_t transferred;
    struct wait_queue finished;

    /* For usb_listen(). */
    void (*received)(void *context, const uint8_t *data, size_t size);
    void *context;
    uint64_t buffer; /* a page frame */
    bool broken;     /* it has to be repaired before it can go on */
    unsigned failures;
    uint64_t repair_tick;
};

#define USB_INTERFACE_ENDPOINTS 4 /* more than any of our drivers needs */

struct usb_interface {
    struct usb_device *device;
    const struct usb_driver *driver;
    void *data; /* for the driver */
    uint8_t number;
    uint8_t class, subclass, protocol;
    unsigned endpoint_count;
    struct usb_endpoint endpoints[USB_INTERFACE_ENDPOINTS];
    struct usb_interface *next; /* of the same device */
};

struct usb_driver {
    bool (*matches)(const struct usb_interface *interface);
    /* Start to use an interface. This is responsible for telling the user what was found, or why
     * it cannot be used. Returns whether it can. */
    bool (*attach)(struct usb_interface *interface);
    /* Stop that. The device is not connected any more, so all transfers fail. */
    void (*detach)(struct usb_interface *interface);
};

extern const struct usb_driver usb_hub_driver, usb_keyboard_driver, usb_storage_driver;

#define USB_NAME_SIZE 32

struct usb_device {
    char name[USB_NAME_SIZE]; /* where it is connected: the controller and the ports up to it */
    struct xhci *controller;
    struct usb_device *hub; /* NULL if it is directly connected to the controller */
    unsigned port;          /* there, counted from 1 */
    unsigned depth;         /* how many hubs there are in between */
    enum usb_speed speed;
    uint16_t vendor, product;
    struct usb_interface *interfaces; /* those with a driver */

    /* For xhci.c. */
    bool removed; /* protected by the lock of the controller */
    uint8_t slot; /* the number that the controller has given it */
    uint64_t context;
    uint64_t buffer; /* for requests; a page frame, like the one above */
    struct usb_endpoint control;
    struct mutex mutex; /* held during a request */
};

/* Find the controllers and what is connected to them, and keep track of that from then on.
 * Characters from keyboards go to `on_typed`, usually from an interrupt handler. Needs a running
 * scheduler and enabled interrupts, and pci_init(). */
void usb_init(void (*on_typed)(char c));

/* The function given to usb_init(). */
extern void (*usb_typed)(char c);

/* --- Transfers ------------------------------------------------------------- */

/* The type of a request consists of a direction (USB_IN or 0) and two of these. */
#define USB_CLASS        0x20 /* specific to a class of devices, instead of standard */
#define USB_TO_INTERFACE 0x01 /* the default is the device */
#define USB_TO_ENDPOINT  0x02
#define USB_TO_OTHER     0x03 /* a port of a hub */

#define USB_GET_STATUS        0x00
#define USB_CLEAR_FEATURE     0x01
#define USB_SET_FEATURE       0x03
#define USB_GET_DESCRIPTOR    0x06
#define USB_SET_CONFIGURATION 0x09

#define USB_MAX_REQUEST 4096 /* bytes of data */

/* Send a request, along with data or to get some. Returns how many bytes of data there were. */
int usb_request(struct usb_device *device, uint8_t type, uint8_t request, uint16_t value,
                uint16_t index, void *data, size_t size);

/* Find an endpoint of an interface, or NULL. `direction` is USB_IN or 0. */
struct usb_endpoint *usb_find_endpoint(struct usb_interface *interface,
                                       enum usb_endpoint_type type, uint8_t direction);

/* Get an endpoint ready. This has to be done once before it is used. */
int usb_open(struct usb_endpoint *endpoint);

/* Get a page frame that the controller of a device can access, or 0. It can be given back with
 * pmm_free(). */
uint64_t usb_allocate_frame(const struct usb_device *device);

/* Transfer up to `size` bytes through a USB_BULK endpoint, and wait until that is finished. The
 * data is in page frames, of which the first may be used from any position on. Only one thread
 * at a time may do this. Returns the number of bytes. After a failure, usb_reset_endpoint() is
 * necessary. */
int64_t usb_transfer(struct usb_endpoint *endpoint, const uint64_t *frames, size_t size,
                     uint64_t timeout);

/* Let both sides start again after a failure. */
int usb_reset_endpoint(struct usb_endpoint *endpoint);

/* From now on, call a function with everything that comes from a USB_INTERRUPT endpoint, until the
 * device is removed. This happens with interrupts disabled. If something goes wrong, `size` is 0,
 * and then something can have been missed. */
int usb_listen(struct usb_endpoint *endpoint,
               void (*received)(void *context, const uint8_t *data, size_t size), void *context);
