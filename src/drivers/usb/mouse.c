#include <stddef.h>
#include <stdint.h>

#include "drivers/input.h"
#include "drivers/usb/usb.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"

/*
 * USB mice, and other devices that move the pointer, such as tablets and the touchpads that are
 * like a mouse. Each kind has its own format for its reports, and describes it in a report
 * descriptor: a list of items, some of which set properties, and others that add fields with the
 * properties set so far.
 */

#define CLASS_INPUT 0x03

#define DESCRIPTOR_REPORT      0x22
#define DESCRIPTOR_SIZE        1024
#define REQUEST_SET_IDLE       0x0A
#define REQUEST_SET_PROTOCOL   0x0B
#define IDLE_FOREVER           0 /* only send reports if something changes */
#define PROTOCOL_REPORT        1 /* use the described format, not the simple one for the BIOS */

/* --- Report descriptors ---------------------------------------------------- */

/* The first byte of an item, without the lowest two bits, which are for the size of its value. */
#define ITEM_INPUT          0x80
#define ITEM_OUTPUT         0x90
#define ITEM_FEATURE        0xB0
#define ITEM_COLLECTION     0xA0
#define ITEM_END_COLLECTION 0xC0
#define ITEM_USAGE_PAGE     0x04
#define ITEM_MINIMUM        0x14
#define ITEM_MAXIMUM        0x24
#define ITEM_REPORT_SIZE    0x74
#define ITEM_REPORT_ID      0x84
#define ITEM_REPORT_COUNT   0x94
#define ITEM_USAGE          0x08
#define ITEM_USAGE_MINIMUM  0x18
#define ITEM_USAGE_MAXIMUM  0x28
#define ITEM_LONG           0xFE /* all of the first byte */

/* The value of ITEM_INPUT. */
#define INPUT_CONSTANT 0x01 /* there just to fill the space */
#define INPUT_VARIABLE 0x02 /* the field is a value, and not one item of a list */
#define INPUT_RELATIVE 0x04

/* Usages say what a field means. The upper half is the usage page. */
#define USAGE_POINTER 0x00010001
#define USAGE_MOUSE   0x00010002
#define USAGE_X       0x00010030
#define USAGE_Y       0x00010031
#define USAGE_WHEEL   0x00010038
#define USAGE_BUTTONS 0x00090001 /* the first one; they are left, right and middle */

#define MAX_USAGES 16
#define BUTTONS    3

struct field {
    unsigned offset, size; /* in bits; the size is 0 if there is no such field */
    int32_t minimum, maximum;
    bool relative;
};

struct mouse {
    bool has_id; /* the first byte of a report says which kind it is */
    uint8_t id;  /* of the kind that we want */
    struct field x, y, wheel, buttons[BUTTONS];
};

struct parser {
    /* Properties that stay until they are changed. */
    uint32_t usage_page;
    int32_t minimum, maximum;
    unsigned size, count;
    uint8_t id;

    /* Those that are only for the next field or collection. */
    uint32_t usages[MAX_USAGES];
    unsigned usage_count;
    uint32_t usage_minimum, usage_maximum;

    unsigned depth;             /* how many collections we are in */
    bool in_mouse;              /* the outermost one describes a mouse */
    unsigned offsets[UINT8_MAX + 1]; /* the end of what is known of each kind of report */
};

static uint32_t get_usage(const struct parser *parser, unsigned index)
{
    if (parser->usage_count > 0) /* the last one is for all that remain */
        return parser->usages[index < parser->usage_count ? index : parser->usage_count - 1];
    uint32_t usage = parser->usage_minimum + index;
    return usage <= parser->usage_maximum ? usage : 0;
}

/* Returns the place for a field, or NULL if it is of no interest. */
static struct field *find_field(struct mouse *mouse, uint32_t usage)
{
    switch (usage) {
    case USAGE_X:     return &mouse->x;
    case USAGE_Y:     return &mouse->y;
    case USAGE_WHEEL: return &mouse->wheel;
    }
    if (usage >= USAGE_BUTTONS && usage < USAGE_BUTTONS + BUTTONS)
        return &mouse->buttons[usage - USAGE_BUTTONS];
    return NULL;
}

