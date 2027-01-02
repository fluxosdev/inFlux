#include "drivers/ne2000.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/irq.h"
#include "arch/x86_64/pci.h"
#include "arch/x86_64/timer.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "net/ethernet.h"
#include "net/interface.h"
#include "net/packet.h"
#include "proc/spinlock.h"
#include "proc/thread.h"

/*
 * The NE2000 network card and its many copies, for the ISA and PCI buses. They have a DP8390 chip
 * and 16 KiB of memory of their own, which is divided into pages of 256 bytes. The first few hold
 * the frame to be sent. The others are a ring, which the chip fills with what arrives. All data
 * goes through a port, 16 bits at a time, or 32 on the PCI bus.
 *
 * An interrupt only wakes up the network thread and keeps the card quiet until that has emptied
 * the ring.
 */

/* Registers of the chip. Most of them depend on the bank that is selected in the first one. */
#define REGISTER_COMMAND 0x00

/* Bank 0, for reading or writing. */
#define REGISTER_RING_START   0x01 /* writing; pages */
#define REGISTER_RING_END     0x02
#define REGISTER_BOUNDARY     0x03 /* the last page that is free for the chip again */
#define REGISTER_SEND_PAGE    0x04
#define REGISTER_SEND_SIZE    0x05 /* two bytes, the lower one first, as in all of these */
#define REGISTER_INTERRUPTS   0x07 /* what has happened; writing a bit clears it */
#define REGISTER_DMA_ADDRESS  0x08 /* for the data port */
#define REGISTER_DMA_SIZE     0x0A
#define REGISTER_RECEIVE_MODE 0x0C
#define REGISTER_SEND_MODE    0x0D
#define REGISTER_DATA_MODE    0x0E
#define REGISTER_MASK         0x0F /* which interrupts are wanted */
#define REGISTER_ERRORS       0x0D /* reading; three counters, which this clears */
#define ERROR_COUNTERS        3

/* Bank 1. */
#define REGISTER_HARDWARE_ADDRESS 0x01
#define REGISTER_CURRENT          0x07 /* the page for the next frame that arrives */
#define REGISTER_GROUPS           0x08 /* a filter for multicast addresses */
#define GROUP_REGISTERS           8

/* Registers of the card. */
#define REGISTER_DATA  0x10
#define REGISTER_RESET 0x1F

#define COMMAND_STOP      0x01
#define COMMAND_START     0x02
#define COMMAND_SEND      0x04 /* reads as 1 until that is finished */
#define COMMAND_READ      0x08 /* what the data port does */
#define COMMAND_WRITE     0x10
#define COMMAND_NO_DMA    0x20
#define COMMAND_BANK_1    0x40

#define INTERRUPT_RECEIVED      0x01
#define INTERRUPT_SENT          0x02
#define INTERRUPT_RECEIVE_ERROR 0x04
#define INTERRUPT_SEND_ERROR    0x08
#define INTERRUPT_OVERFLOW      0x10 /* the ring is full, and the chip has stopped receiving */
#define INTERRUPT_DMA_DONE      0x40
#define INTERRUPT_RESET         0x80
#define INTERRUPTS_WANTED (INTERRUPT_RECEIVED | INTERRUPT_RECEIVE_ERROR | INTERRUPT_OVERFLOW)

#define DATA_MODE_16_BITS 0x01
#define DATA_MODE_NORMAL  0x08 /* and not loopback */
#define DATA_MODE_FIFO    0x40 /* bus transfers of 8 bytes at a time */

#define RECEIVE_BROADCAST 0x04
#define RECEIVE_NOTHING   0x20
#define SEND_NORMAL       0x00
#define SEND_LOOPBACK     0x02

/* The memory, in pages. */
#define PAGE_BYTES 256
#define SEND_PAGE  0x40
#define RING_START 0x46 /* after room for the largest frame */
#define RING_END   0x80
#define RING_PAGES (RING_END - RING_START)

_Static_assert((RING_START - SEND_PAGE) * PAGE_BYTES >= ETHERNET_MAX_FRAME, "frames have to fit");

