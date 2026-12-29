#pragma once

#include <stdbool.h>

#include "proc/spinlock.h"
#include "proc/thread.h"

/*
 * A lock whose waiters sleep. Unlike a spinlock it can be held for a long time, with
 * interrupts enabled, and while sleeping; but interrupt handlers cannot use it.
 *
 * A zero-initialised mutex is unlocked.
 */
struct mutex {
    struct spinlock lock; /* protects the fields below */
    bool held;
    struct wait_queue waiters;
};

void mutex_lock(struct mutex *mutex);
void mutex_unlock(struct mutex *mutex);
