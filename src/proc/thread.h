#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "proc/spinlock.h"

struct address_space;
struct cpu;
struct fpu_state;
struct process;

#define THREAD_NAME_SIZE 32

enum thread_state {
    THREAD_READY,
    THREAD_RUNNING,
    THREAD_SLEEPING, /* until wake_tick */
    THREAD_BLOCKED,  /* on a wait queue */
    THREAD_DEAD,
};

struct thread {
    uint64_t rsp; /* saved stack pointer while not running */
    uint64_t id;
    char name[THREAD_NAME_SIZE];
    enum thread_state state;
    uint64_t cpu_ticks; /* timer ticks spent running */
    uint64_t wake_tick;
    uint64_t stack; /* lowest address, 0 for the boot stack */
    void (*entry)(void *argument);
    void *argument;
    struct address_space *space; /* the page tables it runs on */
    struct process *process;     /* NULL for kernel threads */
    struct fpu_state *fpu;       /* saved while not running; NULL for kernel threads */
    struct thread *next; /* in whichever queue the thread is on */
    struct wait_queue *interruptible_wait; /* what it is blocked on, if that can be cut short */
    bool interrupted; /* by thread_interrupt(); stays set */
    struct wait_queue *timed_wait; /* what it is blocked on, if only until wake_tick */
    struct thread *next_timed;     /* in the list of all that wait like that */
};

struct thread_queue {
    struct thread *head, *tail;
};

/* Threads waiting for some condition. Zero-initialised is empty. */
struct wait_queue {
    struct thread_queue threads;
};

/* Turn the running code into the first thread, on the first CPU. Preemption starts once the timer is
 * running and interrupts are enabled. */
void sched_init(void);

/* Create the thread for another CPU that runs when there is nothing else to do. Its stack is the
 * first one that the CPU uses. Returns false if memory is exhausted. */
bool sched_add_cpu(struct cpu *cpu);

/* Turn the code running on that stack into this thread. Needs disabled interrupts. */
_Noreturn void sched_run_idle(void);

/* Create a kernel thread and make it ready to run. It ends when `entry` returns. Returns
 * false if memory is exhausted. */
bool thread_create(const char *name, void (*entry)(void *argument), void *argument);

/* The same for a thread that belongs to a process and runs on its page tables. */
bool thread_create_in_process(const char *name, void (*entry)(void *argument), void *argument,
                              struct process *process, struct address_space *space);

/* Turn the running thread back into a kernel thread, so that its process can go away. */
void thread_leave_process(void);

/* The running thread, or NULL before sched_init(). */
struct thread *thread_current(void);

/* How many threads exist, counting finished ones until their memory is freed. */
unsigned thread_count(void);

/* For how many timer ticks there was no thread to run, on average over all CPUs. */
uint64_t thread_idle_ticks(void);

/* The same for one CPU. */
uint64_t thread_cpu_idle_ticks(unsigned number);

/* Let the other ready threads run first. */
void thread_yield(void);

/* Sleep for at least this long, unless interrupted. */
void thread_sleep(uint64_t milliseconds);

/* The same, but this cannot be interrupted, so it should not take long. */
void thread_pause(uint64_t milliseconds);

_Noreturn void thread_exit(void);

/*
 * Wait on `queue` for a condition protected by `lock`, which the caller must hold. The
 * lock is released while waiting and held again on return. Going to sleep and releasing
 * the lock are atomic, so a wake-up in between is not lost. As the condition may have
 * changed again by the time the thread runs, always wait in a loop:
 *
 *     while (!condition)
 *         wait_queue_sleep(&queue, &lock);
 */
void wait_queue_sleep(struct wait_queue *queue, struct spinlock *lock);
void wait_queue_wake_all(struct wait_queue *queue);

/* The same, but returns false, with the lock held, if the thread is interrupted. */
bool wait_queue_sleep_interruptible(struct wait_queue *queue, struct spinlock *lock);

/* The same, but returns false, with the lock held, if nobody has woken the thread up before
 * timer_ticks() reaches `tick`. This one cannot be interrupted. */
bool wait_queue_sleep_until(struct wait_queue *queue, struct spinlock *lock, uint64_t tick);

/* Both at once: returns false if the thread is interrupted. Whether the time is over has to be
 * checked with timer_ticks(). */
bool wait_queue_sleep_until_interruptible(struct wait_queue *queue, struct spinlock *lock,
                                          uint64_t tick);

/* Cut short whatever interruptible waiting the thread does, now or later, so that it can
 * notice that it is to end. It must not have ended already. */
void thread_interrupt(struct thread *thread);

/* For the interrupt code: wake the threads whose time has come, which one CPU has to do at every
 * timer tick; account for a tick on this CPU; and switch threads if that is due on it. All must be
 * called with interrupts disabled. */
void sched_wake_due(void);
void sched_tick(void);
void sched_preempt(void);
