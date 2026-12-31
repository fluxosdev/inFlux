#include "drivers/rtl8111.h"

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
#include "mm/memory.h"
#include "mm/pmm.h"
#include "mm/vmm.h"
#include "net/ethernet.h"
#include "net/interface.h"
#include "net/packet.h"
#include "proc/thread.h"

/*
 * The Realtek RTL8111, also called RTL8168, and the RTL8411, which has a card reader as well. These
 * are the network cards for 1000 Mbit/s on most mainboards.
 *
 * There are two rings of descriptors in memory, one for frames to be sent and one for those that
 * arrive. Each descriptor has the address of a buffer, and says whether that belongs to the chip or
 * to us at the moment. The chip moves the frames by itself.
 *
 * An interrupt only wakes up the network thread and keeps the card quiet until that has looked at
 * the rings. Many newer computers do not connect PCI devices to the old interrupt controllers any
 * more. Then the thread looks every millisecond, for which the rings are large enough.
 *
 * Realtek has made many versions of the chip under the same name. What they need was taken from the
 * drivers of Linux and FreeBSD, as there is no public manual for most of them.
 */

/* --- Registers ------------------------------------------------------------- */

#define REGISTER_HARDWARE_ADDRESS   0x00
#define REGISTER_GROUPS             0x08 /* a filter for multicast addresses, 64 bits */
#define REGISTER_COUNTERS           0x10 /* 64 bits; where to write what the chip has counted */
#define REGISTER_SEND_RING          0x20 /* 64 bits, as for the other ring */
#define REGISTER_COMMAND            0x37 /* 8 bits */
#define REGISTER_SEND_POLL          0x38 /* 8 bits; says that there is something to send */
#define REGISTER_MASK               0x3C /* 16 bits; which events cause interrupts */
#define REGISTER_EVENTS             0x3E /* 16 bits; what has happened; writing a bit clears it */
#define REGISTER_SEND_MODE          0x40 /* also has the version of the chip */
#define REGISTER_RECEIVE_MODE       0x44
#define REGISTER_TIMER              0x48 /* counts up, and starts from 0 when it is written */
#define REGISTER_PROTECTION         0x50 /* 8 bits; for the configuration and the address */
#define REGISTER_CONFIGURATION_2    0x53 /* 8 bits */
#define REGISTER_CONFIGURATION_3    0x54 /* 8 bits */
#define REGISTER_CONFIGURATION_5    0x56 /* 8 bits */
#define REGISTER_TIMER_LIMIT        0x58 /* when the timer causes an event, or 0 */
#define REGISTER_PHY                0x60 /* the way to the part that drives the cable */
#define REGISTER_CONNECTION         0x6C /* 8 bits */
#define REGISTER_POWER              0x6F /* 8 bits */
#define REGISTER_EXTENDED_DATA      0x70 /* for further registers, since the 8111E-VL */
#define REGISTER_EXTENDED_ACCESS    0x74
#define REGISTER_PCIE               0x80 /* the way to the part for the PCI Express link */
#define REGISTER_INTERNAL           0xB0 /* for even more of them, since the 8111G */
#define REGISTER_PHY_G              0xB8 /* replaces REGISTER_PHY since the 8111G */
#define REGISTER_PHY_SWITCH         0xD0 /* only for the 8111DP */
#define REGISTER_SAVING_H           0xD0 /* 8 bits; the same one has another use in the 8111H */
#define REGISTER_MANAGEMENT         0xD3 /* 8 bits; since the 8111E-VL */
#define REGISTER_RECEIVE_LIMIT      0xDA /* 16 bits; the largest frame */
#define REGISTER_MODE               0xE0 /* 16 bits */
#define REGISTER_INTERRUPT_DELAY    0xE2 /* 16 bits */
#define REGISTER_RECEIVE_RING       0xE4
#define REGISTER_SEND_THRESHOLD     0xEC /* 8 bits; in units of 128 bytes */
#define REGISTER_GATE               0xF0
#define REGISTER_SAVING_ASLEEP_H    0xF2 /* 8 bits */
#define REGISTERS_SIZE              0x100

#define REGISTERS_BASE_ADDRESS 2 /* which of those that a PCI device has */

#define COUNTERS_WRITE 0x08 /* together with the address; reads as 1 until that is finished */

#define COMMAND_STOP    0x80
#define COMMAND_RESET   0x10 /* reads as 1 until that is finished */
#define COMMAND_RECEIVE 0x08
#define COMMAND_SEND    0x04

#define POLL_SEND      0x40
#define POLL_INTERRUPT 0x01 /* only causes EVENT_SOFTWARE */

#define EVENT_RECEIVED      0x0001
#define EVENT_RECEIVE_ERROR 0x0002
#define EVENT_SENT          0x0004
#define EVENT_SEND_ERROR    0x0008
#define EVENT_RING_FULL     0x0010 /* a frame has arrived, but no descriptor was free */
#define EVENT_CONNECTION    0x0020
#define EVENT_SOFTWARE      0x0100
#define EVENT_TIMER         0x4000
#define EVENTS_ALL          0xFFFF /* also what one reads if there is no chip any more */
#define EVENTS_WANTED \
    (EVENT_RECEIVED | EVENT_RECEIVE_ERROR | EVENT_SENT | EVENT_SEND_ERROR | EVENT_CONNECTION)

#define SEND_NORMAL    0x03000700u /* the usual gap between frames, and any size of transfers */
#define SEND_AUTO_FIFO 0x00000080u
#define SEND_EMPTY     0x00000800u /* nothing is left to be sent */

#define RECEIVE_NORMAL    0x00000700u /* any size of transfers */
#define RECEIVE_AT_ONCE   0x0000E000u /* do not wait until there is a certain amount */
#define RECEIVE_128       0x00008000u
#define RECEIVE_MULTI     0x00004000u /* get several descriptors at a time */
#define RECEIVE_NOT_EARLY 0x00000800u
#define RECEIVE_BROADCAST 0x00000008u
#define RECEIVE_GROUPS    0x00000004u /* those that the filter lets through */
#define RECEIVE_OWN       0x00000002u /* what is for our address */
#define RECEIVE_KINDS     0x0000003Fu /* all bits of this sort */

#define PROTECTION_ON  0x00
#define PROTECTION_OFF 0xC0

#define CONFIGURATION_2_STOP_CLOCK 0x80
#define CONFIGURATION_3_LINK_OFF   0x02 /* let the link be switched off */
#define CONFIGURATION_5_SAVE_POWER 0x01

#define CONNECTION_EXISTS 0x02
#define CONNECTION_100    0x08
#define CONNECTION_1000   0x10

#define POWER_KEEP_CLOCK 0xC0 /* or the part for the cable stands still */

#define MODE_KEEP 0x2003 /* what the firmware may have chosen; the rest are features and tests */

#define MANAGEMENT_ACTIVE     0x80 /* the chip works for the remote control of the computer */
#define MANAGEMENT_SENT       0x20 /* no data is left in the chip */
#define MANAGEMENT_RECEIVED   0x10
#define MANAGEMENT_LIST_READY 0x02

#define SAVING_H_CABLE   0x40 /* in both registers: switch parts off while there is no cable */
#define SAVING_H_10_MBIT 0x80

#define GATE_CLOSED 0x00080000u /* nothing gets in */

/* What writes to a register behind another one, and reads as 1 until it is done. For reading, it is
 * the other way round. */
