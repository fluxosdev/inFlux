#include <stddef.h>
#include <stdint.h>

#include "abi/errno.h"
#include "drivers/block.h"
#include "drivers/scsi.h"
#include "drivers/usb/usb.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/memory.h"
#include "mm/pmm.h"
#include "proc/mutex.h"
#include "proc/spinlock.h"

/*
 * USB sticks, hard disks, card readers and optical drives. They understand SCSI commands, each of
 * which takes three transfers: the command itself, the data, and a status. One device can
 * contain several drives, for example one for each slot of a card reader.
 */

#define CLASS_STORAGE    0x08
#define SUBCLASS_ATAPI   0x02 /* these two kinds of optical drives want commands of 12 bytes */
#define SUBCLASS_ATAPI_2 0x05
#define SUBCLASS_SCSI    0x06
#define PROTOCOL_BULK    0x50
#define ATAPI_COMMAND_LENGTH 12

#define REQUEST_RESET      0xFF
#define REQUEST_LAST_DRIVE 0xFE

struct command_message {
    uint32_t signature;
    uint32_t tag; /* is repeated in the status */
    uint32_t size;
    uint8_t flags;
    uint8_t drive;
    uint8_t command_length;
    uint8_t command[SCSI_COMMAND_SIZE];
} __attribute__((packed));

struct status_message {
    uint32_t signature;
    uint32_t tag;
    uint32_t left; /* how much less than `size` was transferred */
    uint8_t status;
} __attribute__((packed));

_Static_assert(sizeof(struct command_message) == 31, "USB storage command layout");
_Static_assert(sizeof(struct status_message) == 13, "USB storage status layout");

#define COMMAND_SIGNATURE 0x43425355
#define STATUS_SIGNATURE  0x53425355
#define FLAG_READ         0x80
#define STATUS_DONE       0
#define STATUS_FAILED     1

#define BUFFER_FRAMES (SCSI_MAX_TRANSFER / PAGE_SIZE)

#define TIMEOUT 30000 /* milliseconds; a disk may need long to start turning */

#define MAX_DRIVES       16 /* per device */
#define LETTERS          26
#define DISK_NAME        "usb"
#define DISK_NAME_LENGTH 3

struct storage {
    struct mutex mutex; /* held during a command */
    struct usb_interface *interface; /* NULL if it is not connected any more */
    struct usb_endpoint *in, *out;
    uint32_t tag;
    unsigned references; /* one for the interface, and one for each drive */

    /* Page frames, by their physical addresses. */
    uint64_t messages;
    uint64_t buffer[BUFFER_FRAMES];
};

struct drive {
    struct scsi_drive scsi; /* must come first */
    struct storage *storage;
    uint8_t number;
};

static struct spinlock lock; /* protects the letters and all references */
static uint32_t letters_used;

/* --- Commands; all need the mutex ------------------------------------------ */

/* Get the device ready for another command after something went wrong. */
static void recover(struct storage *storage)
{
    if (usb_request(storage->interface->device, USB_CLASS | USB_TO_INTERFACE, REQUEST_RESET, 0,
                    storage->interface->number, NULL, 0) < 0)
        return;
    usb_reset_endpoint(storage->in);
    usb_reset_endpoint(storage->out);
}

static void copy_buffer(const struct storage *storage, uint8_t *buffer, size_t size,
                        bool to_frames)
{
    for (size_t i = 0; size > 0; i++) {
        void *frame = phys_to_virt(storage->buffer[i]);
        size_t piece = size < PAGE_SIZE ? size : PAGE_SIZE;
        if (to_frames)
            memcpy(frame, buffer, piece);
        else
            memcpy(buffer, frame, piece);
        buffer += piece;
        size -= piece;
    }
}

static uint8_t command_length(const struct storage *storage, uint8_t command)
{
    static const uint8_t lengths[8] = { 6, 10, 10, 16, 16, 12, 16, 16 };
    if (storage->interface->subclass != SUBCLASS_SCSI)
        return ATAPI_COMMAND_LENGTH;
    return lengths[command >> 5]; /* the upper bits say how long it is */
}

/* Read the status of the last command into the frame for messages. */
static bool read_status(struct storage *storage)
{
    const struct status_message *message = phys_to_virt(storage->messages);
    int64_t size = usb_transfer(storage->in, &storage->messages, sizeof(*message), TIMEOUT);
    if (size == -EPIPE && usb_reset_endpoint(storage->in) == 0)
        size = usb_transfer(storage->in, &storage->messages, sizeof(*message), TIMEOUT);
    return size == sizeof(*message) && message->signature == STATUS_SIGNATURE &&
           message->tag == storage->tag;
}

