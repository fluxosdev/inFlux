#include <stddef.h>
#include <stdint.h>

#include "abi/errno.h"
#include "drivers/usb/hub.h"
#include "drivers/usb/usb.h"
#include "drivers/usb/xhci.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "proc/thread.h"

/*
 * Devices describe themselves with descriptors. After the one of the device itself, there is one
 * for each configuration, of which we always use the first. It is followed by those of its
 * interfaces, and each of these by those of its endpoints.
 */

struct device_descriptor {
    uint8_t length;
    uint8_t type;
    uint16_t version;
    uint8_t class, subclass, protocol;
    uint8_t packet_size; /* of endpoint 0; for USB_SUPER this is a power of two */
    uint16_t vendor, product;
    uint16_t release;
    uint8_t names[3];
    uint8_t configuration_count;
} __attribute__((packed));

struct configuration_descriptor {
    uint8_t length;
    uint8_t type;
    uint16_t total_length; /* including all that follow */
    uint8_t interface_count;
    uint8_t number;
    uint8_t name;
    uint8_t attributes;
    uint8_t power;
} __attribute__((packed));

struct interface_descriptor {
    uint8_t length;
    uint8_t type;
    uint8_t number;
    uint8_t alternative; /* there can be several for the same interface to choose from */
    uint8_t endpoint_count;
    uint8_t class, subclass, protocol;
    uint8_t name;
} __attribute__((packed));

struct endpoint_descriptor {
    uint8_t length;
    uint8_t type;
    uint8_t address;
    uint8_t attributes;
    uint16_t packet_size;
    uint8_t interval;
} __attribute__((packed));

/* Follows the one before for USB_SUPER. */
struct companion_descriptor {
    uint8_t length;
    uint8_t type;
    uint8_t burst;
    uint8_t attributes;
    uint16_t volume;
} __attribute__((packed));

_Static_assert(sizeof(struct device_descriptor) == 18, "USB device descriptor layout");
_Static_assert(sizeof(struct configuration_descriptor) == 9, "USB configuration layout");
_Static_assert(sizeof(struct interface_descriptor) == 9, "USB interface descriptor layout");
_Static_assert(sizeof(struct endpoint_descriptor) == 7, "USB endpoint descriptor layout");

#define DESCRIPTOR_DEVICE        0x01
#define DESCRIPTOR_CONFIGURATION 0x02
#define DESCRIPTOR_INTERFACE     0x04
#define DESCRIPTOR_ENDPOINT      0x05
#define DESCRIPTOR_COMPANION     0x30

#define DEVICE_START 8 /* what fits in a packet of any size */

#define ENDPOINT_NUMBER    0x0F
#define ENDPOINT_TYPE_MASK 0x03
#define PACKET_SIZE_MASK   0x07FF
#define PACKET_BURST_SHIFT 11 /* only for USB_HIGH */
#define PACKET_BURST_MASK  3
#define MAX_BURST          15

#define ADDRESS_RECOVERY 10 /* milliseconds */

static const struct usb_driver *const drivers[] = {
    &usb_hub_driver,
    &usb_keyboard_driver,
    &usb_mouse_driver,
    &usb_storage_driver,
};

/* --- Descriptors ----------------------------------------------------------- */

static int get_descriptor(struct usb_device *device, uint8_t type, void *buffer, size_t size)
{
    int count = usb_request(device, USB_IN, USB_GET_DESCRIPTOR, (uint16_t)(type << 8), 0, buffer,
                            size);
    if (count < 0)
        return count;
    return (size_t)count == size && ((const uint8_t *)buffer)[1] == type ? 0 : -EIO;
}

static int identify(struct usb_device *device)
{
    struct device_descriptor descriptor;
    int error = get_descriptor(device, DESCRIPTOR_DEVICE, &descriptor, DEVICE_START);
    if (error)
        return error;
    uint8_t size = descriptor.packet_size;
    if (device->speed == USB_FULL && size != device->control.packet_size) {
        if (size != 16 && size != 32 && size != 64)
            return -EIO;
        error = xhci_set_packet_size(device, size);
    }
    if (!error)
        error = get_descriptor(device, DESCRIPTOR_DEVICE, &descriptor, sizeof(descriptor));
    device->vendor = descriptor.vendor;
    device->product = descriptor.product;
    return error;
}

static void add_endpoint(struct usb_interface *interface,
                         const struct endpoint_descriptor *descriptor)
{
    if (interface->endpoint_count == USB_INTERFACE_ENDPOINTS ||
        !(descriptor->address & ENDPOINT_NUMBER))
        return;
    struct usb_endpoint *endpoint = &interface->endpoints[interface->endpoint_count++];
    *endpoint = (struct usb_endpoint){
        .device = interface->device,
        .address = descriptor->address & (USB_IN | ENDPOINT_NUMBER),
        .type = descriptor->attributes & ENDPOINT_TYPE_MASK,
        .packet_size = descriptor->packet_size & PACKET_SIZE_MASK,
        .interval = descriptor->interval,
    };
    if (interface->device->speed == USB_HIGH && endpoint->type == USB_INTERRUPT)
        endpoint->burst = descriptor->packet_size >> PACKET_BURST_SHIFT & PACKET_BURST_MASK;
    if (endpoint->packet_size == 0) /* it cannot transfer anything */
        interface->endpoint_count--;
}

static void find_driver(struct usb_interface *interface)
{
    for (size_t i = 0; i < sizeof(drivers) / sizeof(drivers[0]) && !interface->driver; i++) {
        if (drivers[i]->matches(interface))
            interface->driver = drivers[i];
    }
}

