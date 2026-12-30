#include <stddef.h>
#include <stdint.h>

#include "arch/x86_64/timer.h"
#include "drivers/keys.h"
#include "drivers/usb/usb.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "proc/spinlock.h"
#include "proc/thread.h"

/*
 * USB keyboards. They send a report with all keys that are held down whenever that changes. There
 * is a simple format for it, which was made for the BIOS and which nearly all keyboards know.
 * Unlike PS/2 keyboards, they leave it to us to repeat a key that is held down.
 */

#define CLASS_INPUT       0x03
#define SUBCLASS_BOOT     0x01 /* knows the simple format */
#define PROTOCOL_KEYBOARD 0x01

#define REQUEST_SET_IDLE     0x0A
#define REQUEST_SET_PROTOCOL 0x0B
#define IDLE_FOREVER         0 /* only send reports if something changes */
#define PROTOCOL_BOOT        0 /* use the simple format */

#define REPORT_KEYS 6

struct report {
    uint8_t modifiers; /* a bit for each */
    uint8_t reserved;
    uint8_t keys[REPORT_KEYS]; /* in no order; 0 if there are fewer */
};

#define KEY_TOO_MANY 0x01 /* in place of all keys, if the keyboard cannot tell which they are */
#define FIRST_KEY    0x04

/* In milliseconds. */
#define REPEAT_DELAY    400
#define REPEAT_INTERVAL 33

/* The scancodes that a PS/2 keyboard would send for the keys, with EXTENDED added to extended
 * ones. */
#define EXTENDED 0x80

static const uint8_t scancodes[] = {
    [0x04] = 0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32, /* A-M */
    [0x11] = 0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C, /* N-Z */
    [0x1E] = 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, /* 1-9 and 0 */
    [0x28] = 0x1C, 0x01, 0x0E, 0x0F, 0x39, /* Enter, Escape, Backspace, Tab, space */
    [0x2D] = 0x0C, 0x0D, 0x1A, 0x1B, 0x2B, 0x2B, /* - = [ ] \ and what is there in Europe */
    [0x33] = 0x27, 0x28, 0x29, 0x33, 0x34, 0x35, /* ; ' ` , . / */
    [0x39] = 0x3A, /* Caps Lock */
    [0x49] = 0x52 | EXTENDED, 0x47 | EXTENDED, 0x49 | EXTENDED, /* Insert, Home, Page Up */
    [0x4C] = 0x53 | EXTENDED, 0x4F | EXTENDED, 0x51 | EXTENDED, /* Delete, End, Page Down */
    [0x4F] = 0x4D | EXTENDED, 0x4B | EXTENDED, /* Right, Left */
    [0x51] = 0x50 | EXTENDED, 0x48 | EXTENDED, /* Down, Up */
    [0x54] = 0x35 | EXTENDED, 0x37, 0x4A, 0x4E, 0x1C | EXTENDED, /* keypad: / * - + Enter */
    [0x59] = 0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49, 0x52, 0x53, /* 1-9 0 . */
    [0x64] = 0x56, /* the additional key next to the left Shift */
};

#define SCANCODE_CAPS_LOCK 0x3A

/* The same for the modifiers: Ctrl, Shift, and two that have no meaning here. */
static const uint8_t modifier_scancodes[8] = {
    0x1D, 0x2A, 0, 0, 0x1D | EXTENDED, 0x36, 0, 0
};

struct keyboard {
    struct spinlock lock; /* protects the rest */
    struct keys keys;
    struct report last;
    uint8_t repeating; /* the scancode of the key that was pressed last, if it is still held */
    uint64_t repeat_tick;
    struct wait_queue changed; /* when the two above do, or the last one */
    bool removed;
};

/* --- Keys; all need the lock ----------------------------------------------- */

static void change_key(struct keyboard *keyboard, uint8_t scancode, bool pressed)
{
    if (scancode)
        keys_handle(&keyboard->keys, scancode & ~EXTENDED, scancode & EXTENDED, pressed);
}

static uint8_t get_scancode(uint8_t key)
{
    return key < sizeof(scancodes) ? scancodes[key] : 0;
}

static bool contains(const struct report *report, uint8_t key)
{
    for (size_t i = 0; i < REPORT_KEYS; i++) {
        if (report->keys[i] == key)
            return true;
    }
    return false;
}

