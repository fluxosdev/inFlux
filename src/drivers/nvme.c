#include "drivers/nvme.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/errno.h"
#include "arch/x86_64/cpu.h"
#include "arch/x86_64/irq.h"
#include "arch/x86_64/pci.h"
#include "arch/x86_64/timer.h"
#include "drivers/block.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/memory.h"
#include "mm/pmm.h"
#include "mm/vmm.h"
#include "proc/mutex.h"
#include "proc/spinlock.h"
#include "proc/thread.h"

/*
 * NVMe controllers, which are disks of flash memory that are connected to PCI directly.
 *
 * Commands go to the controller through a ring in memory. Writing to a register, called a
 * doorbell, tells it how far that is filled. It moves the data by itself, puts the result into a
 * second ring and sends an interrupt, while the thread that wants the data sleeps. A pair of such
 * rings is a queue. The first one is for managing the controller, and with that we create another
 * one for reading and writing. There could be many commands at a time, but we only run one.
 *
 * What is stored is divided into namespaces, usually just one. Each of them is a disk for us.
 */

/* --- Registers ------------------------------------------------------------- */

struct registers {
    uint32_t capabilities, capabilities_high;
    uint32_t version;
    uint32_t interrupt_mask_set, interrupt_mask_clear; /* only the ones that are written count */
    uint32_t configuration;
    uint32_t reserved;
    uint32_t status;
    uint32_t subsystem_reset;
    uint32_t admin_sizes; /* minus 1, in the upper half for the results */
    uint32_t admin_commands, admin_commands_high; /* physical addresses */
    uint32_t admin_results, admin_results_high;
};

_Static_assert(offsetof(struct registers, status) == 0x1C, "NVMe register layout");
_Static_assert(offsetof(struct registers, admin_results) == 0x30, "NVMe register layout");

/* Two for each queue, for the commands and the results. The distance depends on the controller. */
#define DOORBELLS             0x1000
#define MAX_DOORBELL_DISTANCE (4u << 15)

/* In the upper half of the capabilities. */
#define CAPABILITY_NVM_COMMANDS 0x00000020u /* the usual ones for disks */
#define CAPABILITY_LARGE_PAGES  0x000F0000u /* the smallest pages are larger than 4 KiB */

#define VERSION_1_1 0x00010100u

/* This also chooses pages of 4 KiB and the usual commands, as the fields for that are 0. */
#define CONFIGURATION_ENABLE        0x00000001u
#define CONFIGURATION_SHUTDOWN      0x0000C000u /* all bits of this field */
#define CONFIGURATION_POWER_OFF     0x00004000u /* its value for announcing that */
#define CONFIGURATION_COMMAND_SIZE  (6u << 16) /* as a power of two */
#define CONFIGURATION_RESULT_SIZE   (4u << 20)

#define STATUS_READY 0x00000001u
#define STATUS_FATAL 0x00000002u /* also seen if there is no controller any more */

#define STATUS_SHUTDOWN      0x0000000Cu
#define STATUS_SHUTDOWN_DONE 0x00000008u

#define ALL_INTERRUPTS 0xFFFFFFFFu

/* --- Structures in memory -------------------------------------------------- */

struct command {
    uint8_t code;
    uint8_t flags;
    uint16_t id; /* returned with the result */
    uint32_t namespace;
    uint64_t reserved;
    uint64_t metadata;
    uint64_t data;      /* physical address of the first page */
    uint64_t more_data; /* of the second one, or of a list if there are more than two */
    uint32_t arguments[6];
};

struct result {
    uint32_t value;
    uint32_t reserved;
    uint16_t commands_head;
    uint16_t queue;
    uint16_t id;
    uint16_t status;
};

_Static_assert(sizeof(struct command) == 64, "NVMe command layout");
_Static_assert(sizeof(struct result) == 16, "NVMe result layout");

/* In the status of a result. The first one changes each time the ring starts from the beginning,
 * which shows what is new. */
#define RESULT_PHASE 0x0001
#define RESULT_ERROR 0x0FFE

/* For managing the controller. */
#define ADMIN_DELETE_COMMANDS 0x00
#define ADMIN_CREATE_COMMANDS 0x01
#define ADMIN_DELETE_RESULTS  0x04
#define ADMIN_CREATE_RESULTS  0x05
#define ADMIN_IDENTIFY        0x06
#define ADMIN_SET_FEATURE     0x09

