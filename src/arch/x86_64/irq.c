#include "arch/x86_64/irq.h"

#include <stdbool.h>
#include <stdint.h>

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/idt.h"
#include "arch/x86_64/lapic.h"
#include "arch/x86_64/smp.h"
#include "kernel/panic.h"
#include "kernel/random.h"
#include "lib/kprintf.h"
#include "proc/thread.h"

/* The PICs default to vectors 8-15, which collide with CPU exceptions. */
#define IRQ_VECTOR_BASE VECTOR_EXCEPTION_COUNT

#define PIC1_COMMAND 0x20
#define PIC1_DATA    0x21
#define PIC2_COMMAND 0xA0
#define PIC2_DATA    0xA1

#define ICW1_INIT_WITH_ICW4 0x11
#define ICW4_8086_MODE      0x01
#define OCW2_END_OF_INTERRUPT 0x20
#define OCW3_READ_REQUESTS    0x0A
#define OCW3_READ_IN_SERVICE  0x0B

#define LINES_PER_PIC 8
#define CASCADE_LINE  2 /* where the second PIC is wired to the first */

#define MAX_HANDLERS 8 /* per line */

static irq_handler_t handlers[IRQ_COUNT][MAX_HANDLERS];
static uint16_t masked_lines = 0xFFFF;

static void write_masks(void)
{
    outb(PIC1_DATA, masked_lines & 0xFF);
    outb(PIC2_DATA, masked_lines >> 8);
}

static void pic_write(uint16_t port, uint8_t value)
{
    outb(port, value);
    outb(0x80, 0); /* unused port; gives old PICs time to settle */
}

/* When an interrupt request vanishes before the CPU acknowledges it, a PIC signals its
 * lowest-priority line instead, without marking it as in service. */
static bool is_spurious(unsigned irq)
{
    if (irq != 7 && irq != 15)
        return false;
    uint16_t port = irq == 7 ? PIC1_COMMAND : PIC2_COMMAND;
    outb(port, OCW3_READ_IN_SERVICE);
    if (inb(port) & (1 << (LINES_PER_PIC - 1)))
        return false;
    if (irq == 15) /* the first PIC did see a real request, from the second */
        outb(PIC1_COMMAND, OCW2_END_OF_INTERRUPT);
    return true;
}

static void on_interrupt(struct interrupt_frame *frame)
{
    unsigned irq = (unsigned)(frame->vector - IRQ_VECTOR_BASE);
    if (is_spurious(irq))
        return;
    random_add_time();

    /* Acknowledge first: the handler may lead to a thread switch, and it can be a long
     * time before this thread is back. Interrupts stay disabled meanwhile. */
    if (irq >= LINES_PER_PIC)
        outb(PIC2_COMMAND, OCW2_END_OF_INTERRUPT);
    outb(PIC1_COMMAND, OCW2_END_OF_INTERRUPT);

    if (!handlers[irq][0])
        panic("irq: no handler for line %u", irq);
    for (int i = 0; i < MAX_HANDLERS && handlers[irq][i]; i++)
        handlers[irq][i]();
    sched_preempt();
}

void irq_init(void)
{
    /* PIC interrupts pass through the local APIC of the first CPU, and the bootloader leaves that
     * input masked. Several CPUs need theirs for each other, but a single one can have it off, and
     * then the PICs are wired directly to the CPU. */
    if (smp_cpu_count() > 1)
        lapic_init(true);
    else
        wrmsr(MSR_APIC_BASE,
              rdmsr(MSR_APIC_BASE) & ~(APIC_BASE_ENABLE | APIC_BASE_X2APIC));

    pic_write(PIC1_COMMAND, ICW1_INIT_WITH_ICW4);
    pic_write(PIC2_COMMAND, ICW1_INIT_WITH_ICW4);
    pic_write(PIC1_DATA, IRQ_VECTOR_BASE);
    pic_write(PIC2_DATA, IRQ_VECTOR_BASE + LINES_PER_PIC);
    pic_write(PIC1_DATA, 1 << CASCADE_LINE);
    pic_write(PIC2_DATA, CASCADE_LINE);
    pic_write(PIC1_DATA, ICW4_8086_MODE);
    pic_write(PIC2_DATA, ICW4_8086_MODE);
    write_masks();

    for (unsigned irq = 0; irq < IRQ_COUNT; irq++)
        interrupt_register(IRQ_VECTOR_BASE + irq, on_interrupt);
    kprintf("irq: PICs remapped to vectors %d-%d\n", IRQ_VECTOR_BASE,
            IRQ_VECTOR_BASE + IRQ_COUNT - 1);
}

void irq_register(unsigned irq, irq_handler_t handler)
{
    if (irq >= IRQ_COUNT)
        panic("irq: there is no line %u", irq);

    uint64_t flags = interrupts_save();
    int slot = 0;
    while (slot < MAX_HANDLERS && handlers[irq][slot] && handlers[irq][slot] != handler)
        slot++;
    if (slot == MAX_HANDLERS)
        panic("irq: too many handlers for line %u", irq);
    handlers[irq][slot] = handler;
    masked_lines &= ~(1u << irq);
    if (irq >= LINES_PER_PIC)
        masked_lines &= ~(1u << CASCADE_LINE);
    write_masks();
    interrupts_restore(flags);
}

uint16_t irq_requests(void)
{
    uint64_t flags = interrupts_save();
    outb(PIC1_COMMAND, OCW3_READ_REQUESTS);
    outb(PIC2_COMMAND, OCW3_READ_REQUESTS);
    uint16_t requests = (uint16_t)(inb(PIC1_COMMAND) | inb(PIC2_COMMAND) << 8);
    interrupts_restore(flags);
    return requests;
}