#define ACCESS_WRITE 0x80000000u

/* Behind REGISTER_EXTENDED_ACCESS. The bytes to be written are chosen in bits 12-15. */
#define EXTENDED_ALL_BYTES       0xF000u
#define EXTENDED_LOW_BYTES       0x3000u
#define EXTENDED_LOWEST_BYTE     0x1000u
#define EXTENDED_WAKE_FILTER_1   0xB8
#define EXTENDED_WAKE_FILTER_2   0xC0
#define EXTENDED_RECEIVE_MEMORY  0xC8
#define EXTENDED_PAUSE_END       0xCC
#define EXTENDED_PAUSE_START     0xD0
#define EXTENDED_FILTER          0xDC
#define EXTENDED_ADDRESS         0xE0 /* the hardware address as the manufacturer has set it */
#define EXTENDED_FILTER_WORKS    0x00000001u
#define EXTENDED_FILTER_H        0x0000001Cu
#define EXTENDED_SEND_MEMORY     0xE8
#define EXTENDED_BREAKS          0x1B0 /* switching the cable off between frames */
#define EXTENDED_BREAKS_ALL      0x00001003u
#define EXTENDED_UNKNOWN_H       0x5F0
#define EXTENDED_UNKNOWN_H_VALUE 0x4F87

/* Behind REGISTER_INTERNAL. */
#define INTERNAL_LISTS        0xE8DE
#define INTERNAL_LISTS_MANUAL 0x4000
#define INTERNAL_LISTS_RESET  0x8000
#define INTERNAL_MILLISECOND  0xD412 /* how many steps of a clock that is, in the 8111H */
#define INTERNAL_MILLISECOND_BITS 0x0FFF
#define INTERNAL_OFFSET       0xDD00 /* how far this chip is off, in the 8111H */
#define INTERNAL_OFFSET_CHECK 0xDD02 /* asks for it, and has its highest bit */
#define INTERNAL_OFFSET_ASK   0x807D
#define INTERNAL_OFFSET_HIGH  0x0080

/* The part that drives the cable (PHY). Its first registers are the same for all manufacturers. */
#define PHY_CONTROL          0
#define PHY_STATUS           1
#define PHY_ADVERTISE        4 /* what we can do, for the other side */
#define PHY_OTHER_SIDE       5 /* what that can do */
#define PHY_ADVERTISE_1000   9
#define PHY_OTHER_SIDE_1000  10
#define PHY_WAKE             14
#define PHY_PAGE             31
#define PHY_REGISTER_SHIFT   16
#define PHY_G_BASE           0xA400 /* where they are behind REGISTER_PHY_G */
#define PHY_SWITCH_CLOSED    0x00020000u

/* Further ones in the 8111H, behind REGISTER_PHY_G. */
#define PHY_H_FEATURES        0xA42C
#define PHY_H_TUNE_GAIN       0x0002
#define PHY_H_SAVING          0xA430
#define PHY_H_SAVING_ALL      0x0005 /* stop the clock for 10 Mbit/s, or all if there is no cable */
#define PHY_H_PARAMETER       0xA436 /* which one is in the next register */
#define PHY_H_PARAMETER_VALUE 0xA438
#define PHY_H_MODES           0xA442
#define PHY_H_MODES_SAVING    0x0080
#define PHY_H_MODES_10_MBIT   0x0800
#define PHY_H_BREAKS          0xA5D0 /* the speeds at which we want to take breaks between frames */
#define PHY_H_FILTER          0xBCDC
#define PHY_H_FILTER_BITS     0x000F
#define PHY_H_FILTER_LEVELS   0xBCDE /* four of them, with 4 bits each */
#define PHY_H_OFFSET          0xBCFC
#define PHY_H_CLOCK           0xC426 /* how long a step of the clock for the timers takes */
#define PHY_H_CLOCK_BITS      0x3FFF

#define PHY_CONTROL_RESET     0x8000 /* reads as 1 until that is finished */
#define PHY_CONTROL_NEGOTIATE 0x1000 /* agree with the other side on the speed */
#define PHY_CONTROL_RESTART   0x0200
#define PHY_ADVERTISE_ALL     0x0DE1 /* 10 and 100 Mbit/s, and that we take breaks when asked to */
#define PHY_ADVERTISE_1000_FULL 0x0200

/* --- Descriptors ----------------------------------------------------------- */

struct descriptor {
    volatile uint32_t status; /* with the size of the buffer or the frame */
    volatile uint32_t tag;    /* for virtual networks, which we do not use */
    uint64_t buffer;          /* physical address */
};

_Static_assert(sizeof(struct descriptor) == 16, "RTL8111 descriptor layout");

#define STATUS_CHIP  0x80000000u /* it belongs to the chip */
#define STATUS_END   0x40000000u /* the last one of the ring */
#define STATUS_FIRST 0x20000000u /* the frame starts here */
#define STATUS_LAST  0x10000000u /* and ends here */
#define STATUS_ERROR 0x00200000u /* only for receiving */
#define STATUS_SIZE  0x00003FFFu

/* How many there are. At full speed, 82 of the largest frames arrive in a millisecond. */
#define RECEIVE_COUNT 256
#define SEND_COUNT    128

/* Every buffer has a page, and nothing larger than that may arrive. This is far more than we need,
 * but Linux and Realtek's own driver do not have a limit below the size of the buffers either. */
#define RECEIVE_LIMIT PAGE_SIZE
#define CHECKSUM_SIZE 4 /* at the end of what arrives */

/* What the chip has counted since the power was switched on. */
struct counters {
    uint64_t sent, received, send_errors;
    uint32_t receive_errors;
    uint16_t missed;  /* because there was no descriptor for them */
    uint16_t uneven;  /* not a whole number of bytes */
    uint32_t collisions[2];
    uint64_t received_own, received_broadcast;
    uint32_t received_group;
    uint16_t aborted, underrun;
};

_Static_assert(sizeof(struct counters) == 64, "RTL8111 counters layout");

/* The ring for sending leaves enough room for them in its page. */
#define COUNTERS_OFFSET (SEND_COUNT * sizeof(struct descriptor))

_Static_assert(RECEIVE_COUNT * sizeof(struct descriptor) <= PAGE_SIZE &&
               COUNTERS_OFFSET + sizeof(struct counters) <= PAGE_SIZE,
               "a ring has to fit in a page");
_Static_assert(COUNTERS_OFFSET % 64 == 0, "the lowest bits of the address are for the command");
_Static_assert(ETHERNET_MAX_FRAME + CHECKSUM_SIZE <= RECEIVE_LIMIT, "frames have to fit");

/* --- Versions -------------------------------------------------------------- */

/* What the versions have in common, from old to new. */
enum generation {
    GENERATION_B,
    GENERATION_C,
    GENERATION_D,
    GENERATION_DP,
    GENERATION_E,
    GENERATION_E_VL, /* also the 8111F */
    GENERATION_G,    /* and most others since then */
    GENERATION_H,
};

#define VERSION_SHIFT 20 /* in the register */
#define VERSION_MASK  0x7CF
#define VERSION_MODEL 0x7C8 /* without the bits for small changes */