/* For the other queue. */
#define IO_FLUSH 0x00
#define IO_WRITE 0x01
#define IO_READ  0x02

#define FEATURE_QUEUE_COUNT 7

/* For creating a ring. */
#define RING_CONTIGUOUS 0x1
#define RING_INTERRUPTS 0x2

/* What the controller can describe. */
#define IDENTIFY_NAMESPACE  0
#define IDENTIFY_CONTROLLER 1
#define IDENTIFY_LIST       2 /* of the namespaces that exist */

#define MODEL_LENGTH (DISK_MODEL_SIZE - 1)

struct controller_identity {
    uint8_t unused1[24];
    char model[MODEL_LENGTH]; /* padded with blanks */
    uint8_t unused2[13];
    uint8_t max_transfer; /* in pages, as a power of two; 0 if there is no limit */
    uint8_t unused3[10];
    uint32_t shutdown_time; /* the longest, in microseconds; 0 if it is not known */
    uint8_t unused4[424];
    uint32_t namespaces; /* the highest number that one can have */
    uint8_t unused5[5];
    uint8_t write_cache;
    uint8_t unused6[2];
};

_Static_assert(offsetof(struct controller_identity, max_transfer) == 77 &&
               offsetof(struct controller_identity, shutdown_time) == 88 &&
               offsetof(struct controller_identity, namespaces) == 516 &&
               offsetof(struct controller_identity, write_cache) == 525,
               "NVMe controller description layout");

#define WRITE_CACHE_EXISTS 0x01

struct sector_format {
    uint16_t metadata_size; /* additional bytes for each sector */
    uint8_t size;           /* as a power of two */
    uint8_t performance;
};

#define FORMATS_AT_FIRST 16 /* later versions of the standard allow more */

struct namespace_identity {
    uint64_t sectors;
    uint8_t unused1[17];
    uint8_t last_format;
    uint8_t format; /* the one in use, with the upper bits of the number at an odd place */
    uint8_t unused2[72];
    uint8_t attributes;
    uint8_t unused3[28];
    struct sector_format formats[64];
};

_Static_assert(offsetof(struct namespace_identity, last_format) == 25 &&
               offsetof(struct namespace_identity, attributes) == 99 &&
               offsetof(struct namespace_identity, formats) == 128,
               "NVMe namespace description layout");

#define ATTRIBUTE_READ_ONLY 0x01

/* --------------------------------------------------------------------------- */

#define CLASS_NVME     0x0108 /* of a PCI device */
#define INTERFACE_NVME 2

#define MAX_CONTROLLERS 8
#define LETTERS         26

/* The numbers of the queues. */
#define ADMIN_QUEUE 0
#define IO_QUEUE    1

#define QUEUE_SIZE (PAGE_SIZE / sizeof(struct command))

/* How much a command may transfer, so that others get their turn. */
#define MAX_TRANSFER_POWER 4 /* in pages, as a power of two */
#define PIECES             (1u << MAX_TRANSFER_POWER)

/* Sizes of sectors, as powers of two. */
#define SMALLEST_SECTOR 9
#define LARGEST_SECTOR  12

#define ATTEMPTS 3 /* to read or write */

/* In milliseconds. */
#define RECHECK         1 /* in case there are no interrupts */
#define COMMAND_TIMEOUT 30000
#define TIMEOUT_UNIT    500 /* in which controllers say how long they need to start */
#define SHUTDOWN_LEAST  5000 /* limits for how long to wait before switching off */
#define SHUTDOWN_MOST   60000

struct queue {
    uint64_t commands, results; /* page frames, by their physical addresses */
    volatile uint32_t *commands_doorbell, *results_doorbell;
    uint32_t size;
    uint32_t next_command, next_result;
    uint16_t phase; /* that the next result will have */
};

struct controller {
    volatile struct registers *registers;
    struct pci_function function;
    char model[DISK_MODEL_SIZE];
    uint32_t namespaces;
    size_t max_transfer;
    uint64_t shutdown_time; /* in milliseconds */
    bool has_write_cache;
    bool has_interrupts;
    bool stopped; /* by nvme_stop() */
    struct mutex mutex; /* held during a command */

    /* Page frames, by their physical addresses. */
    uint64_t list; /* the addresses of the buffer, without the first */
    uint64_t buffer[PIECES];

