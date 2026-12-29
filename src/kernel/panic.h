#pragma once

#include "arch/x86_64/idt.h"

/* The name of an exception vector. */
const char *exception_name(uint64_t vector);

/* Report a fatal kernel error and halt. */
_Noreturn void panic(const char *format, ...) __attribute__((format(printf, 1, 2)));

/* Report an interrupt or exception nothing handled, with its registers, and halt. */
_Noreturn void panic_interrupt(const struct interrupt_frame *frame);