static const struct {
    uint16_t version;
    enum generation generation;
    const char *name;
} models[] = {
    { 0x300, GENERATION_B, "Realtek RTL8111B" },     { 0x380, GENERATION_B, "Realtek RTL8111B" },
    { 0x3C0, GENERATION_C, "Realtek RTL8111C" },     { 0x3C8, GENERATION_C, "Realtek RTL8111CP" },
    { 0x280, GENERATION_D, "Realtek RTL8111D" },     { 0x288, GENERATION_DP, "Realtek RTL8111DP" },
    { 0x2C0, GENERATION_E, "Realtek RTL8111E" },     { 0x480, GENERATION_E_VL, "Realtek RTL8111F" },
    { 0x2C8, GENERATION_E_VL, "Realtek RTL8111E-VL" },
    { 0x488, GENERATION_E_VL, "Realtek RTL8411" },
    { 0x4C0, GENERATION_G, "Realtek RTL8111G" },     { 0x500, GENERATION_G, "Realtek RTL8111EP" },
    { 0x508, GENERATION_G, "Realtek RTL8111GU" },    { 0x540, GENERATION_H, "Realtek RTL8111H" },
    { 0x548, GENERATION_G, "Realtek RTL8111FP" },    { 0x5C8, GENERATION_G, "Realtek RTL8411B" },
    { 0x6C0, GENERATION_H, "Realtek RTL8111M" },
};

#define CLASS_ETHERNET 0x0200

/* PCI devices with this chip: the device in the upper half, and the vendor. */
static const uint32_t pci_ids[] = { 0x816810EC, 0x816110EC, 0x816810FF };

/* --------------------------------------------------------------------------- */

/* In milliseconds. */
#define TIMEOUT        50  /* for anything that the chip does by itself */
#define STOP_TIME      2   /* until the last frame has got in */
#define PHY_PAUSE      1   /* between accesses */
#define PHY_WAKE_TIME  20
#define PHY_RESET_TIME 600
#define SEND_TIMEOUT   500 /* without a single frame leaving */
#define ARRIVAL_TIME   1   /* until an announced frame is there at the latest */
#define START_INTERVAL 100 /* at least, if it does not receive */
#define CHECK_INTERVAL 10  /* in case that an interrupt gets lost */
#define POLL_INTERVAL  1   /* if there are none */

#define MAX_BATCH 64 /* frames that are taken out before others can use the network */
#define MAX_CARDS 4

#define MAX_STALL_REPORTS 3 /* so that they do not fill the screen if it happens all the time */

#define LINE_ATTEMPTS 1000 /* each takes a few microseconds */
#define TIMER_SHORT   0x400

struct card {
    struct interface interface; /* must come first */
    struct pci_function function;
    volatile uint8_t *registers;
    enum generation generation;
    bool has_line;
    /* Page frames, by their physical addresses. */
    uint64_t receive_ring, send_ring;
    unsigned next_receive; /* the descriptor where the next frame arrives */
    unsigned next_send;    /* and the one for the next that we send */
    unsigned sending;      /* how many before that still belong to the chip */
    uint64_t sent_at;      /* the timer tick when it was last seen to make progress with them */
    bool not_found;        /* the last frame that it has announced was not there */
    /* For finding out what is wrong if it does not work. */
    unsigned stalls;       /* how often it has stopped receiving */
    uint64_t started_at, checked_at; /* timer ticks */
    uint64_t longest_pause;          /* between two checks since it was started, in milliseconds */
    uint64_t taken;                  /* frames since then */
};

static struct card *cards[MAX_CARDS];
static unsigned card_count;

static uint64_t milliseconds_since(uint64_t tick)
{
    return (timer_ticks() - tick) * 1000 / TIMER_HZ;
}

static uint8_t read8(const struct card *card, unsigned number)
{
    return card->registers[number];
}

static uint16_t read16(const struct card *card, unsigned number)
{
    return *(volatile uint16_t *)(card->registers + number);
}

static uint32_t read32(const struct card *card, unsigned number)
{
    return *(volatile uint32_t *)(card->registers + number);
}

static void write8(const struct card *card, unsigned number, uint8_t value)
{
    card->registers[number] = value;
}

static void write16(const struct card *card, unsigned number, uint16_t value)
{
    *(volatile uint16_t *)(card->registers + number) = value;
}

static void write32(const struct card *card, unsigned number, uint32_t value)
{
    *(volatile uint32_t *)(card->registers + number) = value;
}

/* Wait until some bits have a certain value. */
static bool wait8(const struct card *card, unsigned number, uint8_t bits, uint8_t value)
{
    uint64_t deadline = timer_ticks_after(TIMEOUT);
    while ((read8(card, number) & bits) != value) {
        if (timer_ticks() >= deadline)
            return false;
        cpu_relax();
    }
    return true;
}

static bool wait32(const struct card *card, unsigned number, uint32_t bits, uint32_t value)
{
    uint64_t deadline = timer_ticks_after(TIMEOUT);
    while ((read32(card, number) & bits) != value) {
        if (timer_ticks() >= deadline)
            return false;
        cpu_relax();
    }
    return true;
}

/* --- Registers behind others ----------------------------------------------- */

static void write_extended(const struct card *card, uint32_t number, uint32_t bytes, uint32_t value)
{
    write32(card, REGISTER_EXTENDED_DATA, value);
    write32(card, REGISTER_EXTENDED_ACCESS, ACCESS_WRITE | bytes | number);
    wait32(card, REGISTER_EXTENDED_ACCESS, ACCESS_WRITE, 0);
}

static uint32_t read_extended(const struct card *card, uint32_t number)
{
    write32(card, REGISTER_EXTENDED_ACCESS, EXTENDED_ALL_BYTES | number);
    wait32(card, REGISTER_EXTENDED_ACCESS, ACCESS_WRITE, ACCESS_WRITE);
    return read32(card, REGISTER_EXTENDED_DATA);
}

static void write_internal(const struct card *card, uint32_t number, uint16_t value)
{
    write32(card, REGISTER_INTERNAL, ACCESS_WRITE | number << 15 | value);
}

static uint16_t read_internal(const struct card *card, uint32_t number)
{
    write32(card, REGISTER_INTERNAL, number << 15);
    return (uint16_t)read32(card, REGISTER_INTERNAL);
}

static void change_internal(const struct card *card, uint32_t number, uint16_t clear, uint16_t set)
{
    uint16_t value = read_internal(card, number);
    write_internal(card, number, (uint16_t)((value & ~clear) | set));
}

static void change_pcie(const struct card *card, uint32_t number, uint16_t clear, uint16_t set)
{
    write32(card, REGISTER_PCIE, number << PHY_REGISTER_SHIFT);
    if (!wait32(card, REGISTER_PCIE, ACCESS_WRITE, ACCESS_WRITE))
        return;
    uint16_t value = (uint16_t)read32(card, REGISTER_PCIE);
    value = (uint16_t)((value & ~clear) | set);
    write32(card, REGISTER_PCIE, ACCESS_WRITE | number << PHY_REGISTER_SHIFT | value);
    wait32(card, REGISTER_PCIE, ACCESS_WRITE, 0);
    thread_pause(PHY_PAUSE);
}

static void write_phy_g(const struct card *card, uint32_t number, uint16_t value)
{
    write32(card, REGISTER_PHY_G, ACCESS_WRITE | number << 15 | value);
    wait32(card, REGISTER_PHY_G, ACCESS_WRITE, 0);
}