/* Returns how many bytes were transferred, -EPIPE if the drive reports a failure, or -EIO if it
 * did not even do that. */
static int64_t run_command(struct storage *storage, uint8_t drive, const uint8_t *command,
                           uint8_t *buffer, size_t size, bool write)
{
    struct command_message *message = phys_to_virt(storage->messages);
    *message = (struct command_message){
        .signature = COMMAND_SIGNATURE,
        .tag = ++storage->tag,
        .size = (uint32_t)size,
        .flags = write ? 0 : FLAG_READ,
        .drive = drive,
        .command_length = command_length(storage, command[0]),
    };
    memcpy(message->command, command, SCSI_COMMAND_SIZE);
    if (write)
        copy_buffer(storage, buffer, size, true);
    if (usb_transfer(storage->out, &storage->messages, sizeof(*message), TIMEOUT) !=
        sizeof(*message))
        goto broken;

    int64_t transferred = 0;
    if (size > 0) {
        struct usb_endpoint *endpoint = write ? storage->out : storage->in;
        transferred = usb_transfer(endpoint, storage->buffer, size, TIMEOUT);
        /* If it refuses the data, or has no more, the status says why. */
        if (transferred == -EPIPE && usb_reset_endpoint(endpoint) == 0)
            transferred = (int64_t)size;
        if (transferred < 0)
            goto broken;
    }
    if (!read_status(storage))
        goto broken;
    const struct status_message status = *(const struct status_message *)message;
    if (status.status == STATUS_FAILED)
        return -EPIPE;
    if (status.status != STATUS_DONE)
        goto broken;
    if (status.left > size)
        return -EIO;
    if (transferred > (int64_t)(size - status.left))
        transferred = (int64_t)(size - status.left);
    if (!write)
        copy_buffer(storage, buffer, (size_t)transferred, false);
    return transferred;

broken:
    recover(storage);
    return -EIO;
}

static int64_t run(struct scsi_drive *scsi, const uint8_t command[SCSI_COMMAND_SIZE],
                   uint8_t *buffer, size_t size, bool write, bool dma,
                   uint8_t sense[SCSI_SENSE_SIZE])
{
    const struct drive *drive = (const struct drive *)scsi;
    struct storage *storage = drive->storage;
    (void)dma; /* the controller always uses it */
    memset(sense, 0, SCSI_SENSE_SIZE);
    int64_t result = -EIO;
    mutex_lock(&storage->mutex);
    if (storage->interface)
        result = run_command(storage, drive->number, command, buffer, size, write);
    if (result == -EPIPE) {
        if (run_command(storage, drive->number, scsi_request_sense, sense, SCSI_SENSE_SIZE,
                        false) < 0)
            memset(sense, 0, SCSI_SENSE_SIZE);
        result = -EIO;
    }
    mutex_unlock(&storage->mutex);
    return result;
}

/* --- Drives ---------------------------------------------------------------- */

static void put_storage(struct storage *storage)
{
    uint64_t flags = spin_lock(&lock);
    bool unused = --storage->references == 0;
    spin_unlock(&lock, flags);
    if (!unused)
        return;
    if (storage->messages)
        pmm_free(storage->messages);
    for (size_t i = 0; i < BUFFER_FRAMES; i++) {
        if (storage->buffer[i])
            pmm_free(storage->buffer[i]);
    }
    kfree(storage);
}

/* Nobody uses the drive any more. */
static void release(struct scsi_drive *scsi)
{
    struct drive *drive = (struct drive *)scsi;
    char letter = drive->scsi.device.name[DISK_NAME_LENGTH];
    uint64_t flags = spin_lock(&lock);
    letters_used &= ~(1u << (letter - 'a'));
    spin_unlock(&lock, flags);
    put_storage(drive->storage);
    kfree(drive);
}

static const struct scsi_operations operations = {
    .run = run,
    .release = release,
};

/* Returns NULL if memory or the alphabet is exhausted. */
static struct drive *create_drive(struct storage *storage, uint8_t number)
{
    struct drive *drive = kmalloc(sizeof(*drive));
    if (!drive)
        return NULL;
    unsigned letter = 0;
    uint64_t flags = spin_lock(&lock);
    while (letter < LETTERS && letters_used & 1u << letter)
        letter++;
    if (letter < LETTERS) {
        letters_used |= 1u << letter;
        storage->references++;
    }
    spin_unlock(&lock, flags);
    if (letter == LETTERS) {
        kfree(drive);
        return NULL;
    }
    *drive = (struct drive){
        .scsi.operations = &operations,
        .storage = storage,
        .number = number,
    };
    memcpy(drive->scsi.device.name, DISK_NAME, DISK_NAME_LENGTH);
    drive->scsi.device.name[DISK_NAME_LENGTH] = (char)('a' + letter);
    return drive;
}