/* What the chip puts in front of each frame. */
struct frame_header {
    uint8_t status;
    uint8_t next;  /* the page of the next one */
    uint16_t size; /* with this header, but as if it were the checksum at the end */
};

#define STATUS_INTACT 0x01

/* At the start of the memory of the card is its address, with every byte twice, and a mark that
 * says that it has 16 bits. */
#define ROM_SIZE 32
#define ROM_MARK 0x57
#define ROM_MARK_OFFSET 28

/* In milliseconds. */
#define RESET_TIMEOUT   20
#define DMA_TIMEOUT     20
#define SEND_TIMEOUT    100
#define STOP_TIME       2    /* until the chip has really stopped */
#define CHECK_INTERVAL  1000 /* in case that an interrupt gets lost */
#define POLL_INTERVAL   5    /* if there are none */

/* How many bytes can arrive at once, for TCP. This leaves a part of the ring for other things. */
#define BURST (8 * (ETHERNET_MTU - 40))

#define MAX_BATCH 64 /* frames that are taken out before others can use the network */
#define MAX_CARDS 4

#define LINE_ATTEMPTS 1000 /* each takes about a microsecond */

#define CLASS_ETHERNET 0x0200

/* PCI devices that work like an NE2000: the device in the upper half, and the vendor. */
static const struct {
    uint32_t id;
    const char *name;
} pci_models[] = {
    { 0x802910EC, "Realtek RTL8029" },    { 0x09401050, "Winbond 89C940" },
    { 0x5A5A1050, "Winbond 89C940F" },    { 0x19808C4A, "Winbond 89C940" },
    { 0x140111F6, "Compex RL2000" },      { 0x30008E2E, "KTI ET32P2" },
    { 0x50004A14, "NetVin NV5000SC" },    { 0x09261106, "VIA 86C926" },
    { 0x0E3410BD, "SureCom NE34" },
};

/* Where cards for the ISA bus usually are. */
static const uint16_t isa_ports[] = { 0x300, 0x280, 0x320, 0x340 };

struct card {
    struct interface interface; /* must come first */
    uint16_t ports;
    bool is_wide;      /* the data port takes 32 bits at a time */
    uint8_t next_page; /* of the ring, to be read next */
};

/* Held while a card shows its other bank of registers, which the interrupt handler cannot use. */
static struct spinlock bank_lock;

static struct card *cards[MAX_CARDS];
static unsigned card_count;

/* --- Registers ------------------------------------------------------------- */

static uint8_t read_register(const struct card *card, unsigned number)
{
    return inb((uint16_t)(card->ports + number));
}

static void write_register(const struct card *card, unsigned number, uint8_t value)
{
    outb((uint16_t)(card->ports + number), value);
}

static void write_pair(const struct card *card, unsigned number, unsigned value)
{
    write_register(card, number, (uint8_t)value);
    write_register(card, number + 1, (uint8_t)(value >> 8));
}

/* The page that the chip fills next. */
static uint8_t read_current_page(const struct card *card)
{
    uint64_t flags = spin_lock(&bank_lock);
    write_register(card, REGISTER_COMMAND, COMMAND_BANK_1 | COMMAND_NO_DMA | COMMAND_START);
    uint8_t page = read_register(card, REGISTER_CURRENT);
    write_register(card, REGISTER_COMMAND, COMMAND_NO_DMA | COMMAND_START);
    spin_unlock(&bank_lock, flags);
    return page;
}

/* Wait until a bit of the interrupt register is set. The interrupt handler never clears any. */
static bool wait_for(const struct card *card, uint8_t interrupt, uint64_t milliseconds)
{
    uint64_t deadline = timer_ticks_after(milliseconds);
    while (!(read_register(card, REGISTER_INTERRUPTS) & interrupt)) {
        if (timer_ticks() >= deadline)
            return false;
        cpu_relax();
    }
    return true;
}

/* --- The memory of the card ------------------------------------------------ */

static void start_dma(const struct card *card, unsigned address, size_t size, uint8_t direction)
{
    write_register(card, REGISTER_INTERRUPTS, INTERRUPT_DMA_DONE);
    write_pair(card, REGISTER_DMA_SIZE, (unsigned)size);
    write_pair(card, REGISTER_DMA_ADDRESS, address);
    write_register(card, REGISTER_COMMAND, direction | COMMAND_START);
}