static uint16_t read_phy_g(const struct card *card, uint32_t number)
{
    write32(card, REGISTER_PHY_G, number << 15);
    wait32(card, REGISTER_PHY_G, ACCESS_WRITE, ACCESS_WRITE);
    return (uint16_t)read32(card, REGISTER_PHY_G);
}

static void change_phy_g(const struct card *card, uint32_t number, uint16_t clear, uint16_t set)
{
    uint16_t value = read_phy_g(card, number);
    write_phy_g(card, number, (uint16_t)((value & ~clear) | set));
}

/* In the 8111DP, something else uses this part, too. */
static void take_phy(const struct card *card)
{
    if (card->generation == GENERATION_DP)
        write32(card, REGISTER_PHY_SWITCH,
                read32(card, REGISTER_PHY_SWITCH) & ~PHY_SWITCH_CLOSED);
}

static void give_phy_back(const struct card *card)
{
    thread_pause(PHY_PAUSE);
    if (card->generation == GENERATION_DP)
        write32(card, REGISTER_PHY_SWITCH, read32(card, REGISTER_PHY_SWITCH) | PHY_SWITCH_CLOSED);
}

/* These are for the first registers, which all versions have. */
static uint16_t read_phy(const struct card *card, uint32_t number)
{
    if (card->generation >= GENERATION_G)
        return read_phy_g(card, PHY_G_BASE + number * 2);
    take_phy(card);
    write32(card, REGISTER_PHY, number << PHY_REGISTER_SHIFT);
    wait32(card, REGISTER_PHY, ACCESS_WRITE, ACCESS_WRITE);
    uint16_t value = (uint16_t)read32(card, REGISTER_PHY);
    give_phy_back(card);
    return value;
}

static void write_phy(const struct card *card, uint32_t number, uint16_t value)
{
    if (card->generation >= GENERATION_G) {
        write_phy_g(card, PHY_G_BASE + number * 2, value);
        return;
    }
    take_phy(card);
    write32(card, REGISTER_PHY, ACCESS_WRITE | number << PHY_REGISTER_SHIFT | value);
    wait32(card, REGISTER_PHY, ACCESS_WRITE, 0);
    give_phy_back(card);
}

/* --- Starting and stopping ------------------------------------------------- */

/* Bring everything to an end. After this comes a reset. */
static void stop(const struct card *card)
{
    write16(card, REGISTER_MASK, 0);
    write32(card, REGISTER_RECEIVE_MODE, read32(card, REGISTER_RECEIVE_MODE) & ~RECEIVE_KINDS);
    if (card->generation >= GENERATION_G) {
        write32(card, REGISTER_GATE, read32(card, REGISTER_GATE) | GATE_CLOSED);
        thread_pause(STOP_TIME);
        wait32(card, REGISTER_SEND_MODE, SEND_EMPTY, SEND_EMPTY);
        wait8(card, REGISTER_MANAGEMENT, MANAGEMENT_SENT | MANAGEMENT_RECEIVED,
              MANAGEMENT_SENT | MANAGEMENT_RECEIVED);
        write8(card, REGISTER_COMMAND,
               read8(card, REGISTER_COMMAND) & ~(COMMAND_RECEIVE | COMMAND_SEND));
        thread_pause(STOP_TIME);
    } else if (card->generation == GENERATION_DP) {
        wait8(card, REGISTER_SEND_POLL, POLL_SEND, 0);
    } else {
        write8(card, REGISTER_COMMAND, read8(card, REGISTER_COMMAND) | COMMAND_STOP);
        thread_pause(STOP_TIME);
        if (card->generation == GENERATION_E_VL)
            wait32(card, REGISTER_SEND_MODE, SEND_EMPTY, SEND_EMPTY);
    }
}

/* From here on, the chip does not access memory any more, until it is started. */
static bool reset(const struct card *card)
{
    write8(card, REGISTER_COMMAND, COMMAND_RESET);
    bool done = wait8(card, REGISTER_COMMAND, COMMAND_RESET, 0);
    write16(card, REGISTER_EVENTS, EVENTS_ALL);
    return done;
}

/* While the computer is switched off, the chip can receive frames for managing it. Take it back. */
static void end_management(const struct card *card)
{
    if (card->generation < GENERATION_E_VL)
        return;
    write8(card, REGISTER_MANAGEMENT, read8(card, REGISTER_MANAGEMENT) & ~MANAGEMENT_ACTIVE);
    if (card->generation < GENERATION_G)
        return;
    change_internal(card, INTERNAL_LISTS, INTERNAL_LISTS_MANUAL, 0);
    wait8(card, REGISTER_MANAGEMENT, MANAGEMENT_LIST_READY, MANAGEMENT_LIST_READY);
    change_internal(card, INTERNAL_LISTS, 0, INTERNAL_LISTS_RESET);
    wait8(card, REGISTER_MANAGEMENT, MANAGEMENT_LIST_READY, MANAGEMENT_LIST_READY);
}

/* Divide the memory of the chip, and have the filter for addresses start again. Nobody outside of
 * Realtek knows exactly what these numbers mean. */
static void set_up_extended(const struct card *card)
{
    bool is_g = card->generation >= GENERATION_G;
    write_extended(card, EXTENDED_RECEIVE_MEMORY, EXTENDED_ALL_BYTES,
                   is_g ? 0x00080002 : 0x00100002);
    write_extended(card, EXTENDED_SEND_MEMORY, EXTENDED_ALL_BYTES, 0x00100006);
    uint32_t bytes = is_g ? EXTENDED_LOWEST_BYTE : EXTENDED_ALL_BYTES;
    write_extended(card, EXTENDED_PAUSE_END, bytes, is_g ? 0x38 : 0x50);
    write_extended(card, EXTENDED_PAUSE_START, bytes, is_g ? 0x48 : 0x60);
    uint32_t filter = read_extended(card, EXTENDED_FILTER);
    write_extended(card, EXTENDED_FILTER, EXTENDED_ALL_BYTES, filter & ~EXTENDED_FILTER_WORKS);
    write_extended(card, EXTENDED_FILTER, EXTENDED_ALL_BYTES, filter | EXTENDED_FILTER_WORKS);
    write_extended(card, EXTENDED_WAKE_FILTER_1, is_g ? EXTENDED_LOW_BYTES : EXTENDED_ALL_BYTES, 0);
    write_extended(card, EXTENDED_WAKE_FILTER_2, EXTENDED_LOW_BYTES, 0);
}

/* What only the 8111H and the 8111M want after a reset, as far as it is a plain list. The numbers
 * are Realtek's, and mostly without an explanation. */
struct change {
    uint16_t number, clear, set;
};

static const struct change pcie_changes_h[] = {
    { 0x1E, 0x0800, 0x0001 }, { 0x1D, 0x0000, 0x0800 }, { 0x05, 0xFFFF, 0x2089 },
    { 0x06, 0xFFFF, 0x5881 }, { 0x04, 0xFFFF, 0x854A }, { 0x01, 0xFFFF, 0x068B },
};

static const struct change internal_changes_h[] = {
    { 0xE056, 0x00F0, 0x0000 }, { 0xE052, 0x6000, 0x8008 }, { 0xE0D6, 0x01FF, 0x017F },
    { 0xD420, 0x0FFF, 0x047F }, { 0xE63E, 0xFFFF, 0x0001 }, { 0xE63E, 0xFFFF, 0x0000 },
    { 0xC094, 0xFFFF, 0x0000 }, { 0xC09E, 0xFFFF, 0x0000 },
    { 0xE092, 0x00FF, 0x0000 }, /* do not put the PCI Express link to sleep */
    { 0xC0AC, 0x0000, 0x1F80 }, /* and if it does sleep, everything wakes it up */
};