static void add_fields(struct parser *parser, struct mouse *mouse, uint32_t flags)
{
    unsigned offset = parser->offsets[parser->id];
    parser->offsets[parser->id] += parser->size * parser->count;
    if (!parser->in_mouse || flags & INPUT_CONSTANT || !(flags & INPUT_VARIABLE) ||
        parser->size == 0 || parser->size > 32)
        return;
    for (unsigned i = 0; i < parser->count; i++, offset += parser->size) {
        struct field *field = find_field(mouse, get_usage(parser, i));
        bool is_first = mouse->x.size == 0 && mouse->y.size == 0 && mouse->buttons[0].size == 0;
        if (!field || field->size > 0 || (!is_first && mouse->id != parser->id))
            continue;
        mouse->id = parser->id;
        *field = (struct field){
            .offset = offset,
            .size = parser->size,
            .minimum = parser->minimum,
            .maximum = parser->maximum,
            .relative = flags & INPUT_RELATIVE,
        };
    }
}

static void handle_item(struct parser *parser, struct mouse *mouse, uint8_t type, uint32_t value,
                        int32_t signed_value, unsigned value_size)
{
    /* A usage can include its page. */
    uint32_t usage = value_size == 4 ? value : parser->usage_page << 16 | value;
    switch (type) {
    case ITEM_USAGE_PAGE:
        parser->usage_page = value;
        return;
    case ITEM_MINIMUM:
        parser->minimum = signed_value;
        return;
    case ITEM_MAXIMUM:
        /* Some mean an unsigned number, and forget to make it one byte longer. */
        parser->maximum = parser->minimum >= 0 ? (int32_t)value : signed_value;
        return;
    case ITEM_REPORT_SIZE:
        parser->size = value & 0xFF;
        return;
    case ITEM_REPORT_COUNT:
        parser->count = value & 0xFFF;
        return;
    case ITEM_REPORT_ID:
        parser->id = (uint8_t)value;
        mouse->has_id = true;
        return;
    case ITEM_USAGE:
        if (parser->usage_count < MAX_USAGES)
            parser->usages[parser->usage_count++] = usage;
        return;
    case ITEM_USAGE_MINIMUM:
        parser->usage_minimum = usage;
        return;
    case ITEM_USAGE_MAXIMUM:
        parser->usage_maximum = usage;
        return;
    case ITEM_COLLECTION:
        if (parser->depth++ == 0) {
            usage = get_usage(parser, 0);
            parser->in_mouse = usage == USAGE_MOUSE || usage == USAGE_POINTER;
        }
        break;
    case ITEM_END_COLLECTION:
        if (parser->depth > 0)
            parser->depth--;
        break;
    case ITEM_INPUT:
        add_fields(parser, mouse, value);
        break;
    case ITEM_OUTPUT:
    case ITEM_FEATURE:
        break;
    default:
        return;
    }
    parser->usage_count = 0;
    parser->usage_minimum = parser->usage_maximum = 0;
}

/* Find out where in its reports a device has what we need. Returns false if it is no mouse. */
static bool parse_descriptor(struct parser *parser, const uint8_t *data, size_t size,
                             struct mouse *mouse)
{
    for (size_t at = 0; at < size;) {
        uint8_t first = data[at++];
        if (first == ITEM_LONG) {
            if (at < size)
                at += 2u + data[at];
            continue;
        }
        unsigned value_size = first & 3 ? 1u << ((first & 3) - 1) : 0;
        if (value_size > size - at)
            break;
        uint32_t value = 0;
        for (unsigned i = 0; i < value_size; i++)
            value |= (uint32_t)data[at + i] << (8 * i);
        at += value_size;
        int32_t signed_value = value_size == 1 ? (int8_t)value
                             : value_size == 2 ? (int16_t)value : (int32_t)value;
        handle_item(parser, mouse, first & 0xFC, value, signed_value, value_size);
    }
    return mouse->x.size > 0 && mouse->y.size > 0 && mouse->x.relative == mouse->y.relative &&
           (mouse->x.relative ||
            (mouse->x.minimum < mouse->x.maximum && mouse->y.minimum < mouse->y.maximum));
}

/* --- Reports --------------------------------------------------------------- */

