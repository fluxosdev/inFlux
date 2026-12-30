#include "drivers/ahci.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/errno.h"
#include "arch/x86_64/cpu.h"
#include "arch/x86_64/irq.h"
#include "arch/x86_64/pci.h"
#include "arch/x86_64/timer.h"
#include "drivers/ata.h"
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
 * AHCI controllers with SATA hard disks and optical drives.
 *
 * A controller has up to 32 ports with one drive each. For each port there is a list of commands
 * in memory. A command says where its data is, and the controller moves everything by itself and
 * sends an interrupt at the end, while the thread that wants the data sleeps. There could be
 * many commands at a time, but we only use the first place in the list.
 *
 * A message between the controller and a drive is called a FIS.
 */

/* --- Registers ------------------------------------------------------------- */

struct port_registers {
    uint32_t command_list, command_list_high; /* physical addresses */
    uint32_t received, received_high;
    uint32_t interrupt_status; /* writing a one clears a bit, as in the others like this */
    uint32_t interrupt_enable;
    uint32_t command;
    uint32_t reserved1;
    uint32_t task_file; /* the status of the drive in the lowest byte */
    uint32_t signature;
    uint32_t sata_status, sata_control, sata_error, sata_active;
    uint32_t issued; /* a bit for each command that is not finished */
    uint32_t reserved2[17];
};

struct controller_registers {
    uint32_t capabilities;
    uint32_t control;
    uint32_t interrupt_status; /* a bit for each port */
    uint32_t implemented;      /* the ports that exist */
    uint32_t version;
    uint32_t reserved1[4];
    uint32_t capabilities2;
    uint32_t handoff;
    uint32_t reserved2[53];
    struct port_registers ports[32];
};

_Static_assert(sizeof(struct port_registers) == 0x80, "AHCI port register layout");
_Static_assert(offsetof(struct controller_registers, ports) == 0x100, "AHCI register layout");

#define CAPABILITY_64_BIT  0x80000000u /* can access memory above 4 GiB */
#define CAPABILITY_HANDOFF 0x00000001u /* in capabilities2 */

#define CONTROL_RESET      0x00000001u
#define CONTROL_INTERRUPTS 0x00000002u
#define CONTROL_AHCI       0x80000000u /* instead of acting like an IDE controller */

/* To take the controller over from the firmware. */
#define HANDOFF_FIRMWARE_OWNS 0x01
#define HANDOFF_SYSTEM_OWNS   0x02
#define HANDOFF_FIRMWARE_BUSY 0x10

#define PORT_START           0x00000001u /* work on the commands */
#define PORT_SPIN_UP         0x00000002u
#define PORT_POWER_ON        0x00000004u
#define PORT_RECEIVE         0x00000010u /* store what the drive sends */
#define PORT_RECEIVE_RUNNING 0x00004000u
#define PORT_RUNNING         0x00008000u
#define PORT_ACTIVE          0x10000000u /* wake the connection up */

/* Events for which there are interrupts. The first ones mean that something is finished. */
#define EVENTS_DONE   0x0000000Fu
#define EVENTS_FAILED 0x78000000u

#define LINK_STATE   0x0000000Fu /* in sata_status */
#define LINK_NOTHING 0
#define LINK_UP      3
#define LINK_RESET   0x001u /* in sata_control */
#define LINK_AWAKE   0x300u /* do not save power by switching the connection off */

#define SIGNATURE_DISK    0x00000101u
#define SIGNATURE_OPTICAL 0xEB140101u
#define NO_SIGNATURE      0xFFFFFFFFu

/* --- Structures in memory -------------------------------------------------- */

#define COMMANDS 32

struct command_header {
    uint16_t flags;
    uint16_t piece_count;
    uint32_t transferred; /* bytes, stored by the controller */
    uint32_t table, table_high;
    uint32_t reserved[4];
};

#define COMMAND_FIS_WORDS 5 /* the size of the message, in units of 32 bits */
#define COMMAND_PACKET    0x20
#define COMMAND_WRITE     0x40

/* The message with a command for the drive. */
struct command_fis {
    uint8_t type;
    uint8_t flags;
    uint8_t command;
    uint8_t features;
    uint8_t lba_low[3];
    uint8_t drive;
    uint8_t lba_high[3];
    uint8_t features_high;
    uint16_t count;
    uint8_t reserved[6];
};

