#include "drivers/usb/xhci.h"

#include <stddef.h>

#include "abi/errno.h"
#include "arch/x86_64/cpu.h"
#include "arch/x86_64/irq.h"
#include "arch/x86_64/pci.h"
#include "arch/x86_64/timer.h"
#include "drivers/usb/hub.h"
#include "drivers/usb/usb.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/memory.h"
#include "mm/pmm.h"
#include "mm/vmm.h"
#include "proc/mutex.h"
#include "proc/spinlock.h"
#include "proc/thread.h"

/*
 * xHCI controllers, which handle devices of all speeds.
 *
 * We and the controller talk through rings in memory: there is one for commands, one for each
 * endpoint that is in use, and one in which the controller reports events, such as that a
 * transfer is finished. The entries of all of them are called TRBs. Each has a bit that shows
 * whether it is valid, whose meaning changes with every round. After we have added something, we
 * ring a "doorbell", which is a register for each device. After the controller has added
 * something, it sends an interrupt.
 *
 * The controller keeps what it knows about a device in a "context" in memory. To change that, we
 * send a command with an "input context" of the same structure.
 */

/* --- Registers ------------------------------------------------------------- */

struct capability_registers {
    uint8_t length; /* where the operational registers start */
    uint8_t reserved;
    uint16_t version;
    uint32_t parameters[3];
    uint32_t capabilities;
    uint32_t doorbell_offset;
    uint32_t runtime_offset;
};

struct port_registers {
    uint32_t status;
    uint32_t reserved[3];
};

struct operational_registers {
    uint32_t command;
    uint32_t status;
    uint32_t page_sizes;
    uint32_t reserved1[2];
    uint32_t notifications;
    uint32_t command_ring, command_ring_high;
    uint32_t reserved2[4];
    uint32_t contexts, contexts_high;
    uint32_t configuration;
    uint32_t reserved3[241];
    struct port_registers ports[];
};

struct runtime_registers {
    uint32_t frame_number;
    uint32_t reserved1[7];
    /* These exist several times, but we only use the first. */
    uint32_t interrupt;
    uint32_t moderation;
    uint32_t segment_count;
    uint32_t reserved2;
    uint32_t segments, segments_high;
    uint32_t dequeue, dequeue_high;
};

_Static_assert(offsetof(struct capability_registers, runtime_offset) == 0x18, "xHCI registers");
_Static_assert(offsetof(struct operational_registers, contexts) == 0x30, "xHCI registers");
_Static_assert(offsetof(struct operational_registers, ports) == 0x400, "xHCI registers");
_Static_assert(offsetof(struct runtime_registers, dequeue) == 0x38, "xHCI registers");

#define CAPABILITY_64_BIT         0x01u /* can access memory above 4 GiB */
#define CAPABILITY_LARGE_CONTEXTS 0x04u
#define CAPABILITY_PORT_POWER     0x08u /* ports can be switched off */

#define COMMAND_RUN        0x01u
#define COMMAND_RESET      0x02u
#define COMMAND_INTERRUPTS 0x04u

#define STATUS_HALTED    0x0001u
#define STATUS_FAILED    0x0004u /* could not access memory */
#define STATUS_INTERRUPT 0x0008u /* writing a one clears it */
#define STATUS_NOT_READY 0x0800u
#define STATUS_BROKEN    0x1000u

#define PAGE_SIZE_4K 0x1u

#define INTERRUPT_PENDING 0x1u /* writing a one clears it */
#define INTERRUPT_ENABLED 0x2u
#define DEQUEUE_BUSY      0x8u /* the same for this; it is set while there is an interrupt */

/* The least time between two interrupts, in units of 250 ns. */
#define MODERATION 160

#define PORT_CONNECTED      0x00000001u
#define PORT_ENABLED        0x00000002u /* writing a one switches it off */
#define PORT_RESET          0x00000010u
#define PORT_LINK_SHIFT     5
#define PORT_POWER          0x00000200u
#define PORT_SPEED_SHIFT    10
#define PORT_CONNECT_CHANGE 0x00020000u
#define PORT_RESET_CHANGE   0x00200000u
#define PORT_CHANGES        0x00FE0000u /* writing ones clears them, and tells us of new ones */
#define PORT_WARM_RESET     0x80000000u
#define PORT_KEEP           0x0E00C200u /* what has to be written as it was read */

/* States of the connection, from which only a warm reset helps. */
#define LINK_INACTIVE   6
#define LINK_COMPLIANCE 10

/* A list of further capabilities, for which we only need the one about the firmware. */
#define EXTENDED_LEGACY        1
#define LEGACY_FIRMWARE_OWNS   0x00010000u
#define LEGACY_SYSTEM_OWNS     0x01000000u
#define LEGACY_CONTROL_KEEP    0x000E1FEEu /* the rest makes the firmware run on events */
#define LEGACY_CONTROL_EVENTS  0xE0000000u /* writing ones clears them */

/* --- Rings ----------------------------------------------------------------- */

struct trb {
    uint64_t parameter;
    uint32_t status;
    uint32_t control;
};

#define RING_SIZE (PAGE_SIZE / sizeof(struct trb))

#define TRB_CYCLE      0x001u /* whether it is valid */
#define TRB_NEW_ROUND  0x002u /* in TRB_LINK: from here on, the cycle bit has the other value */
#define TRB_SHORT      0x004u /* send an event if there is less data than expected */
#define TRB_CHAIN      0x010u /* the next one belongs to the same transfer */
#define TRB_EVENT      0x020u /* send an event at the end */
#define TRB_IMMEDIATE  0x040u /* the parameter is the data itself */
#define TRB_IN         0x10000u
#define TRB_REQUEST_OUT 0x20000u /* in TRB_REQUEST: there is data to be sent, or received */
#define TRB_REQUEST_IN  0x30000u

#define TRB_TYPE(type) ((uint32_t)(type) << 10)

enum trb_type {
    TRB_NORMAL = 1,
    TRB_REQUEST,
    TRB_REQUEST_DATA,
    TRB_REQUEST_STATUS,
    TRB_LINK = 6,
    TRB_ENABLE_SLOT = 9,
    TRB_DISABLE_SLOT,
    TRB_SET_ADDRESS,
    TRB_CONFIGURE,
    TRB_EVALUATE,
    TRB_RESET_ENDPOINT,
    TRB_STOP_ENDPOINT,
    TRB_SET_DEQUEUE,
    TRB_TRANSFER_EVENT = 32,
    TRB_COMMAND_EVENT,
    TRB_PORT_EVENT,
};