static void set_up_h(const struct card *card)
{
    for (size_t i = 0; i < sizeof(pcie_changes_h) / sizeof(pcie_changes_h[0]); i++) {
        const struct change *change = &pcie_changes_h[i];
        change_pcie(card, change->number, change->clear, change->set);
    }
    write_extended(card, EXTENDED_FILTER, EXTENDED_ALL_BYTES,
                   read_extended(card, EXTENDED_FILTER) | EXTENDED_FILTER_H);
    write_extended(card, EXTENDED_UNKNOWN_H, EXTENDED_LOW_BYTES, EXTENDED_UNKNOWN_H_VALUE);
    write_extended(card, EXTENDED_BREAKS, EXTENDED_ALL_BYTES,
                   read_extended(card, EXTENDED_BREAKS) & ~EXTENDED_BREAKS_ALL);

    write8(card, REGISTER_SAVING_H,
           read8(card, REGISTER_SAVING_H) & ~(SAVING_H_CABLE | SAVING_H_10_MBIT));
    write8(card, REGISTER_SAVING_ASLEEP_H,
           read8(card, REGISTER_SAVING_ASLEEP_H) & ~SAVING_H_CABLE);
    write8(card, REGISTER_CONFIGURATION_3,
           read8(card, REGISTER_CONFIGURATION_3) & ~CONFIGURATION_3_LINK_OFF);

    /* The clock for the timers is not the same in every chip, but the chip knows how fast it is. */
    uint32_t count = read_phy_g(card, PHY_H_CLOCK) & PHY_H_CLOCK_BITS;
    if (count > 0)
        change_internal(card, INTERNAL_MILLISECOND, INTERNAL_MILLISECOND_BITS,
                        (uint16_t)(16000000 / count & INTERNAL_MILLISECOND_BITS));
    for (size_t i = 0; i < sizeof(internal_changes_h) / sizeof(internal_changes_h[0]); i++) {
        const struct change *change = &internal_changes_h[i];
        change_internal(card, change->number, change->clear, change->set);
    }
}

static uint32_t receive_mode(const struct card *card)
{
    switch (card->generation) {
    case GENERATION_B:
        return RECEIVE_NORMAL | RECEIVE_AT_ONCE;
    case GENERATION_C:
    case GENERATION_E_VL:
        return RECEIVE_NORMAL | RECEIVE_128 | RECEIVE_MULTI;
    case GENERATION_G:
    case GENERATION_H:
        return RECEIVE_NORMAL | RECEIVE_128 | RECEIVE_MULTI | RECEIVE_NOT_EARLY;
    default:
        return RECEIVE_NORMAL | RECEIVE_128;
    }
}

static struct descriptor *receive_descriptor(const struct card *card, unsigned index)
{
    return (struct descriptor *)phys_to_virt(card->receive_ring) + index;
}

static struct descriptor *send_descriptor(const struct card *card, unsigned index)
{
    return (struct descriptor *)phys_to_virt(card->send_ring) + index;
}

/* Let the chip have a descriptor for the next frame that arrives. */
static void offer(struct descriptor *descriptor, unsigned index)
{
    descriptor->tag = 0;
    memory_barrier();
    descriptor->status = STATUS_CHIP | (index == RECEIVE_COUNT - 1 ? STATUS_END : 0) | PAGE_SIZE;
}

static void write_ring_address(const struct card *card, unsigned number, uint64_t address)
{
    write32(card, number + 4, (uint32_t)(address >> 32));
    write32(card, number, (uint32_t)address);
}

/* Tell the chip which frames are for us. What it knows by itself is not always right. */
static void write_hardware_address(const struct card *card)
{
    uint32_t parts[2] = { 0 };
    memcpy(parts, card->interface.hardware_address, HARDWARE_ADDRESS_SIZE);
    write32(card, REGISTER_HARDWARE_ADDRESS + 4, parts[1]);
    read32(card, REGISTER_HARDWARE_ADDRESS + 4); /* this waits until it has arrived */
    write32(card, REGISTER_HARDWARE_ADDRESS, parts[0]);
    read32(card, REGISTER_HARDWARE_ADDRESS);
}

/* Set everything up after a reset, with empty rings, and start. */
static void start(struct card *card)
{
    for (unsigned i = 0; i < RECEIVE_COUNT; i++)
        offer(receive_descriptor(card, i), i);
    for (unsigned i = 0; i < SEND_COUNT; i++)
        send_descriptor(card, i)->status = i == SEND_COUNT - 1 ? STATUS_END : 0;
    card->next_receive = 0;
    card->next_send = 0;
    card->sending = 0;
    card->not_found = false;
    card->started_at = card->checked_at = timer_ticks();
    card->longest_pause = 0;
    card->taken = 0;
    memory_barrier();

    bool has_extended = card->generation >= GENERATION_E_VL;
    write8(card, REGISTER_PROTECTION, PROTECTION_OFF);
    if (card->generation >= GENERATION_E) {
        write8(card, REGISTER_CONFIGURATION_2,
               read8(card, REGISTER_CONFIGURATION_2) & ~CONFIGURATION_2_STOP_CLOCK);
        write8(card, REGISTER_CONFIGURATION_5,
               read8(card, REGISTER_CONFIGURATION_5) & ~CONFIGURATION_5_SAVE_POWER);
    }
    write_hardware_address(card);
    write16(card, REGISTER_MODE, read16(card, REGISTER_MODE) & MODE_KEEP);
    write8(card, REGISTER_SEND_THRESHOLD, has_extended ? 0x27 : 0x3F);
    if (has_extended)
        set_up_extended(card);
    if (card->generation == GENERATION_H)
        set_up_h(card);
    write16(card, REGISTER_INTERRUPT_DELAY, 0);
    write16(card, REGISTER_RECEIVE_LIMIT, RECEIVE_LIMIT);
    write_ring_address(card, REGISTER_SEND_RING, card->send_ring);
    write_ring_address(card, REGISTER_RECEIVE_RING, card->receive_ring);
    if (card->generation >= GENERATION_G)
        write32(card, REGISTER_GATE, read32(card, REGISTER_GATE) & ~GATE_CLOSED);
    write8(card, REGISTER_PROTECTION, PROTECTION_ON);
    read8(card, REGISTER_COMMAND); /* this waits until all of that has arrived */

    write8(card, REGISTER_COMMAND, COMMAND_RECEIVE | COMMAND_SEND);
    write32(card, REGISTER_SEND_MODE, SEND_NORMAL | (has_extended ? SEND_AUTO_FIFO : 0));
    /* We are in no group, but other computers send to some all the time. This way, one can see from
     * the number of packets whether any arrive, even if nobody answers us. */
    write32(card, REGISTER_GROUPS, UINT32_MAX);
    write32(card, REGISTER_GROUPS + 4, UINT32_MAX);
    write32(card, REGISTER_RECEIVE_MODE,
            receive_mode(card) | RECEIVE_BROADCAST | RECEIVE_GROUPS | RECEIVE_OWN);
}

static void restart(struct card *card)
{
    stop(card);
    reset(card);
    start(card);
}

