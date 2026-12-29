#include "proc/spinlock.h"

#include "arch/x86_64/cpu.h"
#include "kernel/panic.h"

/* Critical sections are short, so a lock that stays taken this long is a deadlock. */
#define DEADLOCK_SPINS 10000000

void spin_acquire(struct spinlock *lock)
{
    for (int spins = 0; __atomic_exchange_n(&lock->locked, true, __ATOMIC_ACQUIRE); spins++) {
        if (spins == DEADLOCK_SPINS)
            panic("spinlock: deadlock on %p", (void *)lock);
        cpu_relax();
    }
}

void spin_release(struct spinlock *lock)
{
    __atomic_store_n(&lock->locked, false, __ATOMIC_RELEASE);
}

uint64_t spin_lock(struct spinlock *lock)
{
    uint64_t flags = interrupts_save();
    spin_acquire(lock);
    return flags;
}

void spin_unlock(struct spinlock *lock, uint64_t flags)
{
    spin_release(lock);
    interrupts_restore(flags);
}