/* Get the value of a field, or 0 if the report does not contain it. */
static int32_t get_value(const struct field *field, const uint8_t *data, size_t size)
{
    if (field->size == 0 || field->offset + field->size > size * 8)
        return 0;
    uint32_t value = 0;
    for (unsigned i = 0; i < field->size; i++) {
        unsigned bit = field->offset + i;
        value |= (uint32_t)(data[bit / 8] >> bit % 8 & 1) << i;
    }
    if (field->minimum < 0 && field->size < 32 && value >> (field->size - 1))
        value |= UINT32_MAX << field->size; /* it is negative */
    return (int32_t)value;
}

static unsigned get_position(const struct field *field, const uint8_t *data, size_t size)
{
    int64_t value = get_value(field, data, size), minimum = field->minimum;
    int64_t range = field->maximum - minimum;
    int64_t position = (value - minimum) * INPUT_POSITION_MAX / range;
    return position < 0 ? 0
         : position > INPUT_POSITION_MAX ? INPUT_POSITION_MAX : (unsigned)position;
}

static void on_report(void *context, const uint8_t *data, size_t size)
{
    const struct mouse *mouse = context;
    if (size > 0 && mouse->has_id && *data++ != mouse->id)
        return;
    if (size > 0)
        size -= mouse->has_id;
    if (size == 0)
        return; /* something went wrong, but the next report has all that matters */

    unsigned buttons = 0;
    for (unsigned i = 0; i < BUTTONS; i++)
        buttons |= get_value(&mouse->buttons[i], data, size) ? 1u << i : 0;
    int wheel = -get_value(&mouse->wheel, data, size); /* USB counts in the other direction */
    if (mouse->x.relative)
        input_mouse_moved(get_value(&mouse->x, data, size), get_value(&mouse->y, data, size),
                          buttons, wheel);
    else
        input_mouse_placed(get_position(&mouse->x, data, size),
                           get_position(&mouse->y, data, size), buttons, wheel);
}

/* --- The driver ------------------------------------------------------------ */

/* Keyboards have their own driver, which comes first. */
static bool matches(const struct usb_interface *interface)
{
    return interface->class == CLASS_INPUT;
}

/* Returns NULL if the device is no mouse, or if memory is exhausted. */
static struct mouse *identify(struct usb_interface *interface)
{
    struct mouse *mouse = kmalloc(sizeof(*mouse));
    struct parser *parser = kmalloc(sizeof(*parser));
    uint8_t *data = kmalloc(DESCRIPTOR_SIZE);
    bool found = false;
    if (mouse && parser && data) {
        memset(mouse, 0, sizeof(*mouse));
        memset(parser, 0, sizeof(*parser));
        int size = usb_request(interface->device, USB_IN | USB_TO_INTERFACE, USB_GET_DESCRIPTOR,
                               DESCRIPTOR_REPORT << 8, interface->number, data, DESCRIPTOR_SIZE);
        found = size > 0 && parse_descriptor(parser, data, (size_t)size, mouse);
    }
    kfree(data);
    kfree(parser);
    if (found)
        return mouse;
    kfree(mouse);
    return NULL;
}

static bool attach(struct usb_interface *interface)
{
    struct usb_device *device = interface->device;
    struct usb_endpoint *endpoint = usb_find_endpoint(interface, USB_INTERRUPT, USB_IN);
    struct mouse *mouse = endpoint ? identify(interface) : NULL;
    if (!mouse) {
        kprintf("usb: %s: this kind of input device is not supported\n", device->name);
        return false;
    }
    /* Not all devices know these requests, but those that do not need none of it. */
    usb_request(device, USB_CLASS | USB_TO_INTERFACE, REQUEST_SET_PROTOCOL, PROTOCOL_REPORT,
                interface->number, NULL, 0);
    usb_request(device, USB_CLASS | USB_TO_INTERFACE, REQUEST_SET_IDLE, IDLE_FOREVER,
                interface->number, NULL, 0);
    interface->data = mouse;
    if (usb_open(endpoint) != 0 || usb_listen(endpoint, on_report, mouse) != 0) {
        kprintf("usb: %s: this mouse does not work\n", device->name);
        kfree(mouse);
        return false;
    }
    kprintf("usb: %s: %s\n", device->name, mouse->x.relative ? "mouse" : "tablet");
    return true;
}

static void detach(struct usb_interface *interface)
{
    input_mouse_moved(0, 0, 0, 0); /* a button that was held down is not any more */
    kfree(interface->data);
}

const struct usb_driver usb_mouse_driver = {
    .matches = matches,
    .attach = attach,
    .detach = detach,
};