_Static_assert(sizeof(struct command_fis) == 4 * COMMAND_FIS_WORDS, "command FIS layout");

#define FIS_TYPE_COMMAND 0x27
#define FIS_FLAG_COMMAND 0x80

struct piece {
    uint32_t address, address_high;
    uint32_t reserved;
    uint32_t size; /* minus 1 */
};

#define PIECES (ATA_MAX_TRANSFER / PAGE_SIZE)

struct command_table {
    struct command_fis fis;
    uint8_t reserved1[64 - sizeof(struct command_fis)];
    uint8_t packet[ATA_PACKET_SIZE];
    uint8_t reserved2[48];
    struct piece pieces[PIECES];
};

/* What a port needs, all in one page frame. The order ensures the alignment. */
struct port_memory {
    struct command_header headers[COMMANDS];
    uint8_t received[256];
    struct command_table table;
};

_Static_assert(sizeof(struct command_header) == 32, "AHCI command header layout");
_Static_assert(offsetof(struct command_table, pieces) == 128, "AHCI command table layout");
_Static_assert(offsetof(struct port_memory, table) % 128 == 0, "AHCI command table alignment");
_Static_assert(sizeof(struct port_memory) <= PAGE_SIZE, "size of the memory for an AHCI port");

/* --------------------------------------------------------------------------- */

#define CLASS_SATA     0x0106 /* of a PCI device */
#define INTERFACE_AHCI 1

#define MAX_CONTROLLERS 4
#define MAX_PORTS       32 /* per controller */
#define MAX_DRIVES      26 /* letters */

#define ATTEMPTS 3 /* to identify a drive */

/* In milliseconds. A drive answers quickly if there is one, but then can take its time. */
#define RECHECK            1 /* in case there are no interrupts */
#define RESET_TIMEOUT      1000
#define HANDOFF_TIMEOUT    2000
#define STOP_TIMEOUT       500
#define LINK_RESET_TIME    2
#define LINK_ANSWER_TIME   100
#define LINK_TIMEOUT       2000

#define MAX_ADDRESS_32_BIT (1ul << 32)

struct port {
    struct ata_drive ata; /* must come first */
    volatile struct port_registers *registers;
    bool only_32_bit;
    bool wants_direction; /* an optical drive that has to be told which way DMA goes */
    struct mutex mutex;   /* held during a command */

    /* Page frames, by their physical addresses. */
    uint64_t memory; /* a struct port_memory */
    uint64_t buffer[PIECES];

    struct spinlock lock; /* protects what follows */
    uint32_t events;      /* since the command was started */
    struct wait_queue waiting;
};

struct controller {
    volatile struct controller_registers *registers;
    struct port *ports[MAX_PORTS]; /* NULL if there is no drive */
};

static struct controller controllers[MAX_CONTROLLERS];
static unsigned controller_count;

/* --- Waiting --------------------------------------------------------------- */

/* Move the events from the controller to where the thread looks for them. Needs the lock. */
static void collect_events(struct port *port)
{
    uint32_t events = port->registers->interrupt_status;
    port->registers->interrupt_status = events;
    port->events |= events;
}

static void on_interrupt(void)
{
    for (unsigned i = 0; i < controller_count; i++) {
        struct controller *controller = &controllers[i];
        uint32_t pending = controller->registers->interrupt_status;
        for (unsigned j = 0; j < MAX_PORTS; j++) {
            struct port *port = controller->ports[j];
            if (!(pending & 1u << j) || !port)
                continue;
            spin_acquire(&port->lock);
            collect_events(port);
            spin_release(&port->lock);
            wait_queue_wake_all(&port->waiting);
        }
        controller->registers->interrupt_status = pending;
    }
}

/* Wait until some bits of a register have the given value. Returns false if that takes too
 * long. */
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

