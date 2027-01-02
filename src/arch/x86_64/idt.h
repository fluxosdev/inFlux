#pragma once

#include <stdbool.h>
#include <stdint.h>

#define IDT_VECTORS 256

enum exception_vector {
    VECTOR_DIVIDE_ERROR = 0,
    VECTOR_NMI = 2,
    VECTOR_BREAKPOINT = 3,
    VECTOR_DOUBLE_FAULT = 8,
    VECTOR_INVALID_TSS = 10,
    VECTOR_SEGMENT_NOT_PRESENT = 11,
    VECTOR_STACK_FAULT = 12,
    VECTOR_GENERAL_PROTECTION = 13,
    VECTOR_PAGE_FAULT = 14,
    VECTOR_MACHINE_CHECK = 18,
    VECTOR_EXCEPTION_COUNT = 32,
};

/* Interrupts from the local APIC (lapic.h): those that other CPUs send, and one without meaning. */
enum apic_vector {
    VECTOR_TICK = 0xF0,
    VECTOR_RESCHEDULE,
    VECTOR_FLUSH,
    VECTOR_SPURIOUS = 0xFF,
};

/* CPU state at the point of interruption, in the order isr.asm pushes it. */
struct interrupt_frame {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t vector;
    uint64_t error_code; /* 0 for vectors that do not push one */
    /* Pushed by the CPU. */
    uint64_t rip, cs, rflags, rsp, ss;
};

static inline bool from_user_mode(const struct interrupt_frame *frame)
{
    return (frame->cs & 3) == 3;
}

typedef void (*interrupt_handler_t)(struct interrupt_frame *frame);

void idt_init(void);

/* All CPUs share the table, but each has to load it. idt_init() does that for the first one. */
void idt_load(void);

/* Route a vector to `handler`. Without one, an exception in user mode kills the
 * process, and everything else panics. */
void interrupt_register(uint8_t vector, interrupt_handler_t handler);
