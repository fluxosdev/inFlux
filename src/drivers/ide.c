#include "drivers/ide.h"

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
#include "mm/memory.h"
#include "mm/pmm.h"
#include "proc/mutex.h"
#include "proc/spinlock.h"
#include "proc/thread.h"

/*
 * IDE controllers with ATA hard disks and ATAPI optical drives.
 *
 * A controller has two channels with up to two drives each. The drives of a channel share its
 * registers, so there can only be one command at a time. Usually the controller moves the data
 * to or from memory by itself (DMA) and sends an interrupt when it is done. If it or the drive
 * cannot do that, the data goes through a port (PIO), a block at a time, with an interrupt when
 * the drive is ready for the next one. The thread that wants the data sleeps meanwhile.
 */

/* Registers, relative to the command ports of a channel. */
#define REGISTER_DATA     0
#define REGISTER_ERROR    1 /* reading */
#define REGISTER_FEATURES 1 /* writing */
#define REGISTER_COUNT    2
#define REGISTER_LBA_LOW  3
#define REGISTER_LBA_MID  4
#define REGISTER_LBA_HIGH 5
#define REGISTER_DRIVE    6
#define REGISTER_STATUS   7 /* reading; also acknowledges the interrupt */
#define REGISTER_COMMAND  7 /* writing */

#define DRIVE_SELECT 0xA0 /* plus 0x10 for the second drive */

#define STATUS_NO_DRIVES 0xFF /* what an unconnected bus reads as */

/* The control port gives the status without acknowledging anything. Writing 0 to it enables
 * interrupts. */
#define CONTROL_RESET 0x04

#define COMMAND_SET_BLOCK_SIZE 0xC6

/* How the data gets transferred. */
enum method {
    METHOD_SECTORS, /* an interrupt for each */
    METHOD_BLOCKS,  /* an interrupt for several */
    METHOD_DMA,
};

/* The commands for reading and writing, the second row with sector numbers of 48 bits. */
static const uint8_t read_commands[2][3] = {
    { 0x20, 0xC4, ATA_READ_DMA }, { 0x24, 0x29, ATA_READ_DMA_EXTENDED },
};
static const uint8_t write_commands[2][3] = {
    { 0x30, 0xC5, ATA_WRITE_DMA }, { 0x34, 0x39, ATA_WRITE_DMA_EXTENDED },
};

/* The registers for DMA, relative to the bus master ports of a channel. */
#define DMA_COMMAND 0
#define DMA_STATUS  2
#define DMA_TABLE   4

#define DMA_COMMAND_START     0x01
#define DMA_COMMAND_TO_MEMORY 0x08

#define DMA_STATUS_ACTIVE    0x01 /* there is something left to transfer */
#define DMA_STATUS_ERROR     0x02 /* this one and the next are cleared by writing them */
#define DMA_STATUS_INTERRUPT 0x04 /* the drive is done */

/* The controller gets a table with the pieces of memory to use. */
struct dma_piece {
    uint32_t address;
    uint16_t size;
    uint16_t flags;
};

#define DMA_PIECE_LAST 0x8000
#define DMA_MAX_ADDRESS (1ul << 32)

/* What an ATAPI drive has in LBA_MID and LBA_HIGH when it refuses ATA_IDENTIFY. */
#define PACKET_SIGNATURE 0xEB14

#define CLASS_IDE 0x0101 /* of a PCI device */

#define MAX_CHANNELS       4
#define DRIVES_PER_CHANNEL 2

/* In milliseconds. */
#define RECHECK        5 /* not everything causes an interrupt, and one can get lost */
#define RESET_DURATION 5

#define DMA_PIECES (ATA_MAX_TRANSFER / PAGE_SIZE)

struct channel {
    uint16_t command_ports, control_port;
    uint16_t dma_ports; /* 0 if there is no DMA */
    struct mutex mutex; /* held during a command */

    /* Page frames for DMA, by their physical addresses. */
    uint64_t dma_table;
    uint64_t dma_buffer[DMA_PIECES];

    struct spinlock lock; /* protects what follows */
    bool interrupted;     /* since this was last looked at */
    struct wait_queue waiting;
};

struct drive {
    struct ata_drive ata; /* must come first */
    struct channel *channel;
    unsigned index;             /* on the channel */
    bool dma;
    unsigned sectors_per_block; /* how many are transferred per interrupt with PIO */
    size_t packet_words;
};

