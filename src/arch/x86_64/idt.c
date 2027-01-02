#include "arch/x86_64/idt.h"

#include <stdint.h>

#include "arch/x86_64/gdt.h"
#include "kernel/panic.h"
#include "proc/process.h"

#define GATE_INTERRUPT 0x8E /* present, DPL 0, 64-bit interrupt gate (clears IF) */

struct idt_entry {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t ist;
    uint8_t attributes;
    uint16_t offset_mid;
    uint32_t offset_high;
    uint32_t reserved;
} __attribute__((packed));

_Static_assert(sizeof(struct idt_entry) == 16, "IDT entry layout is fixed by hardware");

struct idt_pointer {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

/* isr.asm */
extern const uint64_t isr_stub_table[IDT_VECTORS];
void interrupt_dispatch(struct interrupt_frame *frame);

static struct idt_entry idt[IDT_VECTORS] __attribute__((aligned(16)));
static interrupt_handler_t handlers[IDT_VECTORS];

static uint8_t ist_for_vector(int vector)
{
    switch (vector) {
    case VECTOR_DOUBLE_FAULT:  return IST_DOUBLE_FAULT;
    case VECTOR_NMI:           return IST_NMI;
    case VECTOR_MACHINE_CHECK: return IST_MACHINE_CHECK;
    default:                   return IST_NONE;
    }
}

void idt_init(void)
{
    for (int vector = 0; vector < IDT_VECTORS; vector++) {
        uint64_t stub = isr_stub_table[vector];
        idt[vector] = (struct idt_entry){
            .offset_low = stub & 0xFFFF,
            .selector = GDT_KERNEL_CODE,
            .ist = ist_for_vector(vector),
            .attributes = GATE_INTERRUPT,
            .offset_mid = (stub >> 16) & 0xFFFF,
            .offset_high = stub >> 32,
        };
    }
    idt_load();
}

void idt_load(void)
{
    struct idt_pointer pointer = {
        .limit = sizeof(idt) - 1,
        .base = (uint64_t)idt,
    };
    __asm__ volatile("lidt %0" : : "m"(pointer));
}

void interrupt_register(uint8_t vector, interrupt_handler_t handler)
{
    handlers[vector] = handler;
}

/* Called by the common stub in isr.asm with interrupts disabled. */
void interrupt_dispatch(struct interrupt_frame *frame)
{
    interrupt_handler_t handler = handlers[frame->vector];
    if (handler)
        handler(frame);
    /* The exceptions with a stack of their own are never the program's fault. */
    else if (from_user_mode(frame) && frame->vector < VECTOR_EXCEPTION_COUNT &&
             ist_for_vector((int)frame->vector) == IST_NONE)
        process_fault(frame);
    else
        panic_interrupt(frame);

    if (from_user_mode(frame))
        process_check_killed();
}