#define TRB_LENGTH_MASK    0x1FFFFu
#define TRB_MAX_LEFT       31
#define TRB_LEFT_SHIFT     17
#define TRB_ENDPOINT_SHIFT 16
#define TRB_SLOT_SHIFT     24

enum result {
    RESULT_NONE, /* the time was up */
    RESULT_SUCCESS,
    RESULT_BABBLE = 3,
    RESULT_NO_ANSWER,
    RESULT_REFUSED = 6,
    RESULT_SHORT = 13,
    RESULT_HUB_FAILED = 36,
};

struct ring_segment {
    uint64_t address;
    uint32_t size;
    uint32_t reserved;
};

/* --- Contexts -------------------------------------------------------------- */

/* A context consists of parts with 8 words of 32 bits, or 16 if the controller wants that: one
 * for the device, and one for each endpoint. An input context has another one before these. */
#define PART_CONTROL 0 /* only in an input context: which parts are to be removed and added */
#define PART_DEVICE  1

#define DEVICE_SPEED_SHIFT     20
#define DEVICE_IS_HUB          0x04000000u
#define DEVICE_PARTS_SHIFT     27 /* the number of the last endpoint */
#define DEVICE_ROOT_PORT_SHIFT 16
#define DEVICE_PORTS_SHIFT     24
#define DEVICE_HUB_PORT_SHIFT  8
#define DEVICE_THINK_SHIFT     16

#define ENDPOINT_INTERVAL_SHIFT 16
#define ENDPOINT_RETRIES        (3u << 1)
#define ENDPOINT_TYPE_SHIFT     3
#define ENDPOINT_TYPE_IN        4 /* added to the type; requests also have it */
#define ENDPOINT_BURST_SHIFT    8
#define ENDPOINT_SIZE_SHIFT     16
#define ENDPOINT_VOLUME_SHIFT   16

/* What the controller should expect an average TRB to transfer. */
#define AVERAGE_REQUEST   8
#define AVERAGE_BULK      3072

/* --------------------------------------------------------------------------- */

#define CLASS_USB      0x0C03 /* of a PCI device */
#define INTERFACE_XHCI 0x30

#define MAX_CONTROLLERS 4
#define MAX_SLOTS       255
#define MAX_ENDPOINTS   32
#define MAX_SCRATCHPADS (PAGE_SIZE / sizeof(uint64_t))
#define MAX_ADDRESS_32_BIT (1ul << 32)

/* In milliseconds. */
#define RECHECK          1 /* in case there are no interrupts */
#define HANDOFF_TIMEOUT  1000
#define HALT_TIMEOUT     100
#define RESET_TIMEOUT    5000
#define RESET_SETTLING   1
#define PORT_TIMEOUT     800
#define PORT_POWER_TIME  20
#define COMMAND_TIMEOUT  5000
#define REQUEST_TIMEOUT  5000
#define REPAIR_DELAY     200

#define MAX_REPAIRS 10 /* without any success in between */

struct xhci {
    volatile struct operational_registers *operational;
    volatile struct runtime_registers *runtime;
    volatile uint32_t *doorbells; /* one for commands, and then one for each slot */
    unsigned version;
    bool only_32_bit;
    unsigned part_words; /* of a context */
    bool has_interrupts;
    struct usb_hub *ports;
    uint64_t *contexts; /* the address of the one for each slot */

    struct mutex command_mutex; /* held during a command */
    struct usb_ring commands;
    struct mutex input_mutex; /* protects the input context, until a command has used it */
    uint64_t input;

    struct spinlock lock; /* protects what follows, and the transfers */
    struct usb_ring events;
    struct usb_device *devices[MAX_SLOTS + 1];
    bool failed;
    bool command_busy;
    unsigned command_index;
    unsigned command_result;
    unsigned command_slot;
    struct wait_queue command_finished;
};

static struct xhci controllers[MAX_CONTROLLERS];
static unsigned controller_count;

static uint32_t low(uint64_t address)
{
    return (uint32_t)address;
}

static uint32_t high(uint64_t address)
{
    return (uint32_t)(address >> 32);
}

/* Get a page frame full of zeros that the controller can access, or 0. */
static uint64_t allocate_frame(const struct xhci *xhci)
{
    uint64_t frame = pmm_alloc();
    if (frame >= MAX_ADDRESS_32_BIT && xhci->only_32_bit) {
        pmm_free(frame);
        frame = 0;
    }
    if (frame)
        memset(phys_to_virt(frame), 0, PAGE_SIZE);
    return frame;
}

static void free_frame(uint64_t frame)
{
    if (frame)
        pmm_free(frame);
}

/* The number of an endpoint for the controller. */
static unsigned endpoint_index(const struct usb_endpoint *endpoint)
{
    if (endpoint->type == USB_CONTROL)
        return 1;
    return (endpoint->address & 0x0Fu) * 2 + (endpoint->address & USB_IN ? 1 : 0);
}

/* --- Rings ----------------------------------------------------------------- */

static volatile struct trb *get_trb(const struct usb_ring *ring, unsigned index)
{
    return (volatile struct trb *)phys_to_virt(ring->frame) + index;
}

static bool create_ring(const struct xhci *xhci, struct usb_ring *ring)
{
    *ring = (struct usb_ring){ .frame = allocate_frame(xhci), .cycle = TRB_CYCLE };
    return ring->frame != 0;
}

/* Start again at the front, with nothing in it. The controller must not be using it. */
static void clear_ring(struct usb_ring *ring)
{
    memset(phys_to_virt(ring->frame), 0, PAGE_SIZE);
    ring->next = 0;
    ring->cycle = TRB_CYCLE;
}

/* Add an entry and return its index. If `hold` is set, it does not get valid yet. */
static unsigned push(struct usb_ring *ring, uint64_t parameter, uint32_t status,
                     uint32_t control, bool hold)
{
    unsigned index = ring->next++;
    volatile struct trb *trb = get_trb(ring, index);
    trb->parameter = parameter;
    trb->status = status;
    memory_barrier();
    trb->control = control | (hold ? ring->cycle ^ TRB_CYCLE : ring->cycle);
    if (ring->next == RING_SIZE - 1) { /* the last entry leads back to the first */
        trb = get_trb(ring, ring->next);
        trb->parameter = ring->frame;
        trb->status = 0;
        memory_barrier();
        trb->control = TRB_TYPE(TRB_LINK) | TRB_NEW_ROUND | (control & TRB_CHAIN) | ring->cycle;
        ring->next = 0;
        ring->cycle ^= TRB_CYCLE;
    }
    return index;
}