/* Wait until the command is finished. Returns 0 or -EIO. */
static int wait_for_command(struct port *port)
{
    uint64_t deadline = timer_ticks_after(ATA_TIMEOUT);
    uint64_t flags = spin_lock(&port->lock);
    for (;;) {
        collect_events(port);
        if (port->events & EVENTS_FAILED || !(port->registers->issued & 1) ||
            timer_ticks() >= deadline)
            break;
        wait_queue_sleep_until(&port->waiting, &port->lock, timer_ticks_after(RECHECK));
    }
    bool failed = port->events & EVENTS_FAILED || port->registers->issued & 1;
    spin_unlock(&port->lock, flags);
    failed |= port->registers->task_file & (ATA_STATUS_ERROR | ATA_STATUS_FAULT);
    return failed ? -EIO : 0;
}

/* --- Ports ----------------------------------------------------------------- */

/* Have the drive start again from the beginning. The port must be stopped. */
static void reset_link(struct port *port)
{
    port->registers->sata_control = LINK_AWAKE | LINK_RESET;
    thread_pause(LINK_RESET_TIME);
    port->registers->sata_control = LINK_AWAKE;
}

/* Returns false if the drive does not get ready, or is not there any more. */
static bool start_port(struct port *port)
{
    volatile struct port_registers *registers = port->registers;
    if (!wait_for(&registers->sata_status, LINK_STATE, LINK_UP, LINK_TIMEOUT))
        return false;
    registers->sata_error = registers->sata_error; /* it keeps the status from being updated */
    if (!wait_for(&registers->task_file, ATA_STATUS_BUSY | ATA_STATUS_DATA, 0, ATA_TIMEOUT))
        return false;
    registers->command |= PORT_START;
    return true;
}

static bool stop_port(struct port *port)
{
    port->registers->command &= ~PORT_START;
    return wait_for(&port->registers->command, PORT_RUNNING, 0, STOP_TIMEOUT);
}

/* Get ready for the next command after one has failed. */
static void recover(struct port *port)
{
    bool stopped = stop_port(port); /* this also drops the command */
    if (!stopped || port->registers->task_file & (ATA_STATUS_BUSY | ATA_STATUS_DATA))
        reset_link(port);
    start_port(port);
}

/* --- Commands; all need the mutex of the port ------------------------------ */

static uint32_t low(uint64_t address)
{
    return (uint32_t)address;
}

static uint32_t high(uint64_t address)
{
    return (uint32_t)(address >> 32);
}

/* Copy between the frames that the controller uses and an ordinary buffer. */
static void copy_buffer(const struct port *port, uint8_t *buffer, size_t size, bool to_frames)
{
    for (size_t i = 0; size > 0; i++) {
        void *frame = phys_to_virt(port->buffer[i]);
        size_t piece = size < PAGE_SIZE ? size : PAGE_SIZE;
        if (to_frames)
            memcpy(frame, buffer, piece);
        else
            memcpy(buffer, frame, piece);
        buffer += piece;
        size -= piece;
    }
}

/* Send a command, with a packet for an optical drive or NULL, and transfer `size` bytes. */
static int run_command(struct port *port, const struct command_fis *fis, const uint8_t *packet,
                       uint8_t *buffer, size_t size, bool write)
{
    volatile struct port_registers *registers = port->registers;
    struct port_memory *memory = phys_to_virt(port->memory);
    struct command_table *table = &memory->table;
    if (!(registers->command & PORT_START)) /* it could not be started again */
        return -EIO;

    memset(table, 0, sizeof(*table));
    table->fis = *fis;
    table->fis.type = FIS_TYPE_COMMAND;
    table->fis.flags = FIS_FLAG_COMMAND;
    if (packet)
        memcpy(table->packet, packet, ATA_PACKET_SIZE);
    uint16_t pieces = 0;
    for (size_t left = size; left > 0; pieces++) {
        size_t piece = left < PAGE_SIZE ? left : PAGE_SIZE;
        table->pieces[pieces] = (struct piece){
            .address = low(port->buffer[pieces]),
            .address_high = high(port->buffer[pieces]),
            .size = (uint32_t)piece - 1,
        };
        left -= piece;
    }
    uint64_t table_address = port->memory + offsetof(struct port_memory, table);
    memory->headers[0] = (struct command_header){
        .flags = (uint16_t)(COMMAND_FIS_WORDS | (packet ? COMMAND_PACKET : 0) |
                            (write ? COMMAND_WRITE : 0)),
        .piece_count = pieces,
        .table = low(table_address),
        .table_high = high(table_address),
    };
    if (write)
        copy_buffer(port, buffer, size, true);

    uint64_t flags = spin_lock(&port->lock);
    collect_events(port);
    port->events = 0;
    spin_unlock(&port->lock, flags);
    memory_barrier();
    registers->issued = 1;
    int error = wait_for_command(port);
    memory_barrier();
    if (!error && packet && memory->headers[0].transferred != size)
        error = -EIO;
    if (!error && !write)
        copy_buffer(port, buffer, size, false);
    return error;
}

