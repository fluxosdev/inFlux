#include "kernel/panic.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/smp.h"
#include "lib/kprintf.h"
#include "proc/thread.h"

#define HIGHER_HALF_START   0xFFFF800000000000ull
#define BACKTRACE_MAX_DEPTH 32

/* Page fault error code bits. */
#define PF_PRESENT           (1u << 0)
#define PF_WRITE             (1u << 1)
#define PF_USER              (1u << 2)
#define PF_RESERVED_BIT      (1u << 3)
#define PF_INSTRUCTION_FETCH (1u << 4)

/* linker.ld */
extern const char __text_start[], __text_end[];

static const char *const exception_names[VECTOR_EXCEPTION_COUNT] = {
    [0]  = "#DE Divide Error",
    [1]  = "#DB Debug",
    [2]  = "NMI Non-Maskable Interrupt",
    [3]  = "#BP Breakpoint",
    [4]  = "#OF Overflow",
    [5]  = "#BR Bound Range Exceeded",
    [6]  = "#UD Invalid Opcode",
    [7]  = "#NM Device Not Available",
    [8]  = "#DF Double Fault",
    [10] = "#TS Invalid TSS",
    [11] = "#NP Segment Not Present",
    [12] = "#SS Stack-Segment Fault",
    [13] = "#GP General Protection Fault",
    [14] = "#PF Page Fault",
    [16] = "#MF x87 Floating-Point Error",
    [17] = "#AC Alignment Check",
    [18] = "#MC Machine Check",
    [19] = "#XM SIMD Floating-Point Exception",
    [20] = "#VE Virtualization Exception",
    [21] = "#CP Control Protection Exception",
    [28] = "#HV Hypervisor Injection Exception",
    [29] = "#VC VMM Communication Exception",
    [30] = "#SX Security Exception",
};

static int panicking_cpu = -1; /* its number */

struct stack_frame {
    const struct stack_frame *next;
    uint64_t return_address;
};

const char *exception_name(uint64_t vector)
{
    if (vector >= VECTOR_EXCEPTION_COUNT)
        return "Unexpected interrupt";
    return exception_names[vector] ? exception_names[vector] : "Reserved exception";
}

static bool is_kernel_text(uint64_t address)
{
    return address >= (uint64_t)__text_start && address < (uint64_t)__text_end;
}

/*
 * A return address points after the call, which can already be the next function if
 * the call never returns. Print an address inside the call instruction instead, so
 * that looking it up always gives the right function and line.
 */
static uint64_t call_site(uint64_t return_address)
{
    return return_address - 1;
}

/* Follow saved frame pointers (the kernel is built with -fno-omit-frame-pointer).
 * The chain may be corrupt, so every link is checked before it is followed. */
static void print_backtrace(const struct stack_frame *frame, int depth)
{
    while (depth < BACKTRACE_MAX_DEPTH) {
        uint64_t address = (uint64_t)frame;
        if (address < HIGHER_HALF_START || address % sizeof(uint64_t) != 0)
            break;
        if (!is_kernel_text(frame->return_address))
            break;
        kprintf("  #%-2d %016lx\n", depth++, call_site(frame->return_address));
        if (frame->next <= frame) /* callers live at higher addresses */
            break;
        frame = frame->next;
    }
}

/*
 * GCC gives leaf functions that never touch the stack no frame, whatever the flags,
 * so a fault in one hides its caller from the chain above. So does a call through a
 * bad function pointer. In both cases the return address is on top of the stack.
 * Elsewhere that slot can hold anything, hence the question mark.
 */
static void print_likely_caller(const struct interrupt_frame *frame)
{
    /* After a double fault RSP may well point at unmapped memory. */
    if (frame->vector == VECTOR_DOUBLE_FAULT)
        return;
    if (frame->rsp < HIGHER_HALF_START || frame->rsp % sizeof(uint64_t) != 0)
        return;
    uint64_t address = *(const uint64_t *)frame->rsp;
    if (is_kernel_text(address))
        kprintf("  ?   %016lx\n", call_site(address));
}

static void print_control_registers(uint64_t cr2)
{
    kprintf("CR0 %016lx  CR2 %016lx  CR3 %016lx\n", read_cr0(), cr2, read_cr3());
    kprintf("CR4 %016lx  EFER %015lx\n", read_cr4(), rdmsr(MSR_EFER));
}