/* How far it is from one entry to another. */
static unsigned distance(unsigned from, unsigned to)
{
    return (to + (RING_SIZE - 1) - from) % (RING_SIZE - 1);
}

/* --- Events; all need the lock --------------------------------------------- */

/* Give up on a controller. */
static void fail(struct xhci *xhci, const char *reason)
{
    if (xhci->failed)
        return;
    xhci->failed = true;
    xhci->operational->command = 0; /* so that it stops accessing memory */
    kprintf("usb: controller %u does not work any more: %s\n", xhci->ports->controller_number,
            reason);
}

static void wake_all(struct usb_device *device)
{
    wait_queue_wake_all(&device->control.finished);
    for (struct usb_interface *interface = device->interfaces; interface;
         interface = interface->next) {
        for (unsigned i = 0; i < interface->endpoint_count; i++)
            wait_queue_wake_all(&interface->endpoints[i].finished);
    }
}

static struct usb_endpoint *find_endpoint(struct usb_device *device, unsigned index)
{
    if (index == 1)
        return &device->control;
    for (struct usb_interface *interface = device->interfaces; interface;
         interface = interface->next) {
        for (unsigned i = 0; i < interface->endpoint_count; i++) {
            struct usb_endpoint *endpoint = &interface->endpoints[i];
            if (endpoint->ring.frame && endpoint_index(endpoint) == index)
                return endpoint;
        }
    }
    return NULL;
}

/* Let the controller start with the entries from `first` on, of which that one is held back. */
static void start(struct usb_endpoint *endpoint, unsigned first, unsigned last, size_t size)
{
    struct usb_device *device = endpoint->device;
    endpoint->busy = true;
    endpoint->first = first;
    endpoint->last = last;
    endpoint->result = RESULT_NONE;
    endpoint->transferred = size; /* unless we hear something else */
    memory_barrier();
    get_trb(&endpoint->ring, first)->control ^= TRB_CYCLE;
    memory_barrier();
    device->controller->doorbells[device->slot] = endpoint_index(endpoint);
}

static void start_listening(struct usb_endpoint *endpoint)
{
    unsigned index = push(&endpoint->ring, endpoint->buffer, endpoint->packet_size,
                          TRB_TYPE(TRB_NORMAL) | TRB_EVENT | TRB_SHORT, true);
    start(endpoint, index, index, endpoint->packet_size);
}

/* Something has arrived, or this has failed. */
static void on_received(struct usb_endpoint *endpoint)
{
    if (endpoint->result != RESULT_SUCCESS && endpoint->result != RESULT_SHORT) {
        /* It could be that the device is just being unplugged, so wait before trying again. */
        endpoint->broken = true;
        endpoint->repair_tick = timer_ticks_after(REPAIR_DELAY);
        endpoint->received(endpoint->context, NULL, 0);
        usb_wake_thread();
        return;
    }
    endpoint->failures = 0;
    endpoint->received(endpoint->context, phys_to_virt(endpoint->buffer), endpoint->transferred);
    start_listening(endpoint);
}

/* `left` is how much of its entry in the ring has not been transferred. */
static void on_transfer(struct usb_endpoint *endpoint, uint64_t address, unsigned result,
                        size_t left)
{
    const struct usb_ring *ring = &endpoint->ring;
    unsigned index = (unsigned)((address - ring->frame) / sizeof(struct trb));
    if (!endpoint->busy || address < ring->frame || index >= RING_SIZE - 1 ||
        distance(endpoint->first, index) > distance(endpoint->first, endpoint->last))
        return; /* this is about an earlier transfer */

    bool success = result == RESULT_SUCCESS || result == RESULT_SHORT;
    if (result == RESULT_SHORT || left > 0) {
        size_t total = 0;
        for (unsigned i = endpoint->first;; i = (i + 1) % (RING_SIZE - 1)) {
            volatile struct trb *trb = get_trb(ring, i);
            if (!(trb->control & TRB_IMMEDIATE))
                total += trb->status & TRB_LENGTH_MASK;
            if (i == index)
                break;
        }
        endpoint->transferred = total > left ? total - left : 0;
    }
    /* After its data, a request still has to be confirmed. */
    if (success && endpoint->type == USB_CONTROL && index != endpoint->last)
        return;
    endpoint->result = result;
    endpoint->busy = false;
    if (endpoint->received)
        on_received(endpoint);
    else
        wait_queue_wake_all(&endpoint->finished);
}

static void on_port_event(struct xhci *xhci, unsigned port)
{
    if (port == 0 || port > xhci->ports->port_count)
        return;
    /* If a device is gone, nobody should have to wait for it until its removal has its turn. */
    if (!(xhci->operational->ports[port - 1].status & PORT_CONNECTED)) {
        for (unsigned i = 1; i <= MAX_SLOTS; i++) {
            struct usb_device *device = xhci->devices[i], *top = device;
            while (top && top->hub)
                top = top->hub;
            if (top && top->port == port) {
                device->removed = true;
                wake_all(device);
            }
        }
    }
    usb_port_changed(xhci->ports, port);
}

static void on_event(struct xhci *xhci, const struct trb *event)
{
    unsigned result = event->status >> 24;
    unsigned slot = event->control >> TRB_SLOT_SHIFT;
    switch (event->control >> 10 & 0x3F) {
    case TRB_TRANSFER_EVENT: {
        struct usb_device *device = xhci->devices[slot];
        struct usb_endpoint *endpoint = NULL;
        if (device && !device->removed)
            endpoint = find_endpoint(device, event->control >> TRB_ENDPOINT_SHIFT & 0x1F);
        if (endpoint)
            on_transfer(endpoint, event->parameter, result, event->status & 0xFFFFFF);
        break;
    }
    case TRB_COMMAND_EVENT:
        if (!xhci->command_busy || event->parameter != xhci->commands.frame +
                                       xhci->command_index * sizeof(struct trb))
            break;
        xhci->command_result = result;
        xhci->command_slot = slot;
        xhci->command_busy = false;
        wait_queue_wake_all(&xhci->command_finished);
        break;
    case TRB_PORT_EVENT:
        on_port_event(xhci, event->parameter >> 24 & 0xFF);
        break;
    }
}