/* --- What drives need ------------------------------------------------------ */

static int transfer(struct ata_drive *drive, uint64_t sector, uint8_t *buffer, size_t count,
                    bool write, bool retry)
{
    struct port *port = (struct port *)drive;
    bool extended = ata_needs_extended(sector, count);
    struct command_fis fis = {
        .lba_low = { (uint8_t)sector, (uint8_t)(sector >> 8), (uint8_t)(sector >> 16) },
        .drive = (uint8_t)(ATA_DRIVE_LBA | (extended ? 0 : sector >> 24 & 0x0F)),
        .count = (uint16_t)count,
    };
    if (extended) {
        fis.command = write ? ATA_WRITE_DMA_EXTENDED : ATA_READ_DMA_EXTENDED;
        fis.lba_high[0] = (uint8_t)(sector >> 24);
        fis.lba_high[1] = (uint8_t)(sector >> 32);
        fis.lba_high[2] = (uint8_t)(sector >> 40);
    } else {
        fis.command = write ? ATA_WRITE_DMA : ATA_READ_DMA;
    }

    (void)retry; /* there is no other way to do it */
    mutex_lock(&port->mutex);
    int error = run_command(port, &fis, NULL, buffer, count * drive->device.sector_size, write);
    if (error)
        recover(port);
    mutex_unlock(&port->mutex);
    return error;
}

static int run(struct ata_drive *drive, uint8_t command)
{
    struct port *port = (struct port *)drive;
    const struct command_fis fis = { .command = command };
    mutex_lock(&port->mutex);
    int error = run_command(port, &fis, NULL, NULL, 0, false);
    if (error)
        recover(port);
    mutex_unlock(&port->mutex);
    return error;
}

static int run_packet(struct ata_drive *drive, const uint8_t packet[ATA_PACKET_SIZE],
                      uint8_t *buffer, size_t size, bool dma, uint8_t sense[SCSI_SENSE_SIZE])
{
    struct port *port = (struct port *)drive;
    struct command_fis fis = {
        .command = ATA_PACKET,
        .lba_low = { 0, ATA_MAX_PACKET_BLOCK & 0xFF, ATA_MAX_PACKET_BLOCK >> 8 },
    };
    const struct command_fis fis_without_dma = fis;
    if (dma)
        fis.features = ATA_FEATURE_DMA | (port->wants_direction ? ATA_FEATURE_TO_MEMORY : 0);

    mutex_lock(&port->mutex);
    int error = run_command(port, &fis, packet, buffer, size, false);
    if (error) {
        recover(port);
        if (run_command(port, &fis_without_dma, scsi_request_sense, sense, SCSI_SENSE_SIZE,
                        false) != 0) {
            memset(sense, 0, SCSI_SENSE_SIZE);
            recover(port);
        }
    }
    mutex_unlock(&port->mutex);
    return error;
}

static const struct ata_operations operations = {
    .transfer = transfer,
    .run = run,
    .run_packet = run_packet,
};

/* --- Detection ------------------------------------------------------------- */

/* Get a page frame that the controller can access, or 0. */
static uint64_t allocate_frame(const struct port *port)
{
    uint64_t frame = pmm_alloc();
    if (frame >= MAX_ADDRESS_32_BIT && port->only_32_bit) {
        pmm_free(frame);
        frame = 0;
    }
    if (!frame)
        kprintf("ahci: no usable memory for %s\n", port->ata.device.name);
    return frame;
}