static bool finish_dma(const struct card *card)
{
    bool done = wait_for(card, INTERRUPT_DMA_DONE, DMA_TIMEOUT);
    write_register(card, REGISTER_COMMAND, COMMAND_NO_DMA | COMMAND_START);
    write_register(card, REGISTER_INTERRUPTS, INTERRUPT_DMA_DONE);
    return done;
}

/* Both transfer an even number of bytes, so if the size is odd, there has to be room for one
 * more. */

static void read_memory(const struct card *card, unsigned address, void *buffer, size_t size)
{
    uint16_t port = (uint16_t)(card->ports + REGISTER_DATA);
    size = (size + 1) & ~1ul;
    start_dma(card, address, size, COMMAND_READ);
    size_t wide = card->is_wide ? size / 4 * 4 : 0;
    inl_repeated(port, buffer, wide / 4);
    inw_repeated(port, (uint8_t *)buffer + wide, (size - wide) / 2);
    finish_dma(card);
}

static bool write_memory(const struct card *card, unsigned address, const void *buffer,
                         size_t size)
{
    uint16_t port = (uint16_t)(card->ports + REGISTER_DATA);
    const uint8_t *bytes = buffer;
    size = (size + 1) & ~1ul;
    start_dma(card, address, size, COMMAND_WRITE);
    size_t wide = card->is_wide ? size / 4 * 4 : 0;
    /* Not with a single instruction, because virtual machines are slower at that. */
    for (size_t i = 0; i < wide; i += 4) {
        uint32_t value;
        memcpy(&value, bytes + i, sizeof(value));
        outl(port, value);
    }
    for (size_t i = wide; i < size; i += 2) {
        uint16_t value;
        memcpy(&value, bytes + i, sizeof(value));
        outw(port, value);
    }
    return finish_dma(card);
}

/* --- Starting -------------------------------------------------------------- */

/* Returns false if there is nothing that behaves like such a card. */
static bool reset(const struct card *card)
{
    /* This port does its work when it is read, and on some cards, when it is written. */
    write_register(card, REGISTER_RESET, read_register(card, REGISTER_RESET));
    if (!wait_for(card, INTERRUPT_RESET, RESET_TIMEOUT))
        return false;
    write_register(card, REGISTER_INTERRUPTS, 0xFF);
    return true;
}

/* Set everything up, with an empty ring. The chip does not receive anything yet. */
static void set_up(struct card *card)
{
    uint64_t flags = spin_lock(&bank_lock);
    write_register(card, REGISTER_COMMAND, COMMAND_NO_DMA | COMMAND_STOP);
    write_register(card, REGISTER_DATA_MODE,
                   DATA_MODE_16_BITS | DATA_MODE_NORMAL | DATA_MODE_FIFO);
    write_pair(card, REGISTER_DMA_SIZE, 0);
    write_register(card, REGISTER_RECEIVE_MODE, RECEIVE_NOTHING);
    write_register(card, REGISTER_SEND_MODE, SEND_LOOPBACK);
    write_register(card, REGISTER_RING_START, RING_START);
    write_register(card, REGISTER_RING_END, RING_END);
    write_register(card, REGISTER_BOUNDARY, RING_START);
    write_register(card, REGISTER_SEND_PAGE, SEND_PAGE);
    write_register(card, REGISTER_MASK, 0);
    write_register(card, REGISTER_INTERRUPTS, 0xFF);

    write_register(card, REGISTER_COMMAND, COMMAND_BANK_1 | COMMAND_NO_DMA | COMMAND_STOP);
    for (unsigned i = 0; i < HARDWARE_ADDRESS_SIZE; i++)
        write_register(card, REGISTER_HARDWARE_ADDRESS + i, card->interface.hardware_address[i]);
    for (unsigned i = 0; i < GROUP_REGISTERS; i++)
        write_register(card, REGISTER_GROUPS + i, 0);
    card->next_page = RING_START + 1;
    write_register(card, REGISTER_CURRENT, card->next_page);

    write_register(card, REGISTER_COMMAND, COMMAND_NO_DMA | COMMAND_START);
    write_register(card, REGISTER_SEND_MODE, SEND_NORMAL);
    spin_unlock(&bank_lock, flags);
}