static void collect_events(struct xhci *xhci)
{
    struct usb_ring *ring = &xhci->events;
    if (xhci->failed)
        return;
    if (xhci->operational->status & (STATUS_FAILED | STATUS_BROKEN)) {
        fail(xhci, "it reports an internal error");
        return;
    }
    for (;;) {
        volatile struct trb *trb = get_trb(ring, ring->next);
        uint32_t control = trb->control;
        if ((control & TRB_CYCLE) != ring->cycle)
            break;
        memory_barrier();
        const struct trb event = { trb->parameter, trb->status, control };
        if (++ring->next == RING_SIZE) {
            ring->next = 0;
            ring->cycle ^= TRB_CYCLE;
        }
        on_event(xhci, &event);
    }
    uint64_t dequeue = ring->frame + ring->next * sizeof(struct trb);
    xhci->runtime->dequeue = low(dequeue) | DEQUEUE_BUSY;
    xhci->runtime->dequeue_high = high(dequeue);
}

static void on_interrupt(void)
{
    for (unsigned i = 0; i < controller_count; i++) {
        struct xhci *xhci = &controllers[i];
        if (!xhci->has_interrupts || !(xhci->operational->status & STATUS_INTERRUPT))
            continue;
        xhci->operational->status = STATUS_INTERRUPT;
        xhci->runtime->interrupt = INTERRUPT_ENABLED | INTERRUPT_PENDING;
        spin_acquire(&xhci->lock);
        collect_events(xhci);
        spin_release(&xhci->lock);
    }
}

/* --- Commands -------------------------------------------------------------- */

/* Run a command. Its result is one of enum result, or another number that also means that it has
 * failed. If `slot` is not NULL, the controller chooses one, and otherwise it is part of
 * `control`. */
static unsigned run_command(struct xhci *xhci, uint64_t parameter, uint32_t control,
                            uint8_t *slot)
{
    mutex_lock(&xhci->command_mutex);
    uint64_t deadline = timer_ticks_after(COMMAND_TIMEOUT);
    uint64_t flags = spin_lock(&xhci->lock);
    xhci->command_result = RESULT_NONE;
    if (!xhci->failed) {
        xhci->command_busy = true;
        xhci->command_index = push(&xhci->commands, parameter, 0, control, false);
        memory_barrier();
        xhci->doorbells[0] = 0;
    }
    while (xhci->command_busy && !xhci->failed) {
        collect_events(xhci);
        if (!xhci->command_busy)
            break;
        if (timer_ticks() >= deadline)
            fail(xhci, "it does not answer");
        else
            wait_queue_sleep_until(&xhci->command_finished, &xhci->lock,
                                   timer_ticks_after(RECHECK));
    }
    xhci->command_busy = false;
    unsigned result = xhci->command_result;
    if (slot)
        *slot = (uint8_t)xhci->command_slot;
    spin_unlock(&xhci->lock, flags);
    mutex_unlock(&xhci->command_mutex);
    return result;
}

static unsigned run_device_command(struct usb_device *device, enum trb_type type,
                                   uint64_t parameter, uint32_t control)
{
    return run_command(device->controller, parameter,
                       TRB_TYPE(type) | control | (uint32_t)device->slot << TRB_SLOT_SHIFT, NULL);
}

static unsigned run_endpoint_command(struct usb_endpoint *endpoint, enum trb_type type,
                                     uint64_t parameter)
{
    return run_device_command(endpoint->device, type, parameter,
                              endpoint_index(endpoint) << TRB_ENDPOINT_SHIFT);
}

/* --- Contexts -------------------------------------------------------------- */

static uint32_t *get_part(const struct xhci *xhci, uint64_t context, unsigned number)
{
    return (uint32_t *)phys_to_virt(context) + number * xhci->part_words;
}

/* Prepare the input context for a change of some parts, with what the controller already knows
 * about the device. The caller must have the mutex. */
static void prepare_input(struct usb_device *device, uint32_t removed, uint32_t added)
{
    struct xhci *xhci = device->controller;
    memset(phys_to_virt(xhci->input), 0, PAGE_SIZE);
    uint32_t *control = get_part(xhci, xhci->input, PART_CONTROL);
    control[0] = removed;
    control[1] = added;
    memcpy(get_part(xhci, xhci->input, PART_DEVICE), get_part(xhci, device->context, 0),
           xhci->part_words * sizeof(uint32_t));
    /* The state and the address are up to the controller. */
    get_part(xhci, xhci->input, PART_DEVICE)[3] = 0;
}

/* The time between two transfers as a power of two, in units of 125 us. Slower devices give it
 * in milliseconds instead. */
static uint32_t get_interval(const struct usb_endpoint *endpoint)
{
    if (endpoint->type != USB_INTERRUPT)
        return 0;
    unsigned interval = endpoint->interval ? endpoint->interval : 1;
    if (endpoint->device->speed >= USB_HIGH)
        return interval > 16 ? 15 : interval - 1;
    unsigned power = 3;
    while (interval >>= 1)
        power++;
    return power;
}

static void describe_endpoint(const struct usb_endpoint *endpoint)
{
    struct xhci *xhci = endpoint->device->controller;
    uint32_t *part = get_part(xhci, xhci->input, PART_DEVICE + endpoint_index(endpoint));
    uint32_t type = endpoint->type;
    if (endpoint->type == USB_CONTROL || endpoint->address & USB_IN)
        type += ENDPOINT_TYPE_IN;
    uint32_t average = AVERAGE_REQUEST, volume = 0;
    if (endpoint->type == USB_BULK)
        average = AVERAGE_BULK;
    if (endpoint->type == USB_INTERRUPT)
        average = volume = endpoint->packet_size * (endpoint->burst + 1u);
    uint64_t dequeue = endpoint->ring.frame + endpoint->ring.next * sizeof(struct trb);

    part[0] = get_interval(endpoint) << ENDPOINT_INTERVAL_SHIFT;
    part[1] = ENDPOINT_RETRIES | type << ENDPOINT_TYPE_SHIFT |
              (uint32_t)endpoint->burst << ENDPOINT_BURST_SHIFT |
              (uint32_t)endpoint->packet_size << ENDPOINT_SIZE_SHIFT;
    part[2] = low(dequeue) | endpoint->ring.cycle;
    part[3] = high(dequeue);
    part[4] = average | volume << ENDPOINT_VOLUME_SHIFT;
}

