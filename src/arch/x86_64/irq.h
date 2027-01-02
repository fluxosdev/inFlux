#pragma once

#include <stdint.h>

/* Hardware interrupts, delivered by the two legacy 8259 PICs. They only go to the first CPU, so no
 * two handlers ever run at the same time. But threads can run on other CPUs meanwhile, so what they
 * share with a handler needs a spinlock. */

#define IRQ_TIMER    0
#define IRQ_KEYBOARD 1
#define IRQ_MOUSE    12
#define IRQ_COUNT    16

typedef void (*irq_handler_t)(void);

/* Set up the PICs with every line masked. */
void irq_init(void);

/* Install a handler and unmask its line. The handler runs with interrupts disabled and
 * must not sleep. Several devices can have the same line, so it has to check whether its own
 * one needs something. Installing the same handler twice makes no difference. This
 * is only possible before smp_start(). */
void irq_register(unsigned irq, irq_handler_t handler);

/* The lines, as a bit mask, on which a device wants something that has not been handled. This also
 * works for those without a handler, so it can tell which line an old device uses. Only before smp_start(), too. */
uint16_t irq_requests(void);
