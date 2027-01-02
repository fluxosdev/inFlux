#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * The local APIC that each CPU has. They let the CPUs send each other interrupts. Those of devices
 * still come from the PICs (irq.h), which are connected to the one of the first CPU.
 */

/* Get the one of this CPU ready. The first CPU has to come first. */
void lapic_init(bool is_first);

/* Every handler of an interrupt from another CPU has to call this once. */
void lapic_end_of_interrupt(void);

/* Send an interrupt to one CPU or to all others. Interrupts must be disabled. */
void lapic_send(uint32_t apic_id, uint8_t vector);
void lapic_send_to_others(uint8_t vector);

/* The same with one that cannot be disabled. */
void lapic_send_nmi(uint32_t apic_id);