/* Tell the controller about an endpoint, and if it knows it already, that it has to start again
 * from the beginning. */
static int configure_endpoint(struct usb_endpoint *endpoint, bool is_known)
{
    struct usb_device *device = endpoint->device;
    struct xhci *xhci = device->controller;
    unsigned index = endpoint_index(endpoint);
    mutex_lock(&xhci->input_mutex);
    prepare_input(device, is_known ? 1u << index : 0, 1u << index | 1);
    uint32_t *part = get_part(xhci, xhci->input, PART_DEVICE);
    if (part[0] >> DEVICE_PARTS_SHIFT < index)
        part[0] = (part[0] & ((1u << DEVICE_PARTS_SHIFT) - 1)) | index << DEVICE_PARTS_SHIFT;
    describe_endpoint(endpoint);
    unsigned result = run_device_command(device, TRB_CONFIGURE, xhci->input, 0);
    mutex_unlock(&xhci->input_mutex);
    return result == RESULT_SUCCESS ? 0 : -EIO;
}

/* --- Transfers ------------------------------------------------------------- */

static bool is_usable(const struct usb_device *device)
{
    return !device->removed && !device->controller->failed;
}

/* After a transfer has failed, get the endpoint into a state in which it accepts new ones. */
static void restart(struct usb_endpoint *endpoint, unsigned result)
{
    if (!is_usable(endpoint->device))
        return;
    bool halted = result == RESULT_REFUSED || result == RESULT_NO_ANSWER ||
                  result == RESULT_BABBLE || result == RESULT_HUB_FAILED;
    /* If it cannot be stopped, it just has halted by itself. */
    if (result == RESULT_NONE &&
        run_endpoint_command(endpoint, TRB_STOP_ENDPOINT, 0) != RESULT_SUCCESS)
        halted = true;
    if (halted)
        run_endpoint_command(endpoint, TRB_RESET_ENDPOINT, 0);
    clear_ring(&endpoint->ring);
    run_endpoint_command(endpoint, TRB_SET_DEQUEUE, endpoint->ring.frame | endpoint->ring.cycle);
}

/* Start a transfer and wait until it is finished. Returns the number of bytes. */
static int64_t run_transfer(struct usb_endpoint *endpoint, unsigned first, unsigned last,
                            size_t size, uint64_t timeout)
{
    struct usb_device *device = endpoint->device;
    struct xhci *xhci = device->controller;
    uint64_t deadline = timer_ticks_after(timeout);
    uint64_t flags = spin_lock(&xhci->lock);
    if (is_usable(device))
        start(endpoint, first, last, size);
    while (is_usable(device)) {
        collect_events(xhci);
        if (!endpoint->busy || timer_ticks() >= deadline)
            break;
        wait_queue_sleep_until(&endpoint->finished, &xhci->lock, timer_ticks_after(RECHECK));
    }
    unsigned result = endpoint->busy || !is_usable(device) ? RESULT_NONE : endpoint->result;
    endpoint->busy = false;
    size_t transferred = endpoint->transferred;
    spin_unlock(&xhci->lock, flags);
    memory_barrier();

    if (result == RESULT_SUCCESS || result == RESULT_SHORT)
        return (int64_t)transferred;
    restart(endpoint, result);
    return result == RESULT_REFUSED ? -EPIPE : -EIO;
}

int usb_request(struct usb_device *device, uint8_t type, uint8_t request, uint16_t value,
                uint16_t index, void *data, size_t size)
{
    struct usb_ring *ring = &device->control.ring;
    bool in = type & USB_IN;
    if (size > USB_MAX_REQUEST)
        return -EINVAL;
    mutex_lock(&device->mutex);
    void *buffer = phys_to_virt(device->buffer);
    if (size > 0 && !in)
        memcpy(buffer, data, size);
    uint64_t setup = type | (uint64_t)request << 8 | (uint64_t)value << 16 |
                     (uint64_t)index << 32 | (uint64_t)size << 48;
    uint32_t kind = size == 0 ? 0 : in ? TRB_REQUEST_IN : TRB_REQUEST_OUT;
    unsigned first = push(ring, setup, sizeof(setup),
                          TRB_TYPE(TRB_REQUEST) | TRB_IMMEDIATE | kind, true);
    if (size > 0)
        push(ring, device->buffer, (uint32_t)size,
             TRB_TYPE(TRB_REQUEST_DATA) | (in ? TRB_IN | TRB_SHORT : 0), false);
    /* The confirmation goes the other way. */
    unsigned last = push(ring, 0, 0, TRB_TYPE(TRB_REQUEST_STATUS) | TRB_EVENT |
                                     (size > 0 && in ? 0 : TRB_IN), false);
    int result = (int)run_transfer(&device->control, first, last, size, REQUEST_TIMEOUT);
    if (result > 0 && in)
        memcpy(data, buffer, (size_t)result);
    mutex_unlock(&device->mutex);
    return result;
}

/* What the controller wants to know about the data that comes after an entry. */
static uint32_t count_left(const struct usb_endpoint *endpoint, size_t size, size_t done,
                           size_t piece)
{
    size_t left = 0;
    if (endpoint->device->controller->version < 0x100)
        left = (size - done) >> 10;
    else if (done + piece < size)
        left = (size + endpoint->packet_size - 1) / endpoint->packet_size -
               (done + piece) / endpoint->packet_size;
    return (uint32_t)(left < TRB_MAX_LEFT ? left : TRB_MAX_LEFT) << TRB_LEFT_SHIFT;
}

int64_t usb_transfer(struct usb_endpoint *endpoint, const uint64_t *frames, size_t size,
                     uint64_t timeout)
{
    unsigned first = 0, last = 0;
    size_t done = 0;
    do {
        size_t piece = PAGE_SIZE - *frames % PAGE_SIZE;
        if (piece > size - done)
            piece = size - done;
        bool is_last = done + piece == size;
        uint32_t control = TRB_TYPE(TRB_NORMAL) | (is_last ? TRB_EVENT : TRB_CHAIN) |
                           (endpoint->address & USB_IN ? TRB_SHORT : 0);
        last = push(&endpoint->ring, *frames++,
                    (uint32_t)piece | count_left(endpoint, size, done, piece), control,
                    done == 0);
        if (done == 0)
            first = last;
        done += piece;
    } while (done < size);
    return run_transfer(endpoint, first, last, size, timeout);
}