static struct channel channels[MAX_CHANNELS];
static unsigned channel_count;

static struct drive drives[MAX_CHANNELS * DRIVES_PER_CHANNEL];

/* --- Waiting --------------------------------------------------------------- */

/* All channels can share this, even if they have different lines, because an interrupt is only
 * a hint to look at the status again. One too many does no harm. */
static void on_interrupt(void)
{
    for (unsigned i = 0; i < channel_count; i++) {
        struct channel *channel = &channels[i];
        inb(channel->command_ports + REGISTER_STATUS);
        spin_acquire(&channel->lock);
        channel->interrupted = true;
        spin_release(&channel->lock);
        wait_queue_wake_all(&channel->waiting);
    }
}

static uint8_t read_register(const struct channel *channel, unsigned number)
{
    return inb((uint16_t)(channel->command_ports + number));
}

static void write_register(const struct channel *channel, unsigned number, uint8_t value)
{
    outb((uint16_t)(channel->command_ports + number), value);
}

/* A drive needs up to 400 ns until its status can be trusted. Each access takes at least 100. */
static void let_status_settle(const struct channel *channel)
{
    for (int i = 0; i < 4; i++)
        inb(channel->control_port);
}

static bool is_busy(const struct channel *channel)
{
    return inb(channel->control_port) & ATA_STATUS_BUSY;
}

/* The drive need not be busy during DMA. But at the end, it always sends an interrupt, and the
 * controller remembers that. */
static bool is_dma_running(const struct channel *channel)
{
    return !(inb(channel->dma_ports + DMA_STATUS) & DMA_STATUS_INTERRUPT);
}

/* Returns false if the condition is still true after the time limit. */
static bool wait_while(bool (*condition)(const struct channel *channel), struct channel *channel,
                       uint64_t milliseconds)
{
    uint64_t deadline = timer_ticks_after(milliseconds);
    let_status_settle(channel);
    while (condition(channel)) {
        if (timer_ticks() >= deadline)
            return false;
        uint64_t flags = spin_lock(&channel->lock);
        if (!channel->interrupted)
            wait_queue_sleep_until(&channel->waiting, &channel->lock, timer_ticks_after(RECHECK));
        channel->interrupted = false;
        spin_unlock(&channel->lock, flags);
    }
    return true;
}

static bool wait_while_busy(struct channel *channel, uint64_t milliseconds)
{
    return wait_while(is_busy, channel, milliseconds);
}

/* --- DMA ------------------------------------------------------------------- */

/* Reserve the memory for it. If there is none that the controller can access, it is not used. */
static void set_up_dma(struct channel *channel, uint16_t ports)
{
    uint64_t *const frames[] = { &channel->dma_table, channel->dma_buffer };
    const size_t counts[] = { 1, DMA_PIECES };
    bool usable = true;
    for (int i = 0; i < 2; i++) {
        for (size_t j = 0; j < counts[i]; j++) {
            frames[i][j] = pmm_alloc();
            usable &= frames[i][j] != 0 && frames[i][j] < DMA_MAX_ADDRESS;
        }
    }
    if (usable) {
        channel->dma_ports = ports;
        return;
    }
    for (int i = 0; i < 2; i++) {
        for (size_t j = 0; j < counts[i]; j++) {
            if (frames[i][j])
                pmm_free(frames[i][j]);
        }
    }
}

/* Copy between the frames for DMA and an ordinary buffer. */
static void copy_dma_buffer(const struct channel *channel, uint8_t *buffer, size_t size,
                            bool to_frames)
{
    for (size_t i = 0; size > 0; i++) {
        void *frame = phys_to_virt(channel->dma_buffer[i]);
        size_t piece = size < PAGE_SIZE ? size : PAGE_SIZE;
        if (to_frames)
            memcpy(frame, buffer, piece);
        else
            memcpy(buffer, frame, piece);
        buffer += piece;
        size -= piece;
    }
}