static void start_receiving(struct card *card)
{
    write_register(card, REGISTER_RECEIVE_MODE, RECEIVE_BROADCAST);
    write_register(card, REGISTER_MASK, INTERRUPTS_WANTED);
}

/* Start again after something went wrong. */
static void recover(struct card *card)
{
    card->interface.errors++;
    reset(card);
    set_up(card);
    start_receiving(card);
}

/* --- Receiving ------------------------------------------------------------- */

/* Copy from the ring, whose end continues at its start. */
static void read_ring(const struct card *card, unsigned address, uint8_t *buffer, size_t size)
{
    size_t before_end = RING_END * PAGE_BYTES - address;
    if (size > before_end) {
        read_memory(card, address, buffer, before_end);
        buffer += before_end;
        size -= before_end;
        address = RING_START * PAGE_BYTES;
    }
    read_memory(card, address, buffer, size);
}

/* Read the next frame. Returns false if the ring is damaged. */
static bool receive_frame(struct card *card)
{
    struct frame_header header;
    unsigned address = card->next_page * PAGE_BYTES;
    read_memory(card, address, &header, sizeof(header));
    size_t size = header.size - sizeof(header);
    unsigned pages = (header.size + PAGE_BYTES - 1) / PAGE_BYTES;
    unsigned next = card->next_page + pages;
    if (next >= RING_END)
        next -= RING_PAGES;
    /* Some chips count one page more if the end of the frame just fits. */
    unsigned after = next + 1 < RING_END ? next + 1 : RING_START;
    if (header.size < sizeof(header) + sizeof(struct ethernet_header) ||
        size > ETHERNET_MAX_FRAME + sizeof(uint32_t) ||
        (header.next != next && header.next != after))
        return false;

    struct packet *packet = NULL;
    if (header.status & STATUS_INTACT && size <= ETHERNET_MAX_FRAME)
        packet = packet_create(size + 1); /* see read_memory() */
    if (packet) {
        packet->size = size;
        read_ring(card, address + sizeof(header), packet->data, size);
    } else {
        card->interface.errors++;
    }
    card->next_page = header.next;
    /* This page is never used, as the ring would look empty when it is full. */
    write_register(card, REGISTER_BOUNDARY,
                   card->next_page > RING_START ? card->next_page - 1 : RING_END - 1);
    /* This comes last, because it may send an answer, for which the card can get reset. */
    if (packet)
        interface_receive(&card->interface, packet);
    return true;
}

/* Take frames out of the ring. Returns false if there may be more. */
static bool empty_ring(struct card *card)
{
    for (int i = 0; i < MAX_BATCH; i++) {
        if (card->next_page == read_current_page(card))
            return true;
        if (!receive_frame(card)) {
            recover(card);
            return true;
        }
    }
    return false;
}

/* The ring was full. The manual of the chip demands exactly these steps to make it go on. */
static void handle_overflow(struct card *card)
{
    bool sending = read_register(card, REGISTER_COMMAND) & COMMAND_SEND;
    write_register(card, REGISTER_COMMAND, COMMAND_NO_DMA | COMMAND_STOP);
    thread_pause(STOP_TIME);
    write_pair(card, REGISTER_DMA_SIZE, 0);
    bool send_again = sending && !(read_register(card, REGISTER_INTERRUPTS) &
                                   (INTERRUPT_SENT | INTERRUPT_SEND_ERROR));
    write_register(card, REGISTER_SEND_MODE, SEND_LOOPBACK);
    write_register(card, REGISTER_COMMAND, COMMAND_NO_DMA | COMMAND_START);
    while (!empty_ring(card))
        ;
    write_register(card, REGISTER_INTERRUPTS, INTERRUPT_OVERFLOW);
    write_register(card, REGISTER_SEND_MODE, SEND_NORMAL);
    if (send_again)
        write_register(card, REGISTER_COMMAND, COMMAND_NO_DMA | COMMAND_START | COMMAND_SEND);
    card->interface.errors++;
}