uint64_t usb_allocate_frame(const struct usb_device *device)
{
    return allocate_frame(device->controller);
}

int usb_open(struct usb_endpoint *endpoint)
{
    struct xhci *xhci = endpoint->device->controller;
    struct usb_ring ring;
    if (!create_ring(xhci, &ring))
        return -ENOMEM;
    uint64_t flags = spin_lock(&xhci->lock);
    endpoint->ring = ring;
    spin_unlock(&xhci->lock, flags);
    return configure_endpoint(endpoint, false);
}

int usb_reset_endpoint(struct usb_endpoint *endpoint)
{
    /* The endpoint has been stopped when the transfer failed, or is not doing anything. */
    enum { FEATURE_HALTED = 0 };
    int error = usb_request(endpoint->device, USB_TO_ENDPOINT, USB_CLEAR_FEATURE, FEATURE_HALTED,
                            endpoint->address, NULL, 0);
    /* Some devices do not know this request, but then they do not need it either. */
    if (error < 0 && error != -EPIPE)
        return error;
    run_endpoint_command(endpoint, TRB_STOP_ENDPOINT, 0);
    clear_ring(&endpoint->ring);
    return configure_endpoint(endpoint, true);
}

int usb_listen(struct usb_endpoint *endpoint,
               void (*received)(void *context, const uint8_t *data, size_t size), void *context)
{
    struct xhci *xhci = endpoint->device->controller;
    endpoint->buffer = allocate_frame(xhci);
    if (!endpoint->buffer)
        return -ENOMEM;
    uint64_t flags = spin_lock(&xhci->lock);
    endpoint->received = received;
    endpoint->context = context;
    if (is_usable(endpoint->device))
        start_listening(endpoint);
    spin_unlock(&xhci->lock, flags);
    return 0;
}

/* --- Maintenance ----------------------------------------------------------- */

static void repair(struct usb_endpoint *endpoint)
{
    struct xhci *xhci = endpoint->device->controller;
    restart(endpoint, endpoint->result);
    int error = usb_reset_endpoint(endpoint);
    uint64_t flags = spin_lock(&xhci->lock);
    endpoint->broken = false;
    if (is_usable(endpoint->device)) {
        if (++endpoint->failures > MAX_REPAIRS) {
            kprintf("usb: %s: this device does not work any more\n", endpoint->device->name);
        } else if (error) {
            endpoint->broken = true;
            endpoint->result = RESULT_SUCCESS; /* it is stopped, so there is less to do */
            endpoint->repair_tick = timer_ticks_after(REPAIR_DELAY);
        } else {
            start_listening(endpoint);
        }
    }
    spin_unlock(&xhci->lock, flags);
}

/* Returns whether there are more to be repaired later. */
static bool repair_endpoints(struct usb_device *device)
{
    bool more = false;
    for (struct usb_interface *interface = device->interfaces; interface;
         interface = interface->next) {
        for (unsigned i = 0; i < interface->endpoint_count; i++) {
            struct usb_endpoint *endpoint = &interface->endpoints[i];
            if (endpoint->broken && timer_ticks() >= endpoint->repair_tick)
                repair(endpoint);
            more |= endpoint->broken;
        }
    }
    return more;
}

bool xhci_maintain(void)
{
    bool soon = false;
    for (unsigned i = 0; i < controller_count; i++) {
        struct xhci *xhci = &controllers[i];
        uint64_t flags = spin_lock(&xhci->lock);
        collect_events(xhci);
        spin_unlock(&xhci->lock, flags);
        if (xhci->failed)
            continue;
        soon |= !xhci->has_interrupts;
        /* Only the thread that runs this adds and removes devices. */
        for (unsigned slot = 1; slot <= MAX_SLOTS; slot++) {
            if (xhci->devices[slot] && !xhci->devices[slot]->removed)
                soon |= repair_endpoints(xhci->devices[slot]);
        }
    }
    return soon;
}

/* --- Devices --------------------------------------------------------------- */

/* Fill in where a device is and how it is reached. */
static void describe_device(struct usb_device *device)
{
    struct xhci *xhci = device->controller;
    uint32_t route = 0, translator = 0;
    struct usb_device *top = device;
    for (; top->hub; top = top->hub) {
        route = route << 4 | (top->port < 15 ? top->port : 15);
        /* The last fast hub on the way talks to slow devices for the controller. */
        if (device->speed < USB_HIGH && top->hub->speed == USB_HIGH && !translator)
            translator = top->hub->slot | top->port << DEVICE_HUB_PORT_SHIFT;
    }
    uint32_t *part = get_part(xhci, xhci->input, PART_DEVICE);
    part[0] = route | (uint32_t)device->speed << DEVICE_SPEED_SHIFT | 1u << DEVICE_PARTS_SHIFT;
    part[1] = top->port << DEVICE_ROOT_PORT_SHIFT;
    part[2] = translator;
}

static uint16_t default_packet_size(enum usb_speed speed)
{
    return speed >= USB_SUPER ? 512 : speed == USB_HIGH ? 64 : 8;
}

int xhci_add_device(struct usb_device *device)
{
    struct xhci *xhci = device->controller;
    device->control = (struct usb_endpoint){
        .device = device,
        .type = USB_CONTROL,
        .packet_size = default_packet_size(device->speed),
    };
    device->context = allocate_frame(xhci);
    device->buffer = allocate_frame(xhci);
    if (!device->context || !device->buffer || !create_ring(xhci, &device->control.ring))
        return -ENOMEM;
    uint8_t slot;
    if (run_command(xhci, 0, TRB_TYPE(TRB_ENABLE_SLOT), &slot) != RESULT_SUCCESS)
        return -EIO;
    device->slot = slot;
    xhci->contexts[slot] = device->context;
    uint64_t flags = spin_lock(&xhci->lock);
    xhci->devices[slot] = device;
    spin_unlock(&xhci->lock, flags);

    mutex_lock(&xhci->input_mutex);
    prepare_input(device, 0, 3);
    describe_device(device);
    describe_endpoint(&device->control);
    unsigned result = run_device_command(device, TRB_SET_ADDRESS, xhci->input, 0);
    mutex_unlock(&xhci->input_mutex);
    return result == RESULT_SUCCESS ? 0 : -EIO;
}

