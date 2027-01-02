#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "arch/x86_64/gdt.h"

struct boot_info;
struct thread;

/*
 * Several CPUs. All of them run threads from the same queue. Interrupts from devices only go to the
 * first one, the one that the computer has started with, and so does the timer, which passes its
 * ticks on to the others.
 */

#define MAX_CPUS 64

/* What each CPU has for itself. Its GS register leads there while it is in the kernel. */
struct cpu {
    /* The assembly code knows where these are. */
    struct cpu *self;
    uint64_t kernel_stack; /* the top of the one of the running thread */
    uint64_t user_rsp;     /* only used for a moment when a system call starts */

    struct thread *thread; /* the one that is running, or NULL before sched_init() */
    struct thread *idle;   /* runs when no other thread can; never queued */
    bool reschedule;       /* switch threads at the end of the current interrupt */
    uint64_t slice_ticks;  /* used by the running thread */
    uint64_t last_tick;    /* up to when the time has been accounted for */

    unsigned number;  /* from 0 on */
    uint32_t apic_id; /* for sending it interrupts */
    bool online;      /* it runs threads */
    bool stopped;     /* for good, because of a panic */
    uint64_t flushes_wanted, flushes_done; /* see smp_flush_tlbs() */

    uint8_t *exception_stacks; /* IST_COUNT of them, of IST_STACK_SIZE bytes */
    struct cpu_tables tables;
} __attribute__((aligned(128)));

/* The CPU that this runs on. Interrupts must be disabled, or the thread could be on another one by
 * the time the result is used. */
static inline struct cpu *this_cpu(void)
{
    struct cpu *cpu;
    __asm__ volatile("mov %%gs:%c1, %0" : "=r"(cpu) : "i"(__builtin_offsetof(struct cpu, self)));
    return cpu;
}

/* Get the CPU that the computer has started with ready. This comes before anything else that is
 * about threads, locks or interrupts. */
void smp_init(void);

/* Get the other CPUs out of the bootloader's memory, so that it can be reclaimed. They wait then. */
void smp_prepare(const struct boot_info *boot);

/* Have them run threads. Until then, disabling interrupts is enough to be undisturbed, which the
 * search for devices makes use of. */
void smp_start(void);

/* How many CPUs there are, and each of them. Before smp_start() only the first one is online. */
unsigned smp_cpu_count(void);
struct cpu *smp_cpu(unsigned number);

/* For the timer: let the others know that there was a tick. Interrupts must be disabled. */
void smp_send_tick(void);

/* Have another CPU look whether it should switch threads. Interrupts must be disabled. */
void smp_send_reschedule(const struct cpu *cpu);

/* Make all CPUs forget what they remember of the page tables, and wait until they have. This is
 * necessary after something was unmapped from the kernel's part of the address space, before the
 * page frame is used for something else. The caller may hold spinlocks. */
void smp_flush_tlbs(void);

/* Do what other CPUs wait for. Whoever waits for another CPU with interrupts disabled has to call
 * this all the time, as the other one could be waiting too. */
void smp_poll(void);

/* For a panic: stop all other CPUs, whatever they are doing. */
void smp_stop_others(void);

/* Stop this CPU, because another one has panicked. */
_Noreturn void smp_stop(void);