/* Give up on a port, and its memory. */
static void destroy_port(struct port *port)
{
    volatile struct port_registers *registers = port->registers;
    registers->interrupt_enable = 0;
    bool stopped = stop_port(port);
    registers->command &= ~PORT_RECEIVE;
    stopped &= wait_for(&registers->command, PORT_RECEIVE_RUNNING, 0, STOP_TIMEOUT);
    if (!stopped) /* then the controller might still use it */
        return;
    pmm_free(port->memory);
    for (size_t i = 0; i < PIECES; i++) {
        if (port->buffer[i])
            pmm_free(port->buffer[i]);
    }
    kfree(port);
}

/* Prepare a port and find out what is connected to it. That takes a while, so this returns
 * before the answer is there. Returns NULL if memory is exhausted. */
static struct port *create_port(volatile struct port_registers *registers, char letter,
                                bool only_32_bit)
{
    struct port *port = kmalloc(sizeof(*port));
    if (!port)
        return NULL;
    *port = (struct port){
        .ata.device.name = { 's', 'd', letter },
        .ata.operations = &operations,
        .registers = registers,
        .only_32_bit = only_32_bit,
    };
    port->memory = allocate_frame(port);
    if (!port->memory) {
        kfree(port);
        return NULL;
    }
    memset(phys_to_virt(port->memory), 0, PAGE_SIZE);

    uint64_t received = port->memory + offsetof(struct port_memory, received);
    registers->command_list = low(port->memory);
    registers->command_list_high = high(port->memory);
    registers->received = low(received);
    registers->received_high = high(received);
    registers->command |= PORT_POWER_ON | PORT_SPIN_UP;
    registers->command |= PORT_RECEIVE | PORT_ACTIVE;
    reset_link(port);
    return port;
}

/* Wait until it is known what all ports are connected to. */
static void wait_for_links(const struct controller *controller)
{
    uint64_t start = timer_ticks();
    uint64_t answer = timer_ticks_after(LINK_ANSWER_TIME) - start;
    uint64_t timeout = timer_ticks_after(LINK_TIMEOUT) - start;
    for (;;) {
        bool undecided = false, connecting = false;
        for (unsigned i = 0; i < MAX_PORTS; i++) {
            const struct port *port = controller->ports[i];
            uint32_t state = port ? port->registers->sata_status & LINK_STATE : LINK_UP;
            undecided |= state != LINK_UP;
            connecting |= state != LINK_UP && state != LINK_NOTHING;
        }
        uint64_t elapsed = timer_ticks() - start;
        if (!undecided || elapsed >= (connecting ? timeout : answer))
            return;
        thread_pause(RECHECK);
    }
}

/* Ask the drive to describe itself. */
static int identify(struct port *port, enum disk_type type, uint16_t words[ATA_IDENTITY_WORDS])
{
    const struct command_fis fis = {
        .command = type == DISK_OPTICAL ? ATA_IDENTIFY_PACKET : ATA_IDENTIFY,
    };
    int error = -EIO;
    mutex_lock(&port->mutex);
    for (int i = 0; i < ATTEMPTS && error; i++) {
        error = run_command(port, &fis, NULL, (uint8_t *)words,
                            ATA_IDENTITY_WORDS * sizeof(words[0]), false);
        if (error)
            recover(port);
    }
    mutex_unlock(&port->mutex);
    return error;
}

/* Returns whether there is a drive that we can use. */
static bool find_drive(struct port *port)
{
    const char *name = port->ata.device.name;
    if ((port->registers->sata_status & LINK_STATE) != LINK_UP)
        return false;
    port->registers->interrupt_enable = EVENTS_DONE | EVENTS_FAILED;
    if (!start_port(port)) {
        kprintf("ahci: %s: the drive does not get ready\n", name);
        return false;
    }
    uint32_t signature = port->registers->signature;
    if (signature != SIGNATURE_DISK && signature != SIGNATURE_OPTICAL &&
        signature != NO_SIGNATURE) {
        kprintf("ahci: %s: this kind of device is not supported\n", name);
        return false;
    }
    for (size_t i = 0; i < PIECES; i++) {
        port->buffer[i] = allocate_frame(port);
        if (!port->buffer[i])
            return false;
    }

    enum disk_type type = signature == SIGNATURE_OPTICAL ? DISK_OPTICAL : DISK_HARD;
    uint16_t words[ATA_IDENTITY_WORDS];
    if (identify(port, type, words) != 0) {
        kprintf("ahci: %s: the drive does not answer\n", name);
        return false;
    }
    port->wants_direction = type == DISK_OPTICAL && words[62] & 0x8000;
    if (!ata_set_up(&port->ata, type, words)) {
        kprintf("ahci: %s: this kind of drive is not supported\n", name);
        return false;
    }
    return true;
}