int xhci_set_packet_size(struct usb_device *device, uint16_t size)
{
    struct xhci *xhci = device->controller;
    device->control.packet_size = size;
    mutex_lock(&xhci->input_mutex);
    prepare_input(device, 0, 2);
    describe_endpoint(&device->control);
    unsigned result = run_device_command(device, TRB_EVALUATE, xhci->input, 0);
    mutex_unlock(&xhci->input_mutex);
    return result == RESULT_SUCCESS ? 0 : -EIO;
}

int xhci_set_hub(struct usb_device *device, unsigned port_count, unsigned think_time)
{
    struct xhci *xhci = device->controller;
    mutex_lock(&xhci->input_mutex);
    prepare_input(device, 0, 1);
    uint32_t *part = get_part(xhci, xhci->input, PART_DEVICE);
    part[0] |= DEVICE_IS_HUB;
    part[1] |= port_count << DEVICE_PORTS_SHIFT;
    if (device->speed == USB_HIGH)
        part[2] |= think_time << DEVICE_THINK_SHIFT;
    unsigned result = run_device_command(device, TRB_CONFIGURE, xhci->input, 0);
    mutex_unlock(&xhci->input_mutex);
    return result == RESULT_SUCCESS ? 0 : -EIO;
}

void xhci_abort_device(struct usb_device *device)
{
    uint64_t flags = spin_lock(&device->controller->lock);
    device->removed = true;
    wake_all(device);
    spin_unlock(&device->controller->lock, flags);
}

static void close_endpoint(struct usb_endpoint *endpoint)
{
    free_frame(endpoint->ring.frame);
    free_frame(endpoint->buffer);
}

void xhci_remove_device(struct usb_device *device)
{
    struct xhci *xhci = device->controller;
    if (device->slot) {
        /* Nothing may be in progress when the slot is given back. */
        for (struct usb_interface *interface = device->interfaces; interface;
             interface = interface->next) {
            for (unsigned i = 0; i < interface->endpoint_count; i++) {
                if (interface->endpoints[i].ring.frame)
                    run_endpoint_command(&interface->endpoints[i], TRB_STOP_ENDPOINT, 0);
            }
        }
        run_device_command(device, TRB_DISABLE_SLOT, 0, 0);
        uint64_t flags = spin_lock(&xhci->lock);
        xhci->devices[device->slot] = NULL;
        spin_unlock(&xhci->lock, flags);
        xhci->contexts[device->slot] = 0;
    }
    for (struct usb_interface *interface = device->interfaces; interface;
         interface = interface->next) {
        for (unsigned i = 0; i < interface->endpoint_count; i++)
            close_endpoint(&interface->endpoints[i]);
    }
    close_endpoint(&device->control);
    free_frame(device->context);
    free_frame(device->buffer);
}

/* --- Ports ----------------------------------------------------------------- */

static int read_port(struct usb_hub *hub, unsigned port, struct usb_port_status *status)
{
    if (hub->controller->failed)
        return -EIO;
    if (port == 0) {
        *status = (struct usb_port_status){ 0 };
        return 0;
    }
    volatile uint32_t *port_status = &hub->controller->operational->ports[port - 1].status;
    uint32_t value = *port_status;
    *port_status = value & (PORT_KEEP | PORT_CHANGES);
    *status = (struct usb_port_status){
        .connected = value & PORT_CONNECTED,
        .enabled = value & PORT_ENABLED,
        .was_changed = value & PORT_CONNECT_CHANGE,
    };
    return 0;
}

static int reset_port(struct usb_hub *hub, unsigned port, enum usb_speed *speed)
{
    if (hub->controller->failed)
        return -EIO;
    volatile uint32_t *port_status = &hub->controller->operational->ports[port - 1].status;
    uint32_t value = *port_status, link = value >> PORT_LINK_SHIFT & 0x0F;
    bool warm = link == LINK_INACTIVE || link == LINK_COMPLIANCE;
    *port_status = (value & PORT_KEEP) | (warm ? PORT_WARM_RESET : PORT_RESET);
    uint64_t deadline = timer_ticks_after(PORT_TIMEOUT);
    while (!((value = *port_status) & PORT_RESET_CHANGE) || value & PORT_RESET) {
        if (timer_ticks() >= deadline)
            return -EIO;
        thread_pause(RECHECK);
    }
    *port_status = (value & PORT_KEEP) | (value & PORT_CHANGES & ~PORT_CONNECT_CHANGE);
    if (value & PORT_CONNECT_CHANGE) /* no event tells about it while others are pending */
        usb_port_changed(hub, port);
    if (!(value & PORT_ENABLED))
        return -EIO;
    *speed = value >> PORT_SPEED_SHIFT & 0x0F;
    return *speed ? 0 : -EIO;
}

static const struct usb_hub_operations port_operations = {
    .read_port = read_port,
    .reset_port = reset_port,
};

/* --- Set-up ---------------------------------------------------------------- */

static bool wait_for(const volatile uint32_t *value, uint32_t mask, uint32_t wanted,
                     uint64_t milliseconds)
{
    uint64_t deadline = timer_ticks_after(milliseconds);
    while ((*value & mask) != wanted) {
        if (timer_ticks() >= deadline)
            return false;
        thread_pause(RECHECK);
    }
    return true;
}

/* The firmware may be using the controller, for example to offer a USB keyboard to old systems
 * as if it was a PS/2 one. Make it stop that. */
static void take_over(volatile uint8_t *registers, uint64_t size, uint32_t capabilities)
{
    uint64_t offset = 0, step = (capabilities >> 16) * 4ul;
    while (step > 0 && offset + step + 8 <= size) {
        offset += step;
        volatile uint32_t *capability = (volatile uint32_t *)(registers + offset);
        uint32_t value = *capability;
        if ((value & 0xFF) == EXTENDED_LEGACY) {
            *capability = value | LEGACY_SYSTEM_OWNS;
            wait_for(capability, LEGACY_FIRMWARE_OWNS, 0, HANDOFF_TIMEOUT);
            capability[1] = (capability[1] & LEGACY_CONTROL_KEEP) | LEGACY_CONTROL_EVENTS;
            return;
        }
        step = (value >> 8 & 0xFF) * 4ul;
    }
}

