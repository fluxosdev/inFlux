#include "proc/mutex.h"

void mutex_lock(struct mutex *mutex)
{
    uint64_t flags = spin_lock(&mutex->lock);
    while (mutex->held)
        wait_queue_sleep(&mutex->waiters, &mutex->lock);
    mutex->held = true;
    spin_unlock(&mutex->lock, flags);
}

void mutex_unlock(struct mutex *mutex)
{
    uint64_t flags = spin_lock(&mutex->lock);
    mutex->held = false;
    wait_queue_wake_all(&mutex->waiters);
    spin_unlock(&mutex->lock, flags);
}