    struct spinlock lock; /* protects what follows */
    struct queue admin, io;
    bool works;    /* it takes commands */
    uint16_t id;   /* of the current command */
    bool answered; /* there is a result for it */
    bool failed;
    struct wait_queue waiting;
};

struct namespace {
    struct block_device device; /* must come first */
    struct controller *controller;
    uint32_t number;
};

static struct controller controllers[MAX_CONTROLLERS];
static unsigned controller_count;

static uint32_t low(uint64_t address)
{
    return (uint32_t)address;
}

static uint32_t high(uint64_t address)
{
    return (uint32_t)(address >> 32);
}

/* --- Commands -------------------------------------------------------------- */

/* Look for new results, and tell the controller that we have seen them, which also ends its
 * interrupt. Needs the lock. */
static void collect_results(struct controller *controller, struct queue *queue)
{
    const volatile struct result *results = phys_to_virt(queue->results);
    bool found = false;
    for (;;) {
        const volatile struct result *result = &results[queue->next_result];
        uint16_t status = result->status;
        if ((status & RESULT_PHASE) != queue->phase)
            break;
        if (result->id == controller->id) {
            controller->answered = true;
            controller->failed = status & RESULT_ERROR;
        }
        found = true;
        if (++queue->next_result == queue->size) {
            queue->next_result = 0;
            queue->phase ^= RESULT_PHASE;
        }
    }
    if (found)
        *queue->results_doorbell = queue->next_result;
}

static void on_interrupt(void)
{
    for (unsigned i = 0; i < controller_count; i++) {
        struct controller *controller = &controllers[i];
        spin_acquire(&controller->lock);
        if (controller->works) {
            collect_results(controller, &controller->admin);
            collect_results(controller, &controller->io);
        }
        bool answered = controller->answered;
        spin_release(&controller->lock);
        if (answered)
            wait_queue_wake_all(&controller->waiting);
    }
}

/* Run a command. If there is no answer, the controller does not work any more after that. Needs
 * the mutex. */
static int run_command(struct controller *controller, struct queue *queue,
                       const struct command *command)
{
    if (!controller->works)
        return -EIO;
    uint64_t deadline = timer_ticks_after(COMMAND_TIMEOUT);
    uint64_t flags = spin_lock(&controller->lock);
    controller->id = (uint16_t)queue->next_command;
    controller->answered = false;
    struct command *place = (struct command *)phys_to_virt(queue->commands) + queue->next_command;
    *place = *command;
    place->id = controller->id;
    queue->next_command = (queue->next_command + 1) % queue->size;
    memory_barrier();
    *queue->commands_doorbell = queue->next_command;

    for (;;) {
        collect_results(controller, queue);
        if (controller->answered || controller->registers->status & STATUS_FATAL ||
            timer_ticks() >= deadline)
            break;
        wait_queue_sleep_until(&controller->waiting, &controller->lock,
                               timer_ticks_after(RECHECK));
    }
    controller->works = controller->answered;
    bool failed = !controller->answered || controller->failed;
    spin_unlock(&controller->lock, flags);
    memory_barrier();
    return failed ? -EIO : 0;
}

/* --- Starting -------------------------------------------------------------- */

/* Switch the controller on or off. Returns false if it does not do that. */
static bool switch_controller(struct controller *controller, bool on)
{
    volatile struct registers *registers = controller->registers;
    uint64_t timeout = ((registers->capabilities >> 24) + 1) * TIMEOUT_UNIT;
    uint64_t deadline = timer_ticks_after(timeout);
    if (on)
        registers->configuration = CONFIGURATION_ENABLE | CONFIGURATION_COMMAND_SIZE |
                                   CONFIGURATION_RESULT_SIZE;
    else
        registers->configuration &= ~(CONFIGURATION_ENABLE | CONFIGURATION_SHUTDOWN);
    while ((registers->status & STATUS_READY) != (on ? STATUS_READY : 0)) {
        if ((on && registers->status & STATUS_FATAL) || timer_ticks() >= deadline)
            return false;
        thread_pause(RECHECK);
    }
    return true;
}

static void empty_queue(struct queue *queue)
{
    memset(phys_to_virt(queue->commands), 0, PAGE_SIZE);
    memset(phys_to_virt(queue->results), 0, PAGE_SIZE);
    queue->next_command = 0;
    queue->next_result = 0;
    queue->phase = RESULT_PHASE;
}

