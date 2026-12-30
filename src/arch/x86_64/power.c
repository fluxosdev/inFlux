#include "arch/x86_64/power.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/timer.h"
#include "kernel/boot.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/memory.h"
#include "mm/vmm.h"
#include "proc/thread.h"

/*
 * The firmware leaves tables in memory that describe the computer. The one we need is the FADT,
 * with the ports for power management. What has to be written there to switch the computer off is
 * in the DSDT, or one of its supplements. Those are programs in a language called AML, but this
 * one thing is a constant that can be found without running them.
 */

struct table_header {
    char signature[4];
    uint32_t length; /* with the header */
    uint8_t revision, checksum;
    char oem[6], oem_table[8];
    uint32_t oem_revision, creator, creator_revision;
} __attribute__((packed));

/* Where the search starts. The last fields are only there from revision 2 on. */
struct root_pointer {
    char signature[8];
    uint8_t checksum;
    char oem[6];
    uint8_t revision;
    uint32_t rsdt; /* a table with the addresses of all others, in 32 bits */
    uint32_t length;
    uint64_t xsdt; /* the same in 64 bits */
} __attribute__((packed));

struct register_address {
    uint8_t space, bits, offset, access;
    uint64_t address;
} __attribute__((packed));

struct fadt {
    struct table_header header;
    uint32_t facs, dsdt;
    uint8_t reserved, profile;
    uint16_t interrupt;
    uint32_t smi_command;                /* a port, or 0 if ACPI is always enabled */
    uint8_t acpi_enable, acpi_disable;   /* what to write there */
    uint8_t s4_bios, pstate;
    uint32_t event_a, event_b;
    uint32_t control_a, control_b;       /* ports; the second one is often 0 */
    uint8_t unused1[40];
    uint32_t flags;
    struct register_address reset;
    uint8_t reset_value;
    uint8_t unused2[3];
    uint64_t facs_64, dsdt_64;
} __attribute__((packed));

_Static_assert(offsetof(struct fadt, control_a) == 64 && offsetof(struct fadt, flags) == 112 &&
               offsetof(struct fadt, dsdt_64) == 140, "FADT layout");

#define FADT_RESET_SUPPORTED (1u << 10)
#define SPACE_PORT           1

/* In the control register. */
#define CONTROL_ACPI_ENABLED 0x0001
#define CONTROL_SLEEP_SHIFT  10
#define CONTROL_SLEEP_MASK   (7u << CONTROL_SLEEP_SHIFT)
#define CONTROL_SLEEP        0x2000

#define ENABLE_TIMEOUT 3000 /* milliseconds */
#define OFF_TIMEOUT    1000

/* What we have found out. The ports are 0 if there are none. */
static uint16_t control_a, control_b;
static uint8_t sleep_type_a, sleep_type_b;
static uint16_t smi_port;
static uint8_t smi_enable;
static uint16_t reset_port;
static uint8_t reset_value;

/* --- Tables ---------------------------------------------------------------- */

/* Not everything that the firmware says has to make sense, so look before accessing it. */
static bool is_mapped(uint64_t phys, uint64_t size)
{
    for (uint64_t page = align_down(phys, PAGE_SIZE); page < phys + size; page += PAGE_SIZE) {
        uint64_t unused;
        if (!paging_translate(kernel_space.root, page + hhdm_offset, &unused, NULL))
            return false;
    }
    return true;
}

static bool is_correct(const void *data, size_t size)
{
    uint8_t sum = 0;
    for (size_t i = 0; i < size; i++)
        sum += ((const uint8_t *)data)[i];
    return sum == 0;
}

/* Returns NULL if there is no table that can be used. */
static const struct table_header *get_table(uint64_t phys)
{
    if (!phys || !is_mapped(phys, sizeof(struct table_header)))
        return NULL;
    const struct table_header *table = phys_to_virt(phys);
    if (table->length < sizeof(*table) || !is_mapped(phys, table->length) ||
        !is_correct(table, table->length))
        return NULL;
    return table;
}

/* Get a number from the machine code of a table and move on. */
static bool read_number(const uint8_t **code, const uint8_t *end, uint8_t *number)
{
    if (*code >= end)
        return false;
    uint8_t first = *(*code)++;
    if (first <= 1) { /* these have a code of their own */
        *number = first;
        return true;
    }
    if (first < 0x0A || first > 0x0C) /* the prefixes for 1, 2 and 4 bytes */
        return false;
    size_t size = 1u << (first - 0x0A);
    if (size > (size_t)(end - *code))
        return false;
    *number = **code;
    *code += size;
    return true;
}

