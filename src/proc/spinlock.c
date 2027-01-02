#include "proc/spinlock.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/smp.h"
#include "kernel/panic.h"

/* Critical sections are short, so a lock that stays taken this long is a deadlock. In a virtual
 * machine, the CPU that has it can stand still for a while, so this is about 10 seconds. */
#define DEADLOCK_CYCLES 30000000000 /* of the time stamp counter */

void spin_acquire(struct spinlock *lock)
{
    if (!__atomic_exchange_n(&lock->locked, true, __ATOMIC_ACQUIRE))
        return;
    uint64_t start = read_tsc();
    do {
        /* Only look at it until it is free, as trying to take it slows down the other CPUs. */
        while (__atomic_load_n(&lock->locked, __ATOMIC_RELAXED)) {
            if (read_tsc() - start > DEADLOCK_CYCLES)
                panic("spinlock: deadlock on %p", (void *)lock);
            smp_poll(); /* the one that has the lock may be waiting for us */
            cpu_relax();
        }
    } while (__atomic_exchange_n(&lock->locked, true, __ATOMIC_ACQUIRE));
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