/* Create the queue for reading and writing. */
static bool create_io_queue(struct controller *controller)
{
    const struct queue *io = &controller->io;
    const struct command set_count = { /* one, which is written as 0 */
        .code = ADMIN_SET_FEATURE,
        .arguments = { FEATURE_QUEUE_COUNT, 0 },
    };
    const struct command create_results = {
        .code = ADMIN_CREATE_RESULTS,
        .data = io->results,
        .arguments = { (io->size - 1) << 16 | IO_QUEUE, RING_CONTIGUOUS | RING_INTERRUPTS },
    };
    const struct command create_commands = {
        .code = ADMIN_CREATE_COMMANDS,
        .data = io->commands,
        .arguments = { (io->size - 1) << 16 | IO_QUEUE, IO_QUEUE << 16 | RING_CONTIGUOUS },
    };
    /* If only the first one fails, there can still be a queue. */
    run_command(controller, &controller->admin, &set_count);
    return run_command(controller, &controller->admin, &create_results) == 0 &&
           run_command(controller, &controller->admin, &create_commands) == 0;
}

/* Start the controller from the beginning, whatever state it is in. Returns false if it cannot
 * be used. Needs the mutex. */
static bool start_controller(struct controller *controller)
{
    volatile struct registers *registers = controller->registers;
    const struct queue *admin = &controller->admin;
    /* The interrupt handler leaves the queues alone after this. The lock is for the case that it is
     * just using them on another CPU. */
    uint64_t flags = spin_lock(&controller->lock);
    controller->works = false;
    spin_unlock(&controller->lock, flags);
    if (!switch_controller(controller, false))
        return false;
    empty_queue(&controller->admin);
    empty_queue(&controller->io);
    registers->admin_sizes = (admin->size - 1) << 16 | (admin->size - 1);
    registers->admin_commands = low(admin->commands);
    registers->admin_commands_high = high(admin->commands);
    registers->admin_results = low(admin->results);
    registers->admin_results_high = high(admin->results);
    memory_barrier();
    if (!switch_controller(controller, true))
        return false;
    if (controller->has_interrupts)
        registers->interrupt_mask_clear = ALL_INTERRUPTS;
    else
        registers->interrupt_mask_set = ALL_INTERRUPTS;

    flags = spin_lock(&controller->lock);
    controller->works = true;
    spin_unlock(&controller->lock, flags);
    if (!create_io_queue(controller))
        controller->works = false;
    return controller->works;
}

/* Run a command, and if there is no answer, get the controller ready for the next one. Needs the
 * mutex. */
static int run_or_restart(struct controller *controller, struct queue *queue,
                          const struct command *command)
{
    if (!controller->works)
        return -EIO;
    int error = run_command(controller, queue, command);
    if (!controller->works) {
        const struct pci_function *function = &controller->function;
        bool works = start_controller(controller);
        kprintf("nvme: the controller at PCI %02x:%02x.%u did not answer and %s\n", function->bus,
                function->device, function->number,
                works ? "was started again" : "does not work any more");
    }
    return error;
}

/* --- Reading and writing --------------------------------------------------- */

/* Copy between the frames that the controller uses and an ordinary buffer. */
static void copy_buffer(const struct controller *controller, uint8_t *buffer, size_t size,
                        bool to_frames)
{
    for (size_t i = 0; size > 0; i++) {
        void *frame = phys_to_virt(controller->buffer[i]);
        size_t piece = size < PAGE_SIZE ? size : PAGE_SIZE;
        if (to_frames)
            memcpy(frame, buffer, piece);
        else
            memcpy(buffer, frame, piece);
        buffer += piece;
        size -= piece;
    }
}

/* Transfer at most as much as a command can. */
static int transfer(struct namespace *namespace, uint64_t sector, uint8_t *buffer, size_t count,
                    bool write)
{
    struct controller *controller = namespace->controller;
    size_t size = count * namespace->device.sector_size;
    const struct command command = {
        .code = write ? IO_WRITE : IO_READ,
        .namespace = namespace->number,
        .data = controller->buffer[0],
        .more_data = size <= PAGE_SIZE     ? 0 :
                     size <= 2 * PAGE_SIZE ? controller->buffer[1] :
                                             controller->list,
        .arguments = { low(sector), high(sector), (uint32_t)count - 1 },
    };
    mutex_lock(&controller->mutex);
    if (write)
        copy_buffer(controller, buffer, size, true);
    int error = run_or_restart(controller, &controller->io, &command);
    if (!error && !write)
        copy_buffer(controller, buffer, size, false);
    mutex_unlock(&controller->mutex);
    return error;
}