static bool reset_controller(volatile struct operational_registers *operational)
{
    operational->command &= ~(COMMAND_RUN | COMMAND_INTERRUPTS);
    if (!wait_for(&operational->status, STATUS_HALTED, STATUS_HALTED, HALT_TIMEOUT))
        return false;
    operational->command = COMMAND_RESET;
    thread_pause(RESET_SETTLING); /* some must not be accessed immediately */
    return wait_for(&operational->command, COMMAND_RESET, 0, RESET_TIMEOUT) &&
           wait_for(&operational->status, STATUS_NOT_READY, 0, RESET_TIMEOUT);
}

/* Give the controller the memory that it wants for itself. */
static bool create_scratchpads(struct xhci *xhci, uint32_t parameters)
{
    size_t count = (parameters >> 21 & 0x1F) << 5 | parameters >> 27;
    if (count == 0)
        return true;
    uint64_t list = allocate_frame(xhci);
    if (!list || count > MAX_SCRATCHPADS)
        return false;
    uint64_t *scratchpads = phys_to_virt(list);
    for (size_t i = 0; i < count; i++) {
        scratchpads[i] = allocate_frame(xhci);
        if (!scratchpads[i])
            return false;
    }
    xhci->contexts[0] = list;
    return true;
}

/* Create everything that the controller needs in memory, and tell it where that is. */
static bool set_up_memory(struct xhci *xhci, uint32_t scratchpad_parameters)
{
    uint64_t contexts = allocate_frame(xhci), segments = allocate_frame(xhci);
    xhci->input = allocate_frame(xhci);
    if (!contexts || !segments || !xhci->input || !create_ring(xhci, &xhci->commands) ||
        !create_ring(xhci, &xhci->events))
        return false;
    xhci->contexts = phys_to_virt(contexts);
    if (!create_scratchpads(xhci, scratchpad_parameters))
        return false;
    *(struct ring_segment *)phys_to_virt(segments) = (struct ring_segment){
        .address = xhci->events.frame,
        .size = RING_SIZE,
    };
    memory_barrier();

    xhci->operational->contexts = low(contexts);
    xhci->operational->contexts_high = high(contexts);
    xhci->operational->command_ring = low(xhci->commands.frame) | xhci->commands.cycle;
    xhci->operational->command_ring_high = high(xhci->commands.frame);
    xhci->runtime->segment_count = 1;
    xhci->runtime->dequeue = low(xhci->events.frame) | DEQUEUE_BUSY;
    xhci->runtime->dequeue_high = high(xhci->events.frame);
    xhci->runtime->segments = low(segments);
    xhci->runtime->segments_high = high(segments);
    return true;
}

static void switch_ports_on(struct xhci *xhci)
{
    for (unsigned i = 0; i < xhci->ports->port_count; i++) {
        volatile uint32_t *status = &xhci->operational->ports[i].status;
        if (!(*status & PORT_POWER))
            *status = (*status & PORT_KEEP) | PORT_POWER;
    }
    thread_pause(PORT_POWER_TIME);
}

/* Returns NULL, or why the controller cannot be used. */
static const char *set_up(struct xhci *xhci, const struct pci_function *function)
{
    uint64_t size, address = pci_memory_address(function, 0, &size);
    if (!address)
        return "the firmware has not set it up";
    volatile uint8_t *registers = vmm_map_device(address, size);
    if (!registers)
        return "memory is exhausted";
    pci_enable(function, PCI_COMMAND_MEMORY | PCI_COMMAND_BUS_MASTER);

    volatile struct capability_registers *capability = (void *)registers;
    uint32_t parameters = capability->parameters[0], capabilities = capability->capabilities;
    uint32_t slots = parameters & 0xFF, port_count = parameters >> 24;
    xhci->version = capability->version;
    xhci->only_32_bit = !(capabilities & CAPABILITY_64_BIT);
    xhci->part_words = capabilities & CAPABILITY_LARGE_CONTEXTS ? 16 : 8;
    xhci->operational = (void *)(registers + capability->length);
    xhci->runtime = (void *)(registers + (capability->runtime_offset & ~0x1Fu));
    xhci->doorbells = (void *)(registers + (capability->doorbell_offset & ~0x3u));

    take_over(registers, size, capabilities);
    if (!reset_controller(xhci->operational))
        return "it cannot be reset";
    if (!(xhci->operational->page_sizes & PAGE_SIZE_4K))
        return "it needs larger pages";
    xhci->ports = usb_create_hub(port_count);
    if (!xhci->ports || !set_up_memory(xhci, capability->parameters[1]))
        return "memory is exhausted";
    xhci->ports->operations = &port_operations;
    xhci->ports->controller = xhci;
    xhci->ports->controller_number = controller_count + 1;
    xhci->operational->configuration = slots;
    return NULL;
}

static void check_function(const struct pci_function *function)
{
    unsigned interface = pci_read(function, PCI_CLASS) >> 8 & 0xFF;
    kprintf("usb: controller at PCI %02x:%02x.%u\n", function->bus, function->device,
            function->number);
    const char *problem = NULL;
    if (interface != INTERFACE_XHCI)
        problem = "it is of an older kind than xHCI";
    else if (controller_count == MAX_CONTROLLERS)
        problem = "there are too many";
    struct xhci *xhci = &controllers[controller_count];
    if (!problem)
        problem = set_up(xhci, function);
    if (problem) {
        kprintf("usb: ignoring it, as %s\n", problem);
        return;
    }
    controller_count++;

    unsigned irq = pci_interrupt_line(function);
    if (irq) {
        xhci->has_interrupts = true;
        irq_register(irq, on_interrupt);
        xhci->runtime->moderation = MODERATION;
        xhci->runtime->interrupt = INTERRUPT_ENABLED | INTERRUPT_PENDING;
    } else {
        kprintf("usb: it has no interrupt line, so it will be slow\n");
    }
    xhci->operational->command = COMMAND_RUN | (irq ? COMMAND_INTERRUPTS : 0);
    if (!wait_for(&xhci->operational->status, STATUS_HALTED, 0, HALT_TIMEOUT)) {
        uint64_t flags = spin_lock(&xhci->lock);
        fail(xhci, "it does not start");
        spin_unlock(&xhci->lock, flags);
        return;
    }
    switch_ports_on(xhci);
    usb_add_hub(xhci->ports);
}

bool xhci_init(void)
{
    pci_find(CLASS_USB, check_function);
    return controller_count > 0;
}