static void change_parameter_h(const struct card *card, uint16_t number, uint16_t clear,
                               uint16_t set)
{
    write_phy_g(card, PHY_H_PARAMETER, number);
    change_phy_g(card, PHY_H_PARAMETER_VALUE, clear, set);
}

/* Adjust the part for the cable in the 8111H and the 8111M, where no two chips are quite the same.
 * It keeps this until the power is switched off. Linux also loads a program from Realtek into it if
 * it has one, but it works without that. */
static void adjust_phy_h(const struct card *card)
{
    change_parameter_h(card, 0x808A, 0x003F, 0x000A);
    change_parameter_h(card, 0x0811, 0x0000, 0x0800);
    change_phy_g(card, PHY_H_FEATURES, 0, PHY_H_TUNE_GAIN);

    write_internal(card, INTERNAL_OFFSET_CHECK, INTERNAL_OFFSET_ASK);
    uint16_t check = read_internal(card, INTERNAL_OFFSET_CHECK);
    uint16_t measured = read_internal(card, INTERNAL_OFFSET);
    uint16_t offset = (uint16_t)((measured >> 1 & 0x7FF8) | (measured & 7) |
                                 (check & INTERNAL_OFFSET_HIGH ? 0x8000 : 0));
    if (offset != 0xFFFF) /* that means that it has none */
        write_phy_g(card, PHY_H_OFFSET, offset);

    uint16_t filter = read_phy_g(card, PHY_H_FILTER) & PHY_H_FILTER_BITS;
    write_phy_g(card, PHY_H_FILTER_LEVELS, (uint16_t)(filter > 3 ? (filter - 3) * 0x1111 : 0));

    /* Linux does without these ways to save power, too, as they can make the connection worse. */
    change_phy_g(card, PHY_H_MODES, PHY_H_MODES_SAVING, PHY_H_MODES_10_MBIT);
    change_phy_g(card, PHY_H_SAVING, PHY_H_SAVING_ALL, 0);
}

/* Have the part for the cable start again, which also makes it use what has been adjusted. */
static void reset_phy(const struct card *card)
{
    write_phy(card, PHY_CONTROL, PHY_CONTROL_RESET | PHY_CONTROL_NEGOTIATE);
    uint64_t deadline = timer_ticks_after(PHY_RESET_TIME);
    do {
        thread_pause(PHY_PAUSE);
    } while (read_phy(card, PHY_CONTROL) & PHY_CONTROL_RESET && timer_ticks() < deadline);
}

/* Make the chip agree on a speed with whatever is at the other end of the cable. This goes on by
 * itself and takes a few seconds. */
static void start_connection(const struct card *card)
{
    if (card->generation == GENERATION_D || card->generation == GENERATION_E ||
        card->generation >= GENERATION_G)
        write8(card, REGISTER_POWER, read8(card, REGISTER_POWER) | POWER_KEEP_CLOCK);
    if (card->generation < GENERATION_G) {
        write_phy(card, PHY_PAGE, 0);
        write_phy(card, PHY_WAKE, 0);
    }
    write_phy(card, PHY_CONTROL, PHY_CONTROL_NEGOTIATE); /* and not switched off */
    thread_pause(PHY_WAKE_TIME);
    if (card->generation == GENERATION_H)
        adjust_phy_h(card);
    reset_phy(card);
    if (card->generation == GENERATION_H)
        write_phy_g(card, PHY_H_BREAKS, 0);
    /* Whoever used the card before may have chosen a low speed to save power. */
    write_phy(card, PHY_ADVERTISE, PHY_ADVERTISE_ALL);
    write_phy(card, PHY_ADVERTISE_1000, PHY_ADVERTISE_1000_FULL);
    write_phy(card, PHY_CONTROL, PHY_CONTROL_NEGOTIATE | PHY_CONTROL_RESTART);
}

/* --- Sending --------------------------------------------------------------- */

/* See what has been sent. If nothing leaves any more, start again. */
static void finish_sending(struct card *card)
{
    unsigned before = card->sending;
    while (card->sending > 0) {
        unsigned oldest = (card->next_send + SEND_COUNT - card->sending) % SEND_COUNT;
        if (send_descriptor(card, oldest)->status & STATUS_CHIP)
            break;
        card->sending--;
    }
    if (card->sending == 0)
        return;
    if (card->sending < before || card->interface.speed == 0) {
        card->sent_at = timer_ticks();
    } else if (timer_ticks() - card->sent_at >= SEND_TIMEOUT) {
        kprintf("rtl8111: %s does not send any more, starting it again\n", card->interface.name);
        card->interface.errors += card->sending;
        restart(card);
        return;
    }
    /* The chip can miss this if it comes just when it has finished the frame before. */
    write8(card, REGISTER_SEND_POLL, POLL_SEND);
}

static void send(struct interface *interface, struct packet *packet)
{
    struct card *card = (struct card *)interface;
    while (card->sending == SEND_COUNT && interface->speed != 0) {
        finish_sending(card);
        if (card->sending == SEND_COUNT)
            thread_pause(1);
    }
    if (packet->size > ETHERNET_MAX_FRAME || card->sending == SEND_COUNT) {
        interface->errors++;
        packet_free(packet);
        return;
    }
    unsigned index = card->next_send;
    struct descriptor *descriptor = send_descriptor(card, index);
    uint8_t *buffer = phys_to_virt(descriptor->buffer);
    size_t size = packet->size;
    memcpy(buffer, packet->data, size);
    if (size < ETHERNET_MIN_FRAME) { /* not all versions do this right by themselves */
        memset(buffer + size, 0, ETHERNET_MIN_FRAME - size);
        size = ETHERNET_MIN_FRAME;
    }
    packet_free(packet);

    if (card->sending++ == 0)
        card->sent_at = timer_ticks();
    card->next_send = (index + 1) % SEND_COUNT;
    descriptor->tag = 0;
    memory_barrier();
    descriptor->status = STATUS_CHIP | (index == SEND_COUNT - 1 ? STATUS_END : 0) | STATUS_FIRST |
                         STATUS_LAST | (uint32_t)size;
    memory_barrier();
    write8(card, REGISTER_SEND_POLL, POLL_SEND);
}

/* --- Receiving ------------------------------------------------------------- */

/* Take the next frame out of the ring. Returns false if there is none. */
static bool receive_frame(struct card *card)
{
    unsigned index = card->next_receive;
    struct descriptor *descriptor = receive_descriptor(card, index);
    uint32_t status = descriptor->status;
    if (status & STATUS_CHIP)
        return false;
    memory_barrier();

    size_t size = status & STATUS_SIZE;
    bool intact = !(status & STATUS_ERROR) && status & STATUS_FIRST && status & STATUS_LAST &&
                  size >= sizeof(struct ethernet_header) + CHECKSUM_SIZE &&
                  size <= ETHERNET_MAX_FRAME + CHECKSUM_SIZE;
    struct packet *packet = intact ? packet_create(size - CHECKSUM_SIZE) : NULL;
    if (packet)
        memcpy(packet->data, phys_to_virt(descriptor->buffer), packet->size);
    else
        card->interface.errors++;
    offer(descriptor, index);
    card->next_receive = (index + 1) % RECEIVE_COUNT;
    card->taken++;
    /* This comes last, because it may send an answer, for which the card can get reset. */
    if (packet)
        interface_receive(&card->interface, packet);
    return true;
}