static int transfer_all(struct block_device *device, uint64_t sector, uint8_t *buffer,
                        size_t count, bool write)
{
    struct namespace *namespace = (struct namespace *)device;
    size_t most = namespace->controller->max_transfer / device->sector_size;
    while (count > 0) {
        size_t chunk = count < most ? count : most;
        int error = -EIO;
        for (int i = 0; i < ATTEMPTS && error; i++)
            error = transfer(namespace, sector, buffer, chunk, write);
        if (error) {
            kprintf("block: %s: cannot %s sectors %lu to %lu\n", device->name,
                    write ? "write" : "read", sector, sector + chunk - 1);
            return error;
        }
        sector += chunk;
        buffer += chunk * device->sector_size;
        count -= chunk;
    }
    return 0;
}

static int read(struct block_device *device, uint64_t sector, void *buffer, size_t count)
{
    return transfer_all(device, sector, buffer, count, false);
}

static int write(struct block_device *device, uint64_t sector, const void *buffer, size_t count)
{
    return transfer_all(device, sector, (uint8_t *)buffer, count, true);
}

static int flush(struct block_device *device)
{
    const struct namespace *namespace = (const struct namespace *)device;
    struct controller *controller = namespace->controller;
    const struct command command = { .code = IO_FLUSH, .namespace = namespace->number };
    if (!controller->has_write_cache)
        return 0;
    mutex_lock(&controller->mutex);
    int error = run_or_restart(controller, &controller->io, &command);
    mutex_unlock(&controller->mutex);
    if (error)
        kprintf("block: %s: cannot flush the write cache\n", device->name);
    return error;
}

static const struct block_operations operations = {
    .read = read,
    .write = write,
    .flush = flush,
};

/* --- Namespaces ------------------------------------------------------------ */

/* Ask the controller for a description, and store the first part of it. */
static int identify(struct controller *controller, uint32_t what, uint32_t namespace,
                    void *description, size_t size)
{
    const struct command command = {
        .code = ADMIN_IDENTIFY,
        .namespace = namespace,
        .data = controller->buffer[0],
        .arguments = { what },
    };
    mutex_lock(&controller->mutex);
    int error = run_or_restart(controller, &controller->admin, &command);
    if (!error)
        copy_buffer(controller, description, size, false);
    mutex_unlock(&controller->mutex);
    return error;
}

/* Returns the number of the first namespace after another one, or 0 if there are no more. */
static uint32_t next_namespace(struct controller *controller, uint32_t number)
{
    uint32_t next;
    if (controller->registers->version >= VERSION_1_1 &&
        identify(controller, IDENTIFY_LIST, number, &next, sizeof(next)) == 0)
        return next > number ? next : 0;
    /* Without a list, try them all. */
    return number < controller->namespaces ? number + 1 : 0;
}

/* Register a namespace. Returns NULL, or why it cannot be used. */
static const char *add_namespace(struct controller *controller, uint32_t number)
{
    static unsigned letters_used;
    struct namespace_identity identity;
    if (identify(controller, IDENTIFY_NAMESPACE, number, &identity, sizeof(identity)) != 0)
        return "the controller does not describe it";
    if (identity.sectors == 0) /* it does not exist */
        return NULL;
    unsigned index = identity.format & 0x0F;
    if (identity.last_format >= FORMATS_AT_FIRST)
        index |= identity.format >> 1 & 0x30;
    const struct sector_format *format = &identity.formats[index];
    if (format->metadata_size > 0)
        return "its sectors have additional data";
    if (format->size < SMALLEST_SECTOR || format->size > LARGEST_SECTOR)
        return "the size of its sectors is not supported";
    if (letters_used == LETTERS)
        return "there are too many";

    struct namespace *namespace = kmalloc(sizeof(*namespace));
    if (!namespace)
        return "memory is exhausted";
    *namespace = (struct namespace){
        .device = {
            .name = { 'n', 'v', 'm', 'e', (char)('a' + letters_used++) },
            .type = DISK_HARD,
            .operations = &operations,
            .sector_size = 1u << format->size,
            .sectors = identity.sectors,
            .read_only = identity.attributes & ATTRIBUTE_READ_ONLY,
        },
        .controller = controller,
        .number = number,
    };
    struct block_device *device = &namespace->device;
    memcpy(device->model, controller->model, sizeof(device->model));
    kprintf("nvme: %s: %s, %lu MiB%s\n", device->name, device->model,
            device->sectors * device->sector_size >> 20,
            device->read_only ? ", write-protected" : "");
    block_register(device);
    return NULL;
}