static void print_thread(void)
{
    const struct thread *thread = thread_current();
    if (thread)
        kprintf("Thread %lu (%s) on CPU %u\n", thread->id, thread->name, this_cpu()->number);
}

static void print_error_code(const struct interrupt_frame *frame, uint64_t cr2)
{
    uint64_t error = frame->error_code;

    switch (frame->vector) {
    case VECTOR_PAGE_FAULT:
        kprintf("%s %s at %016lx: %s%s\n",
                error & PF_USER ? "User" : "Kernel",
                error & PF_INSTRUCTION_FETCH ? "instruction fetch"
                                             : error & PF_WRITE ? "write" : "read",
                cr2,
                error & PF_PRESENT ? "protection violation" : "page not present",
                error & PF_RESERVED_BIT ? " (reserved bit set in page tables)" : "");
        break;
    case VECTOR_INVALID_TSS:
    case VECTOR_SEGMENT_NOT_PRESENT:
    case VECTOR_STACK_FAULT:
    case VECTOR_GENERAL_PROTECTION:
        /* Non-zero means a selector caused it: bit 1 = IDT, bit 2 = LDT, else GDT. */
        if (error)
            kprintf("Caused by %s entry %lu\n",
                    error & 2 ? "IDT" : error & 4 ? "LDT" : "GDT",
                    (error & 0xFFFF) >> 3);
        break;
    }
}

_Noreturn static void finish(void)
{
    kprintf("\nSystem halted.\n");
    cpu_halt_forever();
}

/* Returns false if this CPU is in a panic already. If another one is, this does not return, so that
 * only the first one reports what has happened. */
static bool begin(void)
{
    interrupts_disable();
    int own = (int)this_cpu()->number, first = -1;
    if (!__atomic_compare_exchange_n(&panicking_cpu, &first, own, false, __ATOMIC_ACQ_REL,
                                     __ATOMIC_ACQUIRE)) {
        if (first != own)
            smp_stop();
        return false;
    }
    smp_stop_others();
    kprintf_enter_panic();
    return true;
}

_Noreturn void panic(const char *format, ...)
{
    if (!begin()) {
        kprintf("\nPanicked again while panicking.\n");
        cpu_halt_forever();
    }

    kprintf("\n================ KERNEL PANIC ================\n");
    va_list args;
    va_start(args, format);
    kvprintf(format, args);
    va_end(args);
    kprintf("\n");
    print_thread();
    kprintf("\n");

    print_control_registers(read_cr2());
    kprintf("\nBacktrace:\n");
    print_backtrace(__builtin_frame_address(0), 0);
    finish();
}

_Noreturn void panic_interrupt(const struct interrupt_frame *frame)
{
    /* Read first: another page fault would overwrite it. */
    uint64_t cr2 = read_cr2();

    if (!begin()) {
        kprintf("\nFaulted while panicking: %s at RIP %016lx, CR2 %016lx\n",
                exception_name(frame->vector), frame->rip, cr2);
        cpu_halt_forever();
    }

    kprintf("\n================ KERNEL PANIC ================\n");
    kprintf("%s (vector %lu, error code %#lx)\n",
            exception_name(frame->vector), frame->vector, frame->error_code);
    print_error_code(frame, cr2);
    print_thread();

    kprintf("\n");
    kprintf("RIP %016lx  CS  %04lx  RFLAGS %016lx\n", frame->rip, frame->cs, frame->rflags);
    kprintf("RSP %016lx  SS  %04lx\n", frame->rsp, frame->ss);
    kprintf("RAX %016lx  RBX %016lx  RCX %016lx\n", frame->rax, frame->rbx, frame->rcx);
    kprintf("RDX %016lx  RSI %016lx  RDI %016lx\n", frame->rdx, frame->rsi, frame->rdi);
    kprintf("RBP %016lx  R8  %016lx  R9  %016lx\n", frame->rbp, frame->r8, frame->r9);
    kprintf("R10 %016lx  R11 %016lx  R12 %016lx\n", frame->r10, frame->r11, frame->r12);
    kprintf("R13 %016lx  R14 %016lx  R15 %016lx\n", frame->r13, frame->r14, frame->r15);
    print_control_registers(cr2);

    kprintf("\nBacktrace:\n");
    kprintf("  #0  %016lx\n", frame->rip);
    print_likely_caller(frame);
    print_backtrace((const struct stack_frame *)frame->rbp, 1);
    finish();
}