/* Tell the controller what to do. It begins with start_dma(), after the drive has its command. */
static void prepare_dma(const struct channel *channel, size_t size, bool write)
{
    struct dma_piece *table = phys_to_virt(channel->dma_table);
    for (size_t i = 0; size > 0; i++) {
        size_t piece = size < PAGE_SIZE ? size : PAGE_SIZE;
        size -= piece;
        table[i] = (struct dma_piece){
            .address = (uint32_t)channel->dma_buffer[i],
            .size = (uint16_t)piece,
            .flags = size == 0 ? DMA_PIECE_LAST : 0,
        };
    }
    outb(channel->dma_ports + DMA_COMMAND, write ? 0 : DMA_COMMAND_TO_MEMORY);
    outl(channel->dma_ports + DMA_TABLE, (uint32_t)channel->dma_table);
    uint8_t status = inb(channel->dma_ports + DMA_STATUS);
    outb(channel->dma_ports + DMA_STATUS, status | DMA_STATUS_ERROR | DMA_STATUS_INTERRUPT);
}

static void start_dma(const struct channel *channel, bool write)
{
    outb(channel->dma_ports + DMA_COMMAND,
         DMA_COMMAND_START | (write ? 0 : DMA_COMMAND_TO_MEMORY));
}

/* Wait until everything has been transferred. Returns 0 or -EIO. */
static int finish_dma(struct channel *channel)
{
    bool in_time = wait_while(is_dma_running, channel, ATA_TIMEOUT);
    uint8_t status = inb(channel->dma_ports + DMA_STATUS);
    outb(channel->dma_ports + DMA_COMMAND, 0);
    return in_time && !(status & (DMA_STATUS_ACTIVE | DMA_STATUS_ERROR)) ? 0 : -EIO;
}

/* --- Commands; all need the mutex of the channel --------------------------- */

static bool select_drive(const struct drive *drive, uint8_t bits)
{
    write_register(drive->channel, REGISTER_DRIVE,
                   (uint8_t)(DRIVE_SELECT | drive->index << 4 | bits));
    return wait_while_busy(drive->channel, ATA_TIMEOUT);
}

/* Wait until the drive has data for us or wants some. Returns 0, or -EIO if there was an error
 * instead. */
static int wait_for_data(const struct drive *drive)
{
    if (!wait_while_busy(drive->channel, ATA_TIMEOUT))
        return -EIO;
    uint8_t status = read_register(drive->channel, REGISTER_STATUS);
    status &= ATA_STATUS_ERROR | ATA_STATUS_FAULT | ATA_STATUS_DATA;
    return status == ATA_STATUS_DATA ? 0 : -EIO;
}

/* Wait until a command without data, or with all of it transferred, is finished. */
static int wait_for_end(const struct drive *drive)
{
    if (!wait_while_busy(drive->channel, ATA_TIMEOUT))
        return -EIO;
    uint8_t status = read_register(drive->channel, REGISTER_STATUS);
    return status & (ATA_STATUS_ERROR | ATA_STATUS_FAULT | ATA_STATUS_DATA) ? -EIO : 0;
}

/* Have the disk transfer several sectors per interrupt, if it can. */
static void set_block_size(struct drive *drive)
{
    if (drive->sectors_per_block <= 1)
        return;
    int error = -EIO;
    if (select_drive(drive, 0)) {
        write_register(drive->channel, REGISTER_COUNT, (uint8_t)drive->sectors_per_block);
        write_register(drive->channel, REGISTER_COMMAND, COMMAND_SET_BLOCK_SIZE);
        error = wait_for_end(drive);
    }
    if (error)
        drive->sectors_per_block = 1;
}

/* Get both drives of a channel out of whatever state they are in. */
static void reset_channel(struct channel *channel)
{
    outb(channel->control_port, CONTROL_RESET);
    thread_pause(RESET_DURATION);
    outb(channel->control_port, 0);
    thread_pause(RESET_DURATION);
    wait_while_busy(channel, ATA_TIMEOUT);
}

/* Reset the channel after a failure. This makes the drives forget their settings. */
static void recover(struct channel *channel)
{
    reset_channel(channel);
    size_t first = (size_t)(channel - channels) * DRIVES_PER_CHANNEL;
    for (size_t i = first; i < first + DRIVES_PER_CHANNEL; i++) {
        if (drives[i].channel && drives[i].ata.device.type == DISK_HARD)
            set_block_size(&drives[i]);
    }
}

/* --- Hard disks ------------------------------------------------------------ */