/* Find out what a drive is, and register it if we can use it. */
static struct drive *find_drive(struct storage *storage, uint8_t number)
{
    const char *place = storage->interface->device->name;
    struct drive *drive = create_drive(storage, number);
    if (!drive) {
        kprintf("usb: %s: ignoring drive %u, as there is no memory or no letter left\n", place,
                number);
        return NULL;
    }
    struct block_device *device = &drive->scsi.device;
    int error = scsi_set_up(&drive->scsi);
    if (error) {
        kprintf("usb: %s: %s\n", place,
                error == -ENOMEDIUM ? "card reader without a card" :
                error == -ENODEV    ? "this kind of drive is not supported" :
                                      "the drive does not get ready");
        release(&drive->scsi);
        return NULL;
    }
    if (device->type == DISK_HARD)
        kprintf("usb: %s: %s: %s, %lu MiB%s\n", place, device->name, device->model,
                device->sectors * device->sector_size >> 20,
                device->read_only ? ", write-protected" : "");
    else
        kprintf("usb: %s: %s: %s, optical drive\n", place, device->name, device->model);
    block_register(device);
    return drive;
}

/* --- The driver ------------------------------------------------------------ */

struct drives {
    struct storage *storage;
    struct drive *drives[MAX_DRIVES]; /* NULL where there is none */
};

static bool matches(const struct usb_interface *interface)
{
    return interface->class == CLASS_STORAGE && interface->protocol == PROTOCOL_BULK &&
           (interface->subclass == SUBCLASS_SCSI || interface->subclass == SUBCLASS_ATAPI ||
            interface->subclass == SUBCLASS_ATAPI_2);
}

static struct storage *create_storage(struct usb_interface *interface)
{
    struct storage *storage = kmalloc(sizeof(*storage));
    if (!storage)
        return NULL;
    *storage = (struct storage){
        .interface = interface,
        .in = usb_find_endpoint(interface, USB_BULK, USB_IN),
        .out = usb_find_endpoint(interface, USB_BULK, 0),
        .references = 1,
    };
    storage->messages = usb_allocate_frame(interface->device);
    bool complete = storage->messages != 0;
    for (size_t i = 0; i < BUFFER_FRAMES && complete; i++) {
        storage->buffer[i] = usb_allocate_frame(interface->device);
        complete = storage->buffer[i] != 0;
    }
    if (complete)
        return storage;
    put_storage(storage);
    return NULL;
}

static void detach(struct usb_interface *interface)
{
    struct drives *drives = interface->data;
    struct storage *storage = drives->storage;
    mutex_lock(&storage->mutex);
    storage->interface = NULL;
    mutex_unlock(&storage->mutex);
    for (size_t i = 0; i < MAX_DRIVES; i++) {
        if (drives->drives[i])
            block_remove(&drives->drives[i]->scsi.device);
    }
    put_storage(storage);
    kfree(drives);
}

static bool attach(struct usb_interface *interface)
{
    struct usb_device *device = interface->device;
    struct drives *drives = kmalloc(sizeof(*drives));
    struct storage *storage = drives ? create_storage(interface) : NULL;
    if (!storage) {
        kprintf("usb: %s: out of memory for this drive\n", device->name);
        kfree(drives);
        return false;
    }
    *drives = (struct drives){ .storage = storage };
    interface->data = drives;
    if (!storage->in || !storage->out || usb_open(storage->in) != 0 ||
        usb_open(storage->out) != 0) {
        kprintf("usb: %s: this drive does not work\n", device->name);
        detach(interface);
        return false;
    }
    /* Those with only one drive may refuse to answer this. */
    uint8_t last = 0;
    if (usb_request(device, USB_IN | USB_CLASS | USB_TO_INTERFACE, REQUEST_LAST_DRIVE, 0,
                    interface->number, &last, 1) != 1 || last >= MAX_DRIVES)
        last = 0;
    bool found = false;
    for (uint8_t i = 0; i <= last; i++) {
        drives->drives[i] = find_drive(storage, i);
        found |= drives->drives[i] != NULL;
    }
    if (!found)
        detach(interface);
    return found;
}

const struct usb_driver usb_storage_driver = {
    .matches = matches,
    .attach = attach,
    .detach = detach,
};