/* Look for the package "_S5_", which contains the two sleep types for switching off. */
static bool find_sleep_types(const struct table_header *table)
{
    const uint8_t *code = (const uint8_t *)(table + 1);
    const uint8_t *end = (const uint8_t *)table + table->length;
    for (; code + 8 < end; code++) {
        /* A name is defined with 08, and a package starts with 12. */
        if (memcmp(code, "_S5_", 4) != 0 || code[4] != 0x12 ||
            (code[-1] != 0x08 && !(code[-1] == '\\' && code[-2] == 0x08)))
            continue;
        const uint8_t *next = code + 5;
        next += 1 + (*next >> 6); /* its length, which says how long it is itself */
        next++;                   /* the number of elements */
        if (read_number(&next, end, &sleep_type_a) && read_number(&next, end, &sleep_type_b))
            return true;
    }
    return false;
}

/* The table has become longer with every version of ACPI. Returns the address of the DSDT. */
static uint64_t read_fadt(const struct fadt *fadt)
{
    uint32_t length = fadt->header.length;
    if (length < offsetof(struct fadt, unused1))
        return 0;
    control_a = (uint16_t)fadt->control_a;
    control_b = (uint16_t)fadt->control_b;
    smi_port = (uint16_t)fadt->smi_command;
    smi_enable = fadt->acpi_enable;
    if (length >= offsetof(struct fadt, unused2) && fadt->flags & FADT_RESET_SUPPORTED &&
        fadt->reset.space == SPACE_PORT) {
        reset_port = (uint16_t)fadt->reset.address;
        reset_value = fadt->reset_value;
    }
    return length >= sizeof(*fadt) && fadt->dsdt_64 ? fadt->dsdt_64 : fadt->dsdt;
}

void power_init(const struct boot_info *boot)
{
    if (!boot->acpi_address ||
        !is_mapped(boot->acpi_address - hhdm_offset, sizeof(struct root_pointer)))
        return;
    const struct root_pointer *root = (const void *)boot->acpi_address;
    bool wide = root->revision >= 2 && root->xsdt;
    const struct table_header *list = get_table(wide ? root->xsdt : root->rsdt);
    if (!list)
        return;

    size_t size = wide ? sizeof(uint64_t) : sizeof(uint32_t);
    bool found = false;
    for (size_t at = sizeof(*list); at + size <= list->length; at += size) {
        uint64_t address = 0;
        memcpy(&address, (const uint8_t *)list + at, size);
        const struct table_header *table = get_table(address);
        if (table && memcmp(table->signature, "FACP", 4) == 0) {
            table = get_table(read_fadt((const void *)table));
        } else if (table && memcmp(table->signature, "SSDT", 4) != 0) {
            continue;
        }
        if (table && !found)
            found = find_sleep_types(table);
    }
    if (!found)
        control_a = 0;
    kprintf("power: %s\n", control_a ? "can be switched off with ACPI" : "cannot be switched off");
}

/* --- Actions --------------------------------------------------------------- */

static void sleep_with(uint16_t port, uint8_t type)
{
    if (!port)
        return;
    uint16_t value = inw(port) & ~(CONTROL_SLEEP_MASK | CONTROL_SLEEP);
    value |= (uint16_t)((type & 7u) << CONTROL_SLEEP_SHIFT);
    outw(port, value);
    outw(port, value | CONTROL_SLEEP);
}

void power_off(void)
{
    if (!control_a)
        return;
    if (smi_port && smi_enable && !(inw(control_a) & CONTROL_ACPI_ENABLED)) {
        outb(smi_port, smi_enable);
        uint64_t deadline = timer_ticks_after(ENABLE_TIMEOUT);
        while (!(inw(control_a) & CONTROL_ACPI_ENABLED) && timer_ticks() < deadline)
            thread_pause(10);
    }
    sleep_with(control_a, sleep_type_a);
    sleep_with(control_b, sleep_type_b);
    thread_pause(OFF_TIMEOUT);
}

#define KEYBOARD_COMMAND 0x64
#define KEYBOARD_RESET   0xFE /* pulls the reset line of the CPU */

_Noreturn void power_restart(void)
{
    if (reset_port) {
        outb(reset_port, reset_value);
        thread_pause(100);
    }
    outb(KEYBOARD_COMMAND, KEYBOARD_RESET);
    thread_pause(100);

    /* An exception without any handlers makes the CPU reset itself. */
    struct {
        uint16_t limit;
        uint64_t base;
    } __attribute__((packed)) nothing = { 0, 0 };
    interrupts_disable();
    __asm__ volatile("lidt %0; int3" : : "m"(nothing));
    cpu_halt_forever();
}