/* See whether there is a cable. */
static void check_connection(struct card *card)
{
    struct interface *interface = &card->interface;
    uint8_t connection = read8(card, REGISTER_CONNECTION);
    uint32_t speed = !(connection & CONNECTION_EXISTS) ? 0 :
                     connection & CONNECTION_1000      ? 1000 :
                     connection & CONNECTION_100       ? 100 :
                                                         10;
    if (speed == interface->speed)
        return;
    interface->speed = speed;
    if (speed == 0) {
        kprintf("rtl8111: %s has no connection any more\n", interface->name);
        return;
    }
    kprintf("rtl8111: %s is connected with %u Mbit/s\n", interface->name, speed);
    card->sent_at = timer_ticks();
    interface_connected(interface);
}

/* How many descriptors the chip has given back, which we have not looked at yet. */
static unsigned count_filled(const struct card *card)
{
    unsigned count = 0;
    for (unsigned i = 0; i < RECEIVE_COUNT; i++)
        count += !(receive_descriptor(card, i)->status & STATUS_CHIP);
    return count;
}

/* An 8111H was seen to go on announcing frames without any of them getting into the ring. Start it
 * again then. This gets called if `happened` says that there is a frame, but the ring was empty. */
static void check_receiving(struct card *card, uint16_t happened)
{
    /* Once is normal: we can be faster than the announcement, and take the frame out before. */
    if (!card->not_found) {
        card->not_found = true;
        return;
    }
    if (milliseconds_since(card->started_at) < START_INTERVAL)
        return;
    thread_pause(ARRIVAL_TIME);
    if (!(receive_descriptor(card, card->next_receive)->status & STATUS_CHIP))
        return;
    if (card->stalls++ < MAX_STALL_REPORTS) {
        const char *name = card->interface.name;
        kprintf("rtl8111: %s does not receive any more, starting it again\n", name);
        kprintf("rtl8111: %s: that was after %lu frames and %lu ms, with up to %lu ms between "
                "checks\n", name, card->taken, milliseconds_since(card->started_at),
                card->longest_pause);
        kprintf("rtl8111: %s: events %04x, waiting for descriptor %u, %u others filled, ring at "
                "%x %x\n", name, happened, card->next_receive, count_filled(card),
                read32(card, REGISTER_RECEIVE_RING + 4), read32(card, REGISTER_RECEIVE_RING));
    }
    restart(card);
}

static void receive(struct interface *interface)
{
    struct card *card = (struct card *)interface;
    uint16_t happened = read16(card, REGISTER_EVENTS);
    if (happened == EVENTS_ALL)
        return;
    uint64_t pause = milliseconds_since(card->checked_at);
    if (pause > card->longest_pause)
        card->longest_pause = pause;
    card->checked_at = timer_ticks();
    /* Clear them first: what happens from here on sets them again. */
    write16(card, REGISTER_EVENTS, happened & ~EVENT_RING_FULL);
    check_connection(card);
    finish_sending(card);
    unsigned count = 0;
    while (count < MAX_BATCH && receive_frame(card))
        count++;
    if (count > 0)
        card->not_found = false;
    if (count == MAX_BATCH) {
        net_wake();
        return;
    }
    /* If the ring was full, some versions wait until this is cleared, and then look at it once. So
     * this must not happen before all descriptors belong to them again. */
    write16(card, REGISTER_EVENTS, EVENT_RING_FULL);
    if (count == 0 && happened & (EVENT_RECEIVED | EVENT_RING_FULL))
        check_receiving(card, happened);
    if (card->has_line) /* now the card may send interrupts again */
        write16(card, REGISTER_MASK, EVENTS_WANTED);
}

/* All cards share this, even if they have different lines. */
static void on_interrupt(void)
{
    for (unsigned i = 0; i < card_count; i++) {
        uint16_t happened = read16(cards[i], REGISTER_EVENTS);
        if (happened == EVENTS_ALL || !(happened & EVENTS_WANTED))
            continue;
        write16(cards[i], REGISTER_MASK, 0);
        net_wake();
    }
}

/* --- Looking for problems -------------------------------------------------- */

/* Have the chip write down what it has counted. Returns NULL if it does not manage to. */
static const struct counters *get_counters(const struct card *card)
{
    uint64_t address = card->send_ring + COUNTERS_OFFSET;
    write32(card, REGISTER_COUNTERS + 4, (uint32_t)(address >> 32));
    write32(card, REGISTER_COUNTERS, (uint32_t)address);
    write32(card, REGISTER_COUNTERS, (uint32_t)address | COUNTERS_WRITE);
    if (!wait32(card, REGISTER_COUNTERS, COUNTERS_WRITE, 0))
        return NULL;
    memory_barrier();
    return phys_to_virt(address);
}

static void report(struct interface *interface)
{
    const struct card *card = (const struct card *)interface;
    const char *name = interface->name;
    const struct counters *counters = get_counters(card);
    if (counters) {
        kprintf("rtl8111: %s: the chip has sent %lu frames, %lu failed\n", name, counters->sent,
                counters->send_errors);
        kprintf("rtl8111: %s: it has received %lu (%lu for us, %lu for all, %u for groups), "
                "%u damaged, %u missed\n", name, counters->received, counters->received_own,
                counters->received_broadcast, counters->received_group, counters->receive_errors,
                counters->missed);
    } else {
        kprintf("rtl8111: %s: the chip does not write to memory\n", name);
    }
    kprintf("rtl8111: %s: PCI %08x, registers %02x %04x %04x %08x %08x %02x %02x %04x %08x\n", name,
            pci_read(&card->function, PCI_COMMAND), read8(card, REGISTER_COMMAND),
            read16(card, REGISTER_MASK), read16(card, REGISTER_EVENTS),
            read32(card, REGISTER_SEND_MODE), read32(card, REGISTER_RECEIVE_MODE),
            read8(card, REGISTER_CONNECTION), read8(card, REGISTER_MANAGEMENT),
            read16(card, REGISTER_MODE), read32(card, REGISTER_GATE));
    kprintf("rtl8111: %s: cable %04x %04x %04x %04x %04x %04x\n", name,
            read_phy(card, PHY_CONTROL), read_phy(card, PHY_STATUS), read_phy(card, PHY_ADVERTISE),
            read_phy(card, PHY_OTHER_SIDE), read_phy(card, PHY_ADVERTISE_1000),
            read_phy(card, PHY_OTHER_SIDE_1000));
    kprintf("rtl8111: %s: descriptors %u %08x, %u %08x, %u on the way, at %lx %lx\n", name,
            card->next_receive, receive_descriptor(card, card->next_receive)->status,
            card->next_send, send_descriptor(card, card->next_send)->status, card->sending,
            card->receive_ring, card->send_ring);
    kprintf("rtl8111: %s: %lu errors, %u stalls, %lu frames in the last %lu ms, with up to %lu ms "
            "between checks\n", name, interface->errors, card->stalls, card->taken,
            milliseconds_since(card->started_at), card->longest_pause);
}

/* --- Finding cards --------------------------------------------------------- */

/* Find out which interrupt line the card has, by having it send one. What the firmware says is not
 * always right, and then nobody would answer the interrupts, which go on until somebody does.
 * Returns 0 if none arrives. */