/* Get a controller out of whatever state the firmware has left it in. */
static bool reset_controller(volatile struct controller_registers *registers)
{
    registers->control = CONTROL_AHCI; /* no interrupts */
    if (registers->capabilities2 & CAPABILITY_HANDOFF) {
        registers->handoff |= HANDOFF_SYSTEM_OWNS;
        wait_for(&registers->handoff, HANDOFF_FIRMWARE_OWNS | HANDOFF_FIRMWARE_BUSY, 0,
                 HANDOFF_TIMEOUT);
    }
    /* The firmware has set this, and some controllers forget it. */
    uint32_t implemented = registers->implemented;
    registers->control |= CONTROL_RESET;
    if (!wait_for(&registers->control, CONTROL_RESET, 0, RESET_TIMEOUT))
        return false;
    registers->control = CONTROL_AHCI;
    if (!registers->implemented)
        registers->implemented = implemented;
    return true;
}

/* The letters go to all ports, whether something is connected or not, so that the name of a
 * drive does not depend on the others. */
static void find_drives(struct controller *controller)
{
    static unsigned letters_used;
    volatile struct controller_registers *registers = controller->registers;
    bool only_32_bit = !(registers->capabilities & CAPABILITY_64_BIT);
    for (unsigned i = 0; i < MAX_PORTS; i++) {
        if (!(registers->implemented & 1u << i))
            continue;
        if (letters_used == MAX_DRIVES) {
            kprintf("ahci: ignoring port %u, as there are too many\n", i);
            continue;
        }
        char letter = (char)('a' + letters_used++);
        controller->ports[i] = create_port(&registers->ports[i], letter, only_32_bit);
    }
    wait_for_links(controller);
    for (unsigned i = 0; i < MAX_PORTS; i++) {
        struct port *port = controller->ports[i];
        if (!port || find_drive(port))
            continue;
        uint64_t flags = interrupts_save(); /* the handler must not use it any more */
        controller->ports[i] = NULL;
        interrupts_restore(flags);
        destroy_port(port);
    }
    for (unsigned i = 0; i < MAX_PORTS; i++) {
        if (controller->ports[i])
            ata_register(&controller->ports[i]->ata, "ahci", "");
    }
}

static void check_function(const struct pci_function *function)
{
    if ((pci_read(function, PCI_CLASS) >> 8 & 0xFF) != INTERFACE_AHCI)
        return;
    kprintf("ahci: controller at PCI %02x:%02x.%u\n", function->bus, function->device,
            function->number);
    uint32_t address = pci_read(function, PCI_BASE_ADDRESS + 5 * 4) & ~0xFu;
    if (controller_count == MAX_CONTROLLERS || !address) {
        kprintf("ahci: ignoring it, as %s\n", address ? "there are too many"
                                                      : "the firmware has not set it up");
        return;
    }
    struct controller *controller = &controllers[controller_count];
    controller->registers = vmm_map_device(address, sizeof(*controller->registers));
    if (!controller->registers) {
        kprintf("ahci: out of memory\n");
        return;
    }
    pci_enable(function, PCI_COMMAND_MEMORY | PCI_COMMAND_BUS_MASTER);
    if (!reset_controller(controller->registers)) {
        kprintf("ahci: the controller cannot be reset\n");
        return;
    }
    controller_count++;

    /* Without a line, the status is still checked every now and then. */
    unsigned irq = pci_interrupt_line(function);
    if (irq) {
        irq_register(irq, on_interrupt);
        controller->registers->control |= CONTROL_INTERRUPTS;
    } else {
        kprintf("ahci: it has no interrupt line, so it will be slow\n");
    }
    find_drives(controller);
}

void ahci_init(void)
{
    pci_find(CLASS_SATA, check_function);
}
