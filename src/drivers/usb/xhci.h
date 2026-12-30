#pragma once

#include <stdbool.h>
#include <stdint.h>

struct usb_device;

/* For the other parts of the USB code. Transfers are in usb.h. */

/* Start all xHCI controllers, and add their ports with usb_add_hub(). Returns whether there are
 * any. */
bool xhci_init(void);

/* Do what cannot be done by an interrupt handler. This has to be called every now and then.
 * Returns whether that should be soon. */
bool xhci_maintain(void);

/* Give a device that has just been reset an address, so that it can be sent requests. */
int xhci_add_device(struct usb_device *device);

/* Correct the size of packets for requests, which is only known after the first one. */
int xhci_set_packet_size(struct usb_device *device, uint16_t size);

/* Tell the controller that a device is a hub. */
int xhci_set_hub(struct usb_device *device, unsigned port_count, unsigned think_time);

/* Let all transfers of a device fail, now and later. */
void xhci_abort_device(struct usb_device *device);

/* Forget a device, and free what this needed. That also needs to be done if xhci_add_device() has
 * failed. */
void xhci_remove_device(struct usb_device *device);
