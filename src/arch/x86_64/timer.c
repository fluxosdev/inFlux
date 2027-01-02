#include "arch/x86_64/timer.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/irq.h"
#include "arch/x86_64/smp.h"
#include "drivers/gpu.h"
#include "lib/kprintf.h"
#include "proc/thread.h"

/* The 8253/8254 programmable interval timer. */
#define PIT_CHANNEL0  0x40
#define PIT_COMMAND   0x43
#define PIT_FREQUENCY 1193182

#define COMMAND_CHANNEL0_RATE_GENERATOR 0x34 /* 16-bit divisor, low byte first */

#define DIVISOR ((PIT_FREQUENCY + TIMER_HZ / 2) / TIMER_HZ)

_Static_assert(DIVISOR <= 0xFFFF, "TIMER_HZ is too low for the PIT");

static volatile uint64_t ticks; /* written only by the interrupt handler */

static void on_tick(void)
{
    ticks++;
    smp_send_tick();
    gpu_tick();
    sched_wake_due();
    sched_tick();
}

void timer_init(void)
{
    outb(PIT_COMMAND, COMMAND_CHANNEL0_RATE_GENERATOR);
    outb(PIT_CHANNEL0, DIVISOR & 0xFF);
    outb(PIT_CHANNEL0, DIVISOR >> 8);
    irq_register(IRQ_TIMER, on_tick);
    kprintf("timer: PIT at %d Hz\n", TIMER_HZ);
}

uint64_t timer_ticks(void)
{
    return ticks;
}

uint64_t timer_ticks_after(uint64_t milliseconds)
{
    /* One more, because the current tick is already partly over. */
    return ticks + (milliseconds * TIMER_HZ + 999) / 1000 + 1;
}