static unsigned find_line(const struct card *card, unsigned expected)
{
    const uint16_t others = 1u << IRQ_TIMER | 1u << IRQ_KEYBOARD | 1u << 2 | 1u << IRQ_MOUSE;
    uint64_t flags = interrupts_save();
    uint16_t before = irq_requests(), lines = 0;
    write16(card, REGISTER_MASK, EVENT_SOFTWARE | EVENT_TIMER);
    write8(card, REGISTER_SEND_POLL, POLL_INTERRUPT);
    write32(card, REGISTER_TIMER_LIMIT, TIMER_SHORT); /* another way to get one */
    write32(card, REGISTER_TIMER, 0);
    for (int i = 0; i < LINE_ATTEMPTS && !lines; i++)
        lines = irq_requests() & (uint16_t)~(before | others);
    write32(card, REGISTER_TIMER_LIMIT, 0);
    write16(card, REGISTER_MASK, 0);
    write16(card, REGISTER_EVENTS, EVENT_SOFTWARE | EVENT_TIMER);
    read16(card, REGISTER_EVENTS); /* this waits until that has arrived */
    interrupts_restore(flags);

    if (expected && lines >> expected & 1)
        return expected;
    if (lines == 0 || lines & (lines - 1)) /* none, or it is not clear which one */
        return 0;
    return (unsigned)__builtin_ctz(lines);
}

static void free_ring(uint64_t ring, unsigned count)
{
    if (!ring)
        return;
    const struct descriptor *descriptors = phys_to_virt(ring);
    for (unsigned i = 0; i < count && descriptors[i].buffer; i++)
        pmm_free(descriptors[i].buffer);
    pmm_free(ring);
}

/* Returns the physical address of a ring with buffers, or 0 if memory is exhausted. */
static uint64_t create_ring(unsigned count, uint64_t limit)
{
    uint64_t ring = pmm_alloc();
    if (!ring)
        return 0;
    struct descriptor *descriptors = phys_to_virt(ring);
    memset(descriptors, 0, PAGE_SIZE);
    bool usable = ring < limit;
    for (unsigned i = 0; i < count && usable; i++) {
        descriptors[i].buffer = pmm_alloc();
        usable = descriptors[i].buffer && descriptors[i].buffer < limit;
    }
    if (usable)
        return ring;
    free_ring(ring, count);
    return 0;
}

static void identify(struct card *card, uint32_t version)
{
    /* What is not in the list is most likely newer. */
    card->generation = GENERATION_G;
    strcpy(card->interface.model, "Realtek RTL8111");
    for (size_t i = 0; i < sizeof(models) / sizeof(models[0]); i++) {
        if (models[i].version == (version & VERSION_MODEL)) {
            card->generation = models[i].generation;
            strcpy(card->interface.model, models[i].name);
        }
    }
}

static bool is_usable(const uint8_t *address)
{
    uint8_t all = 0;
    for (unsigned i = 0; i < HARDWARE_ADDRESS_SIZE; i++)
        all |= address[i];
    return all != 0 && !(address[0] & 1); /* that would be a group, or everybody */
}

static bool read_hardware_address(struct card *card)
{
    uint8_t *address = card->interface.hardware_address;
    if (card->generation >= GENERATION_G) {
        uint32_t parts[2] = { read_extended(card, EXTENDED_ADDRESS),
                              read_extended(card, EXTENDED_ADDRESS + 4) };
        memcpy(address, parts, HARDWARE_ADDRESS_SIZE);
        if (is_usable(address))
            return true;
    }
    for (unsigned i = 0; i < HARDWARE_ADDRESS_SIZE; i++)
        address[i] = read8(card, REGISTER_HARDWARE_ADDRESS + i);
    return is_usable(address);
}

/* Returns NULL, or why the card cannot be used. */
static const char *set_up(struct card *card, const struct pci_function *function)
{
    card->function = *function;
    pci_wake(function);
    pci_respect_caches(function);
    pci_keep_link_awake(function);
    uint64_t size, address = pci_memory_address(function, REGISTERS_BASE_ADDRESS, &size);
    if (!address || size < REGISTERS_SIZE)
        return "the firmware has not set it up";
    card->registers = vmm_map_device(address, REGISTERS_SIZE);
    if (!card->registers)
        return "memory is exhausted";

    /* The firmware may have left something behind that causes interrupts, or writes to memory. */
    uint64_t flags = interrupts_save();
    pci_enable(function, PCI_COMMAND_MEMORY);
    write16(card, REGISTER_MASK, 0);
    uint32_t mode = read32(card, REGISTER_SEND_MODE);
    interrupts_restore(flags);
    if (mode == UINT32_MAX)
        return "it does not answer";
    uint32_t version = mode >> VERSION_SHIFT & VERSION_MASK;
    identify(card, version);
    kprintf("rtl8111: this is a %s, version %03x\n", card->interface.model, version);
    stop(card);
    end_management(card);
    if (!reset(card))
        return "it cannot be reset";
    if (!read_hardware_address(card))
        return "it has no address";

    uint64_t limit = card->generation == GENERATION_B ? 1ull << 32 : UINT64_MAX;
    card->receive_ring = create_ring(RECEIVE_COUNT, limit);
    card->send_ring = create_ring(SEND_COUNT, limit);
    if (!card->receive_ring || !card->send_ring) {
        free_ring(card->receive_ring, RECEIVE_COUNT);
        free_ring(card->send_ring, SEND_COUNT);
        return "memory is exhausted";
    }
    pci_enable(function, PCI_COMMAND_MEMORY | PCI_COMMAND_BUS_MASTER);
    start_connection(card);
    /* The chip has to start again after the part for the cable, or it may not work with it. */
    restart(card);
    return NULL;
}

static void add_card(const struct pci_function *function)
{
    kprintf("rtl8111: card at PCI %02x:%02x.%u\n", function->bus, function->device,
            function->number);
    struct card *card = card_count < MAX_CARDS ? kmalloc(sizeof(*card)) : NULL;
    const char *problem = card_count == MAX_CARDS ? "there are too many" : "memory is exhausted";
    if (card) {
        memset(card, 0, sizeof(*card));
        problem = set_up(card, function);
    }
    if (problem) {
        kprintf("rtl8111: ignoring it, as %s\n", problem);
        kfree(card);
        return;
    }
    unsigned line = find_line(card, pci_interrupt_line(function));
    card->has_line = line != 0;
    card->interface.burst = SIZE_MAX;
    card->interface.check_interval = line ? CHECK_INTERVAL : POLL_INTERVAL;
    card->interface.send = send;
    card->interface.receive = receive;
    card->interface.report = report;

    uint64_t flags = interrupts_save();
    cards[card_count++] = card;
    interrupts_restore(flags);
    if (line) {
        irq_register(line, on_interrupt);
        kprintf("rtl8111: it has IRQ %u\n", line);
    } else {
        kprintf("rtl8111: no interrupts arrive from it, so it is checked all the time\n");
    }
    interface_add(&card->interface); /* which also has it checked for the first time */
}

static void check_function(const struct pci_function *function)
{
    uint32_t id = pci_read(function, PCI_ID);
    for (size_t i = 0; i < sizeof(pci_ids) / sizeof(pci_ids[0]); i++) {
        if (pci_ids[i] == id)
            add_card(function);
    }
}

void rtl8111_init(void)
{
    pci_find(CLASS_ETHERNET, check_function);
}
