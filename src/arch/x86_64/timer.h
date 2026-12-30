#pragma once

#include <stdint.h>

#define TIMER_HZ 1000

/* Start the periodic timer interrupt that drives the scheduler. */
void timer_init(void);

/* Ticks since timer_init(). */
uint64_t timer_ticks(void);

/* What timer_ticks() will be when at least this much time has passed. */
uint64_t timer_ticks_after(uint64_t milliseconds);
