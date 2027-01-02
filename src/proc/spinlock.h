#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * Mutual exclusion between CPUs, threads and interrupt handlers. A lock is only ever held
 * with interrupts disabled: otherwise an interrupt handler, or a thread scheduled by
 * the timer, could wait forever for the code it interrupted.
 *
 * A zero-initialised lock is unlocked.
 */
struct spinlock {
    bool locked;
};

/* Disable interrupts and take the lock. Returns the previous interrupt state, to be
 * passed to spin_unlock(). */
uint64_t spin_lock(struct spinlock *lock);
void spin_unlock(struct spinlock *lock, uint64_t flags);

/* The same without touching the interrupt state. Interrupts must be disabled. */
void spin_acquire(struct spinlock *lock);
void spin_release(struct spinlock *lock);