/* Collect the interfaces that there is a driver for. */
static int read_interfaces(struct usb_device *device, const uint8_t *data, size_t size,
                           struct usb_interface **result)
{
    struct usb_interface *current = NULL, **link = result;
    for (size_t offset = 0; offset + 2 <= size;) {
        const uint8_t *descriptor = data + offset;
        size_t length = descriptor[0];
        if (length < 2 || length > size - offset)
            break;
        offset += length;
        if (descriptor[1] == DESCRIPTOR_INTERFACE &&
            length >= sizeof(struct interface_descriptor)) {
            const struct interface_descriptor *found = (const void *)descriptor;
            struct usb_interface interface = {
                .device = device,
                .number = found->number,
                .class = found->class,
                .subclass = found->subclass,
                .protocol = found->protocol,
            };
            current = NULL;
            if (found->alternative == 0)
                find_driver(&interface);
            if (!interface.driver)
                continue;
            current = kmalloc(sizeof(*current));
            if (!current)
                return -ENOMEM;
            *current = interface;
            *link = current;
            link = &current->next;
        } else if (descriptor[1] == DESCRIPTOR_ENDPOINT && current &&
                   length >= sizeof(struct endpoint_descriptor)) {
            add_endpoint(current, (const void *)descriptor);
        } else if (descriptor[1] == DESCRIPTOR_COMPANION && current &&
                   current->endpoint_count > 0 && length >= sizeof(struct companion_descriptor)) {
            uint8_t burst = ((const struct companion_descriptor *)descriptor)->burst;
            current->endpoints[current->endpoint_count - 1].burst =
                burst < MAX_BURST ? burst : MAX_BURST;
        }
    }
    return 0;
}

static void free_interfaces(struct usb_interface *interface)
{
    while (interface) {
        struct usb_interface *next = interface->next;
        kfree(interface);
        interface = next;
    }
}

/* Read what the device has, and switch it on if we can use any of that. */
static int configure(struct usb_device *device)
{
    struct configuration_descriptor descriptor;
    int error = get_descriptor(device, DESCRIPTOR_CONFIGURATION, &descriptor, sizeof(descriptor));
    if (error)
        return error;
    size_t size = descriptor.total_length;
    if (size < sizeof(descriptor))
        return -EIO;
    if (size > USB_MAX_REQUEST)
        size = USB_MAX_REQUEST;
    uint8_t *data = kmalloc(size);
    if (!data)
        return -ENOMEM;
    struct usb_interface *interfaces = NULL;
    error = get_descriptor(device, DESCRIPTOR_CONFIGURATION, data, size);
    if (!error)
        error = read_interfaces(device, data, size, &interfaces);
    kfree(data);
    if (!error && interfaces)
        error = usb_request(device, 0, USB_SET_CONFIGURATION, descriptor.number, 0, NULL, 0);
    if (error < 0) {
        free_interfaces(interfaces);
        return error;
    }
    device->interfaces = interfaces; /* interrupt handlers can use them from now on */
    return 0;
}

struct usb_endpoint *usb_find_endpoint(struct usb_interface *interface,
                                       enum usb_endpoint_type type, uint8_t direction)
{
    for (unsigned i = 0; i < interface->endpoint_count; i++) {
        struct usb_endpoint *endpoint = &interface->endpoints[i];
        if (endpoint->type == type && (endpoint->address & USB_IN) == direction)
            return endpoint;
    }
    return NULL;
}

/* --- Devices --------------------------------------------------------------- */

/* Append a number to a name. */
static void append_number(char *name, char separator, unsigned number)
{
    size_t length = strlen(name);
    if (length + 5 > USB_NAME_SIZE)
        return;
    if (separator)
        name[length++] = separator;
    for (unsigned digit = 100; digit > 0; digit /= 10) {
        if (number >= digit || digit == 1)
            name[length++] = (char)('0' + number / digit % 10);
    }
    name[length] = '\0';
}

int usb_create_device(struct usb_hub *hub, unsigned port, enum usb_speed speed,
                      struct usb_device **result)
{
    struct usb_device *device = kmalloc(sizeof(*device));
    if (!device)
        return -ENOMEM;
    *device = (struct usb_device){
        .controller = hub->controller,
        .hub = hub->device,
        .port = port,
        .depth = hub->device ? hub->device->depth + 1 : 0,
        .speed = speed,
    };
    if (hub->device)
        strcpy(device->name, hub->device->name);
    else
        append_number(device->name, '\0', hub->controller_number);
    append_number(device->name, hub->device ? '.' : '-', port);

    int error = xhci_add_device(device);
    if (!error) {
        thread_pause(ADDRESS_RECOVERY);
        error = identify(device);
    }
    if (!error)
        error = configure(device);
    if (error) {
        xhci_abort_device(device);
        xhci_remove_device(device);
        kfree(device);
        return error;
    }
    if (!device->interfaces)
        kprintf("usb: %s: this kind of device (%04x:%04x) is not supported\n", device->name,
                device->vendor, device->product);
    *result = device;
    for (struct usb_interface *interface = device->interfaces; interface;
         interface = interface->next) {
        if (!interface->driver->attach(interface))
            interface->driver = NULL;
    }
    return 0;
}

void usb_destroy_device(struct usb_device *device)
{
    xhci_abort_device(device);
    for (struct usb_interface *interface = device->interfaces; interface;
         interface = interface->next) {
        if (interface->driver)
            interface->driver->detach(interface);
    }
    xhci_remove_device(device);
    free_interfaces(device->interfaces);
    kfree(device);
}