static void receive(struct interface *interface)
{
    struct card *card = (struct card *)interface;
    uint8_t happened = read_register(card, REGISTER_INTERRUPTS) & INTERRUPTS_WANTED;
    /* Clear them first: what arrives from here on sets them again. */
    write_register(card, REGISTER_INTERRUPTS,
                   happened & (INTERRUPT_RECEIVED | INTERRUPT_RECEIVE_ERROR));
    for (unsigned i = 0; i < ERROR_COUNTERS; i++)
        interface->errors += read_register(card, REGISTER_ERRORS + i);
    bool finished = true;
    if (happened & INTERRUPT_OVERFLOW)
        handle_overflow(card);
    else
        finished = empty_ring(card);
    if (finished) /* now the card may send interrupts again */
        write_register(card, REGISTER_MASK, INTERRUPTS_WANTED);
    else
        net_wake();
}

/* All cards share this, even if they have different lines. */
static void on_interrupt(void)
{
    for (unsigned i = 0; i < card_count; i++) {
        spin_acquire(&bank_lock);
        bool happened = read_register(cards[i], REGISTER_INTERRUPTS) & INTERRUPTS_WANTED;
        if (happened)
            write_register(cards[i], REGISTER_MASK, 0);
        spin_release(&bank_lock);
        if (happened)
            net_wake();
    }
}

/* --- Sending --------------------------------------------------------------- */

/* Wait until the frame before has left. Even the largest one takes just over a millisecond. */
static bool wait_until_sent(const struct card *card)
{
    uint64_t deadline = timer_ticks_after(SEND_TIMEOUT);
    while (read_register(card, REGISTER_COMMAND) & COMMAND_SEND) {
        if (timer_ticks() >= deadline)
            return false;
        thread_yield();
    }
    return true;
}

static void send(struct interface *interface, struct packet *packet)
{
    struct card *card = (struct card *)interface;
    if (packet->size > ETHERNET_MAX_FRAME) {
        interface->errors++;
        packet_free(packet);
        return;
    }
    if (!wait_until_sent(card))
        recover(card);
    size_t size = packet->size;
    const uint8_t *data = packet->data;
    uint8_t filled[ETHERNET_MIN_FRAME] = { 0 };
    if (size < sizeof(filled)) {
        memcpy(filled, data, size);
        data = filled;
        size = sizeof(filled);
    }
    if (write_memory(card, SEND_PAGE * PAGE_BYTES, data, size)) {
        write_register(card, REGISTER_INTERRUPTS, INTERRUPT_SENT | INTERRUPT_SEND_ERROR);
        write_register(card, REGISTER_SEND_PAGE, SEND_PAGE);
        write_pair(card, REGISTER_SEND_SIZE, (unsigned)size);
        write_register(card, REGISTER_COMMAND, COMMAND_NO_DMA | COMMAND_START | COMMAND_SEND);
    } else {
        recover(card);
    }
    packet_free(packet);
}

/* --- Finding cards --------------------------------------------------------- */

/* Read the address of the card. Returns false if this is not an NE2000. */
static bool read_rom(struct card *card)
{
    uint8_t rom[ROM_SIZE];
    write_register(card, REGISTER_COMMAND, COMMAND_NO_DMA | COMMAND_STOP);
    write_register(card, REGISTER_DATA_MODE, DATA_MODE_NORMAL | DATA_MODE_FIFO); /* 8 bits */
    write_pair(card, REGISTER_DMA_SIZE, 0);
    write_register(card, REGISTER_MASK, 0);
    write_register(card, REGISTER_INTERRUPTS, 0xFF);
    write_register(card, REGISTER_RECEIVE_MODE, RECEIVE_NOTHING);
    write_register(card, REGISTER_SEND_MODE, SEND_LOOPBACK);
    start_dma(card, 0, sizeof(rom), COMMAND_READ);
    for (size_t i = 0; i < sizeof(rom); i++)
        rom[i] = read_register(card, REGISTER_DATA);
    if (!finish_dma(card))
        return false;

    uint8_t all = 0;
    for (size_t i = 0; i < HARDWARE_ADDRESS_SIZE; i++) {
        if (rom[2 * i] != rom[2 * i + 1])
            return false;
        card->interface.hardware_address[i] = rom[2 * i];
        all |= rom[2 * i];
    }
    return rom[ROM_MARK_OFFSET] == ROM_MARK && rom[ROM_MARK_OFFSET + 2] == ROM_MARK && all != 0 &&
           !(rom[0] & 1); /* that would be a group */
}