/* --- Detection ------------------------------------------------------------- */

static bool allocate_frame(uint64_t *frame)
{
    *frame = pmm_alloc();
    return *frame != 0;
}

static void free_frame(uint64_t frame)
{
    if (frame)
        pmm_free(frame);
}

static bool allocate_memory(struct controller *controller)
{
    struct queue *admin = &controller->admin, *io = &controller->io;
    if (!allocate_frame(&admin->commands) || !allocate_frame(&admin->results) ||
        !allocate_frame(&io->commands) || !allocate_frame(&io->results) ||
        !allocate_frame(&controller->list))
        return false;
    uint64_t *list = phys_to_virt(controller->list);
    for (size_t i = 0; i < PIECES; i++) {
        if (!allocate_frame(&controller->buffer[i]))
            return false;
        if (i > 0)
            list[i - 1] = controller->buffer[i];
    }
    return true;
}

static void free_memory(struct controller *controller)
{
    free_frame(controller->admin.commands);
    free_frame(controller->admin.results);
    free_frame(controller->io.commands);
    free_frame(controller->io.results);
    free_frame(controller->list);
    for (size_t i = 0; i < PIECES; i++)
        free_frame(controller->buffer[i]);
}

static void set_up_queue(struct controller *controller, struct queue *queue, unsigned number,
                         uint32_t size)
{
    volatile uint8_t *doorbells = (volatile uint8_t *)controller->registers + DOORBELLS;
    size_t distance = 4ul << (controller->registers->capabilities_high & 0xF);
    queue->size = size;
    queue->commands_doorbell = (volatile uint32_t *)(doorbells + 2 * number * distance);
    queue->results_doorbell = (volatile uint32_t *)(doorbells + (2 * number + 1) * distance);
}

/* Find out what the controller is and what it can do. */
static bool describe_controller(struct controller *controller)
{
    struct controller_identity identity;
    if (identify(controller, IDENTIFY_CONTROLLER, 0, &identity, sizeof(identity)) != 0)
        return false;
    size_t length = 0;
    for (size_t i = 0; i < MODEL_LENGTH; i++) {
        char c = identity.model[i];
        controller->model[i] = c >= ' ' && c <= '~' ? c : ' ';
        if (controller->model[i] != ' ')
            length = i + 1;
    }
    controller->model[length] = '\0';
    controller->namespaces = identity.namespaces;
    controller->has_write_cache = identity.write_cache & WRITE_CACHE_EXISTS;
    controller->max_transfer = PAGE_SIZE << MAX_TRANSFER_POWER;
    if (identity.max_transfer > 0 && identity.max_transfer < MAX_TRANSFER_POWER)
        controller->max_transfer = PAGE_SIZE << identity.max_transfer;
    controller->shutdown_time = identity.shutdown_time / 1000;
    if (controller->shutdown_time < SHUTDOWN_LEAST)
        controller->shutdown_time = SHUTDOWN_LEAST;
    if (controller->shutdown_time > SHUTDOWN_MOST)
        controller->shutdown_time = SHUTDOWN_MOST;
    return true;
}

/* Returns NULL, or why the controller cannot be used. */
static const char *set_up(struct controller *controller, const struct pci_function *function)
{
    uint64_t size, address = pci_memory_address(function, 0, &size);
    if (!address)
        return "the firmware has not set it up";
    uint64_t needed = DOORBELLS + 4 * MAX_DOORBELL_DISTANCE; /* the rest can be large */
    volatile struct registers *registers = vmm_map_device(address, size < needed ? size : needed);
    if (!registers)
        return "memory is exhausted";
    *controller = (struct controller){ .registers = registers, .function = *function };

    /* The firmware may have left something behind that causes interrupts. */
    uint64_t flags = interrupts_save();
    pci_enable(function, PCI_COMMAND_MEMORY | PCI_COMMAND_BUS_MASTER);
    registers->interrupt_mask_set = ALL_INTERRUPTS;
    uint32_t capabilities = registers->capabilities; /* this waits until that has arrived */
    interrupts_restore(flags);

    if (!(registers->capabilities_high & CAPABILITY_NVM_COMMANDS))
        return "it is not for disks";
    if (registers->capabilities_high & CAPABILITY_LARGE_PAGES)
        return "it needs larger pages";
    if (!allocate_memory(controller)) {
        free_memory(controller);
        return "memory is exhausted";
    }
    uint32_t most = (capabilities & 0xFFFF) + 1;
    set_up_queue(controller, &controller->admin, ADMIN_QUEUE, QUEUE_SIZE);
    set_up_queue(controller, &controller->io, IO_QUEUE, most < QUEUE_SIZE ? most : QUEUE_SIZE);

    mutex_lock(&controller->mutex);
    bool works = start_controller(controller);
    mutex_unlock(&controller->mutex);
    if (works && describe_controller(controller))
        return NULL;
    controller->works = false;
    if (switch_controller(controller, false)) /* otherwise it might still use the memory */
        free_memory(controller);
    return "it does not work";
}