/* Set up the registers for a transfer and give the command. */
static int start_transfer(struct drive *drive, uint64_t sector, size_t count, bool write,
                          enum method method)
{
    struct channel *channel = drive->channel;
    bool extended = ata_needs_extended(sector, count);
    if (!select_drive(drive, (uint8_t)(ATA_DRIVE_LBA | (extended ? 0 : sector >> 24 & 0x0F))))
        return -EIO;
    if (extended) { /* each of these registers takes two bytes, the upper one first */
        write_register(channel, REGISTER_COUNT, (uint8_t)(count >> 8));
        write_register(channel, REGISTER_LBA_LOW, (uint8_t)(sector >> 24));
        write_register(channel, REGISTER_LBA_MID, (uint8_t)(sector >> 32));
        write_register(channel, REGISTER_LBA_HIGH, (uint8_t)(sector >> 40));
    }
    write_register(channel, REGISTER_COUNT, (uint8_t)count);
    write_register(channel, REGISTER_LBA_LOW, (uint8_t)sector);
    write_register(channel, REGISTER_LBA_MID, (uint8_t)(sector >> 8));
    write_register(channel, REGISTER_LBA_HIGH, (uint8_t)(sector >> 16));
    write_register(channel, REGISTER_COMMAND,
                   (write ? write_commands : read_commands)[extended][method]);
    return 0;
}

/* These two are one command, for at most ATA_MAX_TRANSFER. */

static int transfer_dma(struct drive *drive, uint64_t sector, uint8_t *buffer, size_t count,
                        bool write)
{
    struct channel *channel = drive->channel;
    size_t size = count * drive->ata.device.sector_size;
    if (write)
        copy_dma_buffer(channel, buffer, size, true);
    prepare_dma(channel, size, write);
    int error = start_transfer(drive, sector, count, write, METHOD_DMA);
    if (error)
        return error;
    start_dma(channel, write);
    error = finish_dma(channel);
    if (!error)
        error = wait_for_end(drive);
    if (!error && !write)
        copy_dma_buffer(channel, buffer, size, false);
    return error;
}

static int transfer_pio(struct drive *drive, uint64_t sector, uint8_t *buffer, size_t count,
                        bool write)
{
    uint16_t port = (uint16_t)(drive->channel->command_ports + REGISTER_DATA);
    int error = start_transfer(drive, sector, count, write,
                               drive->sectors_per_block > 1 ? METHOD_BLOCKS : METHOD_SECTORS);
    while (count > 0 && !error) {
        size_t block = count < drive->sectors_per_block ? count : drive->sectors_per_block;
        size_t size = block * drive->ata.device.sector_size;
        error = wait_for_data(drive);
        if (error)
            break;
        if (write)
            outw_repeated(port, buffer, size / 2);
        else
            inw_repeated(port, buffer, size / 2);
        buffer += size;
        count -= block;
    }
    return error ? error : wait_for_end(drive);
}

/* It has failed, but then the same worked without it. */
static void stop_using_dma(struct drive *drive)
{
    drive->dma = false;
    kprintf("ide: %s: DMA does not work, so it is not used any more\n", drive->ata.device.name);
}

static int transfer(struct ata_drive *ata, uint64_t sector, uint8_t *buffer, size_t count,
                    bool write, bool retry)
{
    struct drive *drive = (struct drive *)ata;
    mutex_lock(&drive->channel->mutex);
    bool dma = drive->dma && !retry; /* maybe that is the problem */
    int error = dma ? transfer_dma(drive, sector, buffer, count, write)
                    : transfer_pio(drive, sector, buffer, count, write);
    if (error)
        recover(drive->channel);
    else if (drive->dma && !dma)
        stop_using_dma(drive);
    mutex_unlock(&drive->channel->mutex);
    return error;
}

static int run(struct ata_drive *ata, uint8_t command)
{
    struct drive *drive = (struct drive *)ata;
    int error = -EIO;
    mutex_lock(&drive->channel->mutex);
    if (select_drive(drive, 0)) {
        write_register(drive->channel, REGISTER_COMMAND, command);
        error = wait_for_end(drive);
    }
    if (error)
        recover(drive->channel);
    mutex_unlock(&drive->channel->mutex);
    return error;
}

/* --- Optical drives -------------------------------------------------------- */