/* Find out which interrupt line an ISA card has, by having it send one. Returns 0 if it does not
 * seem to have any. */
static unsigned find_line(const struct card *card)
{
    uint64_t flags = interrupts_save();
    uint16_t before = irq_requests();
    write_register(card, REGISTER_MASK, INTERRUPT_DMA_DONE);
    start_dma(card, 0, 2, COMMAND_READ);
    read_register(card, REGISTER_DATA);
    read_register(card, REGISTER_DATA);
    /* Time stands still without interrupts, so this cannot use wait_for(). */
    bool done = false;
    for (int i = 0; i < LINE_ATTEMPTS && !done; i++)
        done = read_register(card, REGISTER_INTERRUPTS) & INTERRUPT_DMA_DONE;
    uint16_t lines = irq_requests() & (uint16_t)~before;
    write_register(card, REGISTER_MASK, 0);
    write_register(card, REGISTER_COMMAND, COMMAND_NO_DMA | COMMAND_START);
    write_register(card, REGISTER_INTERRUPTS, INTERRUPT_DMA_DONE);
    interrupts_restore(flags);

    lines &= (uint16_t)~(1u << IRQ_TIMER | 1u << IRQ_KEYBOARD | 1u << 2 | 1u << IRQ_MOUSE);
    if (!done || lines == 0 || lines & (lines - 1)) /* none, or it is not clear which one */
        return 0;
    return (unsigned)__builtin_ctz(lines);
}

/* Try to use a card. `line` is 0 if it is not known yet. Returns whether there is one. */
static bool add_card(uint16_t ports, const char *model, unsigned line, bool is_isa)
{
    if (card_count == MAX_CARDS) {
        kprintf("ne2000: ignoring the card at port %#x, as there are too many\n", ports);
        return true;
    }
    struct card *card = kmalloc(sizeof(*card));
    if (!card) {
        kprintf("ne2000: out of memory\n");
        return false;
    }
    memset(card, 0, sizeof(*card));
    card->ports = ports;
    card->is_wide = !is_isa;
    if (!reset(card) || !read_rom(card)) {
        kfree(card);
        return false;
    }
    if (is_isa)
        line = find_line(card);
    strcpy(card->interface.model, model);
    card->interface.burst = BURST;
    card->interface.check_interval = line ? CHECK_INTERVAL : POLL_INTERVAL;
    card->interface.speed = SPEED_UNKNOWN;
    card->interface.send = send;
    card->interface.receive = receive;
    set_up(card);

    uint64_t flags = interrupts_save();
    cards[card_count++] = card;
    interrupts_restore(flags);
    if (line)
        irq_register(line, on_interrupt);
    kprintf("ne2000: %s at port %#x, ", model, ports);
    if (line)
        kprintf("IRQ %u\n", line);
    else
        kprintf("without interrupts\n");
    start_receiving(card);
    interface_add(&card->interface);
    return true;
}

static void check_function(const struct pci_function *function)
{
    uint32_t id = pci_read(function, PCI_ID);
    for (size_t i = 0; i < sizeof(pci_models) / sizeof(pci_models[0]); i++) {
        if (pci_models[i].id != id)
            continue;
        uint16_t ports = pci_port_address(function, 0);
        if (ports)
            pci_enable(function, PCI_COMMAND_IO);
        if (!ports || !add_card(ports, pci_models[i].name, pci_interrupt_line(function), false))
            kprintf("ne2000: the %s does not work\n", pci_models[i].name);
    }
}

void ne2000_init(void)
{
    pci_find(CLASS_ETHERNET, check_function);
    for (size_t i = 0; i < sizeof(isa_ports) / sizeof(isa_ports[0]); i++) {
        /* Nothing answers where there is no device, which reads as ones. */
        if (inb(isa_ports[i]) != 0xFF)
            add_card(isa_ports[i], "NE2000", 0, true);
    }
}