static void handle_report(struct keyboard *keyboard, const struct report *report)
{
    const struct report last = keyboard->last;
    keyboard->last = *report;
    for (size_t i = 0; i < sizeof(modifier_scancodes); i++) {
        if ((report->modifiers ^ last.modifiers) & 1u << i)
            change_key(keyboard, modifier_scancodes[i], report->modifiers & 1u << i);
    }
    for (size_t i = 0; i < REPORT_KEYS; i++) {
        uint8_t key = last.keys[i], scancode = get_scancode(key);
        if (key < FIRST_KEY || contains(report, key))
            continue;
        change_key(keyboard, scancode, false);
        if (keyboard->repeating == scancode)
            keyboard->repeating = 0;
    }
    for (size_t i = 0; i < REPORT_KEYS; i++) {
        uint8_t key = report->keys[i], scancode = get_scancode(key);
        if (key < FIRST_KEY || contains(&last, key))
            continue;
        change_key(keyboard, scancode, true);
        keyboard->repeating = scancode == SCANCODE_CAPS_LOCK ? 0 : scancode;
        keyboard->repeat_tick = timer_ticks_after(REPEAT_DELAY);
    }
}

static void on_report(void *context, const uint8_t *data, size_t size)
{
    struct keyboard *keyboard = context;
    struct report report = { 0 }; /* if something went wrong, no key counts as held down */
    if (size > 0 && size < sizeof(report))
        return;
    if (size > 0)
        memcpy(&report, data, sizeof(report));
    if (contains(&report, KEY_TOO_MANY))
        return;
    spin_acquire(&keyboard->lock);
    handle_report(keyboard, &report);
    spin_release(&keyboard->lock);
    wait_queue_wake_all(&keyboard->changed);
}

/* A thread for each keyboard. It frees the memory at the end. */
static void repeat(void *argument)
{
    struct keyboard *keyboard = argument;
    uint64_t flags = spin_lock(&keyboard->lock);
    while (!keyboard->removed) {
        if (!keyboard->repeating) {
            wait_queue_sleep(&keyboard->changed, &keyboard->lock);
        } else if (timer_ticks() < keyboard->repeat_tick) {
            wait_queue_sleep_until(&keyboard->changed, &keyboard->lock, keyboard->repeat_tick);
        } else {
            change_key(keyboard, keyboard->repeating, true);
            keyboard->repeat_tick = timer_ticks_after(REPEAT_INTERVAL);
        }
    }
    spin_unlock(&keyboard->lock, flags);
    kfree(keyboard);
}

/* --- The driver ------------------------------------------------------------ */

static bool matches(const struct usb_interface *interface)
{
    return interface->class == CLASS_INPUT && interface->subclass == SUBCLASS_BOOT &&
           interface->protocol == PROTOCOL_KEYBOARD;
}

static void detach(struct usb_interface *interface)
{
    struct keyboard *keyboard = interface->data;
    uint64_t flags = spin_lock(&keyboard->lock);
    keyboard->removed = true;
    wait_queue_wake_all(&keyboard->changed);
    spin_unlock(&keyboard->lock, flags);
}

static bool attach(struct usb_interface *interface)
{
    struct usb_device *device = interface->device;
    struct usb_endpoint *endpoint = usb_find_endpoint(interface, USB_INTERRUPT, USB_IN);
    if (!endpoint || endpoint->packet_size < sizeof(struct report) || usb_open(endpoint) != 0) {
        kprintf("usb: %s: this keyboard does not work\n", device->name);
        return false;
    }
    /* Some keyboards do not know these requests, but then they usually do it anyway. */
    usb_request(device, USB_CLASS | USB_TO_INTERFACE, REQUEST_SET_PROTOCOL, PROTOCOL_BOOT,
                interface->number, NULL, 0);
    usb_request(device, USB_CLASS | USB_TO_INTERFACE, REQUEST_SET_IDLE, IDLE_FOREVER,
                interface->number, NULL, 0);

    struct keyboard *keyboard = kmalloc(sizeof(*keyboard));
    if (keyboard) {
        *keyboard = (struct keyboard){ .keys.typed = usb_typed };
        interface->data = keyboard;
        if (!thread_create("usb keyboard", repeat, keyboard)) {
            kfree(keyboard);
            keyboard = NULL;
        }
    }
    if (!keyboard) {
        kprintf("usb: %s: out of memory for this keyboard\n", device->name);
        return false;
    }
    if (usb_listen(endpoint, on_report, keyboard) != 0) {
        kprintf("usb: %s: out of memory for this keyboard\n", device->name);
        detach(interface);
        return false;
    }
    kprintf("usb: %s: keyboard\n", device->name);
    return true;
}

const struct usb_driver usb_keyboard_driver = {
    .matches = matches,
    .attach = attach,
    .detach = detach,
};