/* Send a command and read exactly `size` bytes of reply. Needs the mutex. */
static int send_packet(struct drive *drive, const uint8_t packet[ATA_PACKET_SIZE],
                       uint8_t *buffer, size_t size, bool dma)
{
    struct channel *channel = drive->channel;
    uint16_t port = (uint16_t)(channel->command_ports + REGISTER_DATA);
    if (!select_drive(drive, 0))
        return -EIO;
    if (dma)
        prepare_dma(channel, size, false);
    write_register(channel, REGISTER_FEATURES, dma ? ATA_FEATURE_DMA : 0);
    write_register(channel, REGISTER_LBA_MID, ATA_MAX_PACKET_BLOCK & 0xFF);
    write_register(channel, REGISTER_LBA_HIGH, ATA_MAX_PACKET_BLOCK >> 8);
    write_register(channel, REGISTER_COMMAND, ATA_PACKET);
    int error = wait_for_data(drive);
    if (error)
        return error;
    outw_repeated(port, packet, drive->packet_words);
    if (dma) {
        start_dma(channel, false);
        error = finish_dma(channel);
        if (!error)
            error = wait_for_end(drive);
        if (!error)
            copy_dma_buffer(channel, buffer, size, false);
        return error;
    }

    size_t done = 0;
    for (;;) {
        if (!wait_while_busy(channel, ATA_TIMEOUT))
            return -EIO;
        uint8_t status = read_register(channel, REGISTER_STATUS);
        if (status & (ATA_STATUS_ERROR | ATA_STATUS_FAULT))
            return -EIO;
        if (!(status & ATA_STATUS_DATA))
            break;
        /* The drive says how much it has got. All of that must be read, wanted or not. */
        size_t block = (size_t)read_register(channel, REGISTER_LBA_MID) |
                       (size_t)read_register(channel, REGISTER_LBA_HIGH) << 8;
        size_t words = (block + 1) / 2;
        size_t wanted = words * 2 <= size - done ? words : (size - done) / 2;
        inw_repeated(port, buffer + done, wanted);
        done += wanted * 2;
        for (size_t i = wanted; i < words; i++)
            inw(port);
    }
    return done == size ? 0 : -EIO;
}

/* The same, and if that fails, find out why. */
static int run_packet(struct ata_drive *ata, const uint8_t packet[ATA_PACKET_SIZE],
                      uint8_t *buffer, size_t size, bool dma, uint8_t sense[SCSI_SENSE_SIZE])
{
    struct drive *drive = (struct drive *)ata;
    mutex_lock(&drive->channel->mutex);
    int error = send_packet(drive, packet, buffer, size, dma && drive->dma);
    if (error && send_packet(drive, scsi_request_sense, sense, SCSI_SENSE_SIZE, false) != 0) {
        memset(sense, 0, SCSI_SENSE_SIZE);
        recover(drive->channel);
    }
    mutex_unlock(&drive->channel->mutex);
    return error;
}

/* --- Detection ------------------------------------------------------------- */

/* Ask a drive to describe itself. Returns false if there is none. */
static bool identify(struct drive *drive, uint16_t words[ATA_IDENTITY_WORDS])
{
    struct channel *channel = drive->channel;
    if (!select_drive(drive, 0))
        return false;
    write_register(channel, REGISTER_COUNT, 0);
    write_register(channel, REGISTER_LBA_LOW, 0);
    write_register(channel, REGISTER_LBA_MID, 0);
    write_register(channel, REGISTER_LBA_HIGH, 0);
    write_register(channel, REGISTER_COMMAND, ATA_IDENTIFY);
    let_status_settle(channel);
    if (read_register(channel, REGISTER_STATUS) == 0)
        return false;

    drive->ata.device.type = DISK_HARD;
    int error = wait_for_data(drive);
    unsigned signature = read_register(channel, REGISTER_LBA_MID) |
                         (unsigned)read_register(channel, REGISTER_LBA_HIGH) << 8;
    if (error && signature == PACKET_SIGNATURE) {
        drive->ata.device.type = DISK_OPTICAL;
        write_register(channel, REGISTER_COMMAND, ATA_IDENTIFY_PACKET);
        error = wait_for_data(drive);
    }
    if (error)
        return false;
    inw_repeated((uint16_t)(channel->command_ports + REGISTER_DATA), words,
                 ATA_IDENTITY_WORDS);
    return true;
}

/* The firmware chooses the fastest mode that everything involved can do. */
static bool has_dma_mode(const struct channel *channel, const uint16_t words[ATA_IDENTITY_WORDS])
{
    bool supported = words[49] & 0x0100;
    bool ultra = (words[53] & 0x0004) && (words[88] & 0x7F00);
    bool multiword = words[63] & 0x0700;
    return channel->dma_ports && supported && (ultra || multiword);
}

static const struct ata_operations operations = {
    .transfer = transfer,
    .run = run,
    .run_packet = run_packet,
};