static void check_function(const struct pci_function *function)
{
    if ((pci_read(function, PCI_CLASS) >> 8 & 0xFF) != INTERFACE_NVME)
        return;
    kprintf("nvme: controller at PCI %02x:%02x.%u\n", function->bus, function->device,
            function->number);
    const char *problem = controller_count == MAX_CONTROLLERS
                              ? "there are too many"
                              : set_up(&controllers[controller_count], function);
    if (problem) {
        kprintf("nvme: ignoring it, as %s\n", problem);
        return;
    }
    struct controller *controller = &controllers[controller_count++];

    /* Without a line, the results are still checked every now and then. */
    unsigned irq = pci_interrupt_line(function);
    if (irq) {
        irq_register(irq, on_interrupt);
        controller->has_interrupts = true;
        controller->registers->interrupt_mask_clear = ALL_INTERRUPTS;
    } else {
        kprintf("nvme: it has no interrupt line, so it will be slow\n");
    }

    uint32_t number = 0;
    while (controller->works && (number = next_namespace(controller, number)) != 0) {
        problem = add_namespace(controller, number);
        if (problem)
            kprintf("nvme: ignoring namespace %u, as %s\n", number, problem);
    }
}

void nvme_init(void)
{
    pci_find(CLASS_NVME, check_function);
}

/* --- Switching off --------------------------------------------------------- */

/* Tell the controller that the power is about to go away, and wait until it is ready for that.
 * Then it has to be started again before it takes commands. Needs the mutex. */
static void shut_down(struct controller *controller)
{
    volatile struct registers *registers = controller->registers;
    const struct command delete_commands = {
        .code = ADMIN_DELETE_COMMANDS,
        .arguments = { IO_QUEUE },
    };
    const struct command delete_results = {
        .code = ADMIN_DELETE_RESULTS,
        .arguments = { IO_QUEUE },
    };
    run_command(controller, &controller->admin, &delete_commands);
    run_command(controller, &controller->admin, &delete_results);
    controller->works = false;

    uint64_t deadline = timer_ticks_after(controller->shutdown_time);
    registers->configuration = (registers->configuration & ~CONFIGURATION_SHUTDOWN) |
                               CONFIGURATION_POWER_OFF;
    while ((registers->status & STATUS_SHUTDOWN) != STATUS_SHUTDOWN_DONE) {
        if (registers->status & STATUS_FATAL || timer_ticks() >= deadline) {
            const struct pci_function *function = &controller->function;
            kprintf("nvme: the controller at PCI %02x:%02x.%u does not get ready for switching "
                    "off\n", function->bus, function->device, function->number);
            return;
        }
        thread_pause(RECHECK);
    }
}

void nvme_stop(void)
{
    for (unsigned i = 0; i < controller_count; i++) {
        struct controller *controller = &controllers[i];
        mutex_lock(&controller->mutex); /* until nvme_resume() */
        controller->stopped = controller->works;
        if (controller->stopped)
            shut_down(controller);
    }
}

void nvme_resume(void)
{
    for (unsigned i = 0; i < controller_count; i++) {
        struct controller *controller = &controllers[i];
        if (controller->stopped && !start_controller(controller)) {
            const struct pci_function *function = &controller->function;
            kprintf("nvme: the controller at PCI %02x:%02x.%u does not work any more\n",
                    function->bus, function->device, function->number);
        }
        controller->stopped = false;
        mutex_unlock(&controller->mutex);
    }
}