/* Returns false if the drive is one we cannot use. Needs the mutex. */
static bool set_up(struct drive *drive, const uint16_t words[ATA_IDENTITY_WORDS])
{
    enum disk_type type = drive->ata.device.type;
    drive->ata.operations = &operations;
    if (type == DISK_OPTICAL) {
        drive->packet_words = (words[0] & 3) == 1 ? 8 : 6;
    } else {
        drive->sectors_per_block = words[47] & 0xFF;
        if (drive->sectors_per_block == 0)
            drive->sectors_per_block = 1;
        set_block_size(drive);
    }
    return ata_set_up(&drive->ata, type, words);
}

static void find_drive(struct channel *channel, unsigned index)
{
    size_t number = (size_t)(channel - channels) * DRIVES_PER_CHANNEL + index;
    struct drive *drive = &drives[number];
    char *name = drive->ata.device.name;
    drive->channel = channel;
    drive->index = index;
    memcpy(name, "hda", 3);
    name[2] = (char)('a' + number);

    uint16_t words[ATA_IDENTITY_WORDS];
    mutex_lock(&channel->mutex);
    bool found = identify(drive, words);
    bool usable = found && set_up(drive, words);
    mutex_unlock(&channel->mutex);
    if (!usable) {
        if (found)
            kprintf("ide: %s: this kind of drive is not supported\n", name);
        *drive = (struct drive){ 0 };
        return;
    }
    drive->dma = has_dma_mode(channel, words);
    ata_register(&drive->ata, "ide", drive->dma ? ", DMA" : ", PIO");
}

static void add_channel(uint16_t command_ports, uint16_t control_port, uint16_t dma_ports,
                        unsigned irq)
{
    if (inb(command_ports + REGISTER_STATUS) == STATUS_NO_DRIVES)
        return;
    if (channel_count == MAX_CHANNELS) {
        kprintf("ide: ignoring the channel at port %#x, as there are too many\n", command_ports);
        return;
    }
    struct channel *channel = &channels[channel_count];
    channel->command_ports = command_ports;
    channel->control_port = control_port;
    if (dma_ports)
        set_up_dma(channel, dma_ports);
    channel_count++;
    irq_register(irq, on_interrupt);
    reset_channel(channel);
}

/* A channel either has the ports and the line of the original PC, or is set up like other PCI
 * devices. The latter is called native mode. */
static void check_function(const struct pci_function *function)
{
    enum { NATIVE_FIRST = 1 << 0, NATIVE_SECOND = 1 << 2, DMA = 1 << 7 };
    static const struct {
        uint16_t command_ports, control_port;
        unsigned irq;
        unsigned native;
    } legacy[2] = {
        { 0x1F0, 0x3F6, 14, NATIVE_FIRST },
        { 0x170, 0x376, 15, NATIVE_SECOND },
    };

    kprintf("ide: controller at PCI %02x:%02x.%u\n", function->bus, function->device,
            function->number);
    pci_enable(function, PCI_COMMAND_IO | PCI_COMMAND_BUS_MASTER);

    unsigned interface = pci_read(function, PCI_CLASS) >> 8 & 0xFF;
    uint16_t dma_ports = 0;
    if (interface & DMA)
        dma_ports = pci_read(function, PCI_BASE_ADDRESS + 4 * 4) & 0xFFF0;
    for (unsigned i = 0; i < 2; i++, dma_ports += dma_ports ? 8 : 0) {
        if (!(interface & legacy[i].native)) {
            add_channel(legacy[i].command_ports, legacy[i].control_port, dma_ports,
                        legacy[i].irq);
            continue;
        }
        uint8_t offset = (uint8_t)(PCI_BASE_ADDRESS + 8 * i);
        uint16_t command_ports = pci_read(function, offset) & 0xFFFC;
        uint16_t control_ports = pci_read(function, (uint8_t)(offset + 4)) & 0xFFFC;
        unsigned irq = pci_interrupt_line(function);
        if (command_ports && control_ports && irq)
            add_channel(command_ports, control_ports + 2, dma_ports, irq);
        else
            kprintf("ide: channel %u has not been set up by the firmware\n", i);
    }
}

void ide_init(void)
{
    pci_find(CLASS_IDE, check_function);
    for (unsigned i = 0; i < channel_count; i++) {
        for (unsigned index = 0; index < DRIVES_PER_CHANNEL; index++)
            find_drive(&channels[i], index);
    }
}
