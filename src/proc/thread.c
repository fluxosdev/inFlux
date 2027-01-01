#include "proc/thread.h"

#include <stddef.h>

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/fpu.h"
#include "arch/x86_64/gdt.h"
#include "arch/x86_64/timer.h"
#include "arch/x86_64/usermode.h"
#include "kernel/panic.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/memory.h"
#include "mm/vmm.h"

/*
 * Preemptive round-robin scheduling on one CPU.
 *
 * Every thread has its own kernel stack. An interrupt saves the general-purpose
 * registers there (isr.asm); if the scheduler then picks another thread,
 * context_switch() moves to that thread's stack, and returning from the interrupt
 * restores the registers saved on it. The kernel itself does not touch the registers for
 * floating-point numbers, so those of programs only have to be exchanged at that point.
 *
 * sched_lock protects all scheduler state and is held across context_switch(): the
 * thread switched to releases it. That way nobody can touch, or free, a stack before
 * the CPU has left it.
 */

#define TIME_SLICE_TICKS (TIMER_HZ / 100) /* 10 ms */

/* Each stack has a slot of its own, whose lower part stays unmapped so that running
 * off the end of the stack faults. */
#define STACK_SIZE      0x4000ul
#define STACK_SLOT_SIZE 0x8000ul
#define MAX_STACKS      1024

_Static_assert(MAX_STACKS * STACK_SLOT_SIZE <= KERNEL_STACKS_SIZE, "too many stacks");

/* context_switch.asm */
void context_switch(uint64_t *save_rsp, uint64_t load_rsp);

static struct spinlock sched_lock;
static struct thread *current;
static struct thread *idle_thread; /* runs when no other thread can; never queued */
static struct thread_queue ready;
static struct thread_queue dead;     /* waiting for reap_dead_threads() */
static struct thread *sleeping;      /* sorted by wake_tick */
static struct thread *timed;         /* on wait queues with a time limit; in no order */
static unsigned slice_ticks;         /* used by the current thread */
static bool reschedule;              /* switch at the end of the current interrupt */
static uint64_t next_id;
static unsigned existing_threads = 1; /* the boot thread */

static struct spinlock stacks_lock;
static uint64_t stacks_used[MAX_STACKS / 64]; /* one bit per slot */

static struct thread boot_thread = {
    .name = "main",
    .state = THREAD_RUNNING,
    .space = &kernel_space,
};

/* --- Queues; all need sched_lock ------------------------------------------- */

static void enqueue(struct thread_queue *queue, struct thread *thread)
{
    thread->next = NULL;
    if (queue->tail)
        queue->tail->next = thread;
    else
        queue->head = thread;
    queue->tail = thread;
}

static struct thread *dequeue(struct thread_queue *queue)
{
    struct thread *thread = queue->head;
    if (thread) {
        queue->head = thread->next;
        if (!queue->head)
            queue->tail = NULL;
        thread->next = NULL;
    }
    return thread;
}

/* Remove a thread from the middle of a queue that it is on. */
static void remove_from_queue(struct thread_queue *queue, struct thread *thread)
{
    struct thread *previous = NULL, **link = &queue->head;
    while (*link != thread) {
        previous = *link;
        link = &previous->next;
    }
    *link = thread->next;
    if (queue->tail == thread)
        queue->tail = previous;
}

static void make_ready(struct thread *thread)
{
    thread->state = THREAD_READY;
    enqueue(&ready, thread);
    if (current == idle_thread)
        reschedule = true;
}

/* --- Switching ------------------------------------------------------------- */

/* Run the next ready thread. The caller holds sched_lock and has already queued the
 * current thread wherever it belongs. Returns when that thread is resumed. */
static void switch_to_next(void)
{
    struct thread *previous = current;
    struct thread *next = dequeue(&ready);
    if (!next)
        next = idle_thread;

    reschedule = false;
    slice_ticks = 0;
    next->state = THREAD_RUNNING;
    if (next == previous)
        return;
    current = next;
    if (next->stack) {
        /* User mode always enters the kernel with an empty kernel stack. */
        gdt_set_kernel_stack(next->stack + STACK_SIZE);
        syscall_set_kernel_stack(next->stack + STACK_SIZE);
    }
    if (next->space != previous->space)
        paging_activate(next->space->root);
    fpu_switch(previous->fpu, next->fpu);
    context_switch(&previous->rsp, next->rsp);
}

/* Where context_switch() lands the first time a thread runs. */
_Noreturn static void thread_start(void)
{
    spin_release(&sched_lock); /* taken by the thread that switched to us */
    interrupts_enable();
    current->entry(current->argument);
    thread_exit();
}

void sched_tick(void)
{
    spin_acquire(&sched_lock);
    current->cpu_ticks++;
    while (sleeping && sleeping->wake_tick <= timer_ticks()) {
        struct thread *thread = sleeping;
        sleeping = thread->next;
        make_ready(thread);
    }
    for (struct thread *thread = timed; thread; thread = thread->next_timed) {
        if (thread->state != THREAD_BLOCKED || thread->wake_tick > timer_ticks())
            continue;
        remove_from_queue(&thread->timed_wait->threads, thread);
        thread->timed_wait = NULL; /* tells it why it runs */
        make_ready(thread);
    }
    if (++slice_ticks >= TIME_SLICE_TICKS && ready.head)
        reschedule = true;
    spin_release(&sched_lock);
}

void sched_preempt(void)
{
    if (!reschedule)
        return;
    spin_acquire(&sched_lock);
    if (current != idle_thread)
        make_ready(current);
    switch_to_next();
    spin_release(&sched_lock);
}

void thread_yield(void)
{
    uint64_t flags = spin_lock(&sched_lock);
    make_ready(current);
    switch_to_next();
    spin_unlock(&sched_lock, flags);
}

void thread_sleep(uint64_t milliseconds)
{
    uint64_t flags = spin_lock(&sched_lock);
    if (current->interrupted) {
        spin_unlock(&sched_lock, flags);
        return;
    }
    current->wake_tick = timer_ticks_after(milliseconds);
    current->state = THREAD_SLEEPING;
    struct thread **link = &sleeping;
    while (*link && (*link)->wake_tick <= current->wake_tick)
        link = &(*link)->next;
    current->next = *link;
    *link = current;
    switch_to_next();
    spin_unlock(&sched_lock, flags);
}

static bool wait_on(struct wait_queue *queue, struct spinlock *lock, bool interruptible)
{
    /* Wakers need sched_lock, so once we hold it the caller's lock can go. */
    spin_acquire(&sched_lock);
    if (interruptible && current->interrupted) {
        spin_release(&sched_lock);
        return false;
    }
    spin_release(lock);
    current->state = THREAD_BLOCKED;
    current->interruptible_wait = interruptible ? queue : NULL;
    enqueue(&queue->threads, current);
    switch_to_next();
    bool interrupted = current->interrupted;
    spin_release(&sched_lock);
    spin_acquire(lock);
    return !interrupted;
}

void wait_queue_sleep(struct wait_queue *queue, struct spinlock *lock)
{
    wait_on(queue, lock, false);
}

bool wait_queue_sleep_interruptible(struct wait_queue *queue, struct spinlock *lock)
{
    return wait_on(queue, lock, true);
}

/* Returns whether the thread has been woken up in time. */
static bool wait_until(struct wait_queue *queue, struct spinlock *lock, uint64_t tick,
                       bool interruptible)
{
    spin_acquire(&sched_lock); /* as in wait_on() */
    if (interruptible && current->interrupted) {
        spin_release(&sched_lock);
        return false;
    }
    spin_release(lock);
    current->state = THREAD_BLOCKED;
    current->interruptible_wait = interruptible ? queue : NULL;
    current->wake_tick = tick;
    current->timed_wait = queue;
    current->next_timed = timed;
    timed = current;
    enqueue(&queue->threads, current);
    switch_to_next();

    bool woken = current->timed_wait;
    current->timed_wait = NULL;
    struct thread **link = &timed;
    while (*link != current)
        link = &(*link)->next_timed;
    *link = current->next_timed;
    spin_release(&sched_lock);
    spin_acquire(lock);
    return woken;
}

bool wait_queue_sleep_until(struct wait_queue *queue, struct spinlock *lock, uint64_t tick)
{
    return wait_until(queue, lock, tick, false);
}

bool wait_queue_sleep_until_interruptible(struct wait_queue *queue, struct spinlock *lock,
                                          uint64_t tick)
{
    wait_until(queue, lock, tick, true);
    return !__atomic_load_n(&current->interrupted, __ATOMIC_RELAXED);
}

void thread_pause(uint64_t milliseconds)
{
    struct spinlock lock = { 0 };
    struct wait_queue nobody = { 0 };
    uint64_t tick = timer_ticks_after(milliseconds);
    uint64_t flags = spin_lock(&lock);
    while (timer_ticks() < tick)
        wait_queue_sleep_until(&nobody, &lock, tick);
    spin_unlock(&lock, flags);
}

void thread_interrupt(struct thread *thread)
{
    uint64_t flags = spin_lock(&sched_lock);
    thread->interrupted = true;
    if (thread->state == THREAD_SLEEPING) {
        struct thread **link = &sleeping;
        while (*link != thread)
            link = &(*link)->next;
        *link = thread->next;
        make_ready(thread);
    } else if (thread->state == THREAD_BLOCKED && thread->interruptible_wait) {
        remove_from_queue(&thread->interruptible_wait->threads, thread);
        make_ready(thread);
    }
    spin_unlock(&sched_lock, flags);
}

void wait_queue_wake_all(struct wait_queue *queue)
{
    uint64_t flags = spin_lock(&sched_lock);
    for (struct thread *thread; (thread = dequeue(&queue->threads)) != NULL;)
        make_ready(thread);
    spin_unlock(&sched_lock, flags);
}

/* --- Creation and destruction ---------------------------------------------- */

/* Returns the lowest address of a new stack, or 0. */
static uint64_t allocate_stack(void)
{
    uint64_t stack = 0;
    uint64_t flags = spin_lock(&stacks_lock);
    for (size_t word = 0; word < MAX_STACKS / 64 && !stack; word++) {
        if (stacks_used[word] == UINT64_MAX)
            continue;
        size_t bit = (size_t)__builtin_ctzll(~stacks_used[word]);
        uint64_t slot = KERNEL_STACKS_BASE + (word * 64 + bit) * STACK_SLOT_SIZE;
        stack = slot + STACK_SLOT_SIZE - STACK_SIZE;
        stacks_used[word] |= 1ul << bit;
    }
    spin_unlock(&stacks_lock, flags);
    return stack;
}

static void release_stack_slot(uint64_t stack)
{
    size_t slot = (stack - KERNEL_STACKS_BASE) / STACK_SLOT_SIZE;
    uint64_t flags = spin_lock(&stacks_lock);
    stacks_used[slot / 64] &= ~(1ul << (slot % 64));
    spin_unlock(&stacks_lock, flags);
}

static void reap_dead_threads(void)
{
    uint64_t flags = spin_lock(&sched_lock);
    struct thread *thread = dead.head;
    dead = (struct thread_queue){ 0 };
    spin_unlock(&sched_lock, flags);

    while (thread) {
        struct thread *next = thread->next;
        if (thread->stack) {
            vmm_free(&kernel_space, thread->stack, STACK_SIZE);
            release_stack_slot(thread->stack);
            kfree(thread->fpu);
            kfree(thread);
        }
        __atomic_sub_fetch(&existing_threads, 1, __ATOMIC_RELAXED);
        thread = next;
    }
}

static struct thread *allocate_thread(const char *name, void (*entry)(void *), void *argument)
{
    struct thread *thread = kmalloc(sizeof(*thread));
    if (!thread)
        return NULL;
    uint64_t stack = allocate_stack();
    if (!stack) {
        kfree(thread);
        return NULL;
    }
    if (!vmm_alloc(&kernel_space, stack, STACK_SIZE, PAGE_WRITE | PAGE_NOEXEC)) {
        release_stack_slot(stack);
        kfree(thread);
        return NULL;
    }

    /* What context_switch() expects to find: the callee-saved registers, then the
     * address to return to. thread_start() in turn finds a null return address, which
     * ends backtraces and gives it the stack alignment of a normal call. */
    uint64_t *top = (uint64_t *)(stack + STACK_SIZE);
    *--top = 0;
    *--top = (uint64_t)thread_start;
    for (int i = 0; i < 6; i++)
        *--top = 0;

    *thread = (struct thread){
        .rsp = (uint64_t)top,
        .id = __atomic_add_fetch(&next_id, 1, __ATOMIC_RELAXED),
        .state = THREAD_READY,
        .stack = stack,
        .entry = entry,
        .argument = argument,
        .space = &kernel_space,
    };
    size_t name_length = strlen(name);
    if (name_length >= THREAD_NAME_SIZE)
        name_length = THREAD_NAME_SIZE - 1;
    memcpy(thread->name, name, name_length); /* the rest is zero already */
    __atomic_add_fetch(&existing_threads, 1, __ATOMIC_RELAXED);
    return thread;
}

bool thread_create(const char *name, void (*entry)(void *argument), void *argument)
{
    return thread_create_in_process(name, entry, argument, NULL, &kernel_space);
}

bool thread_create_in_process(const char *name, void (*entry)(void *argument), void *argument,
                              struct process *process, struct address_space *space)
{
    /* Also done when idle, but a busy system may never be. */
    reap_dead_threads();

    struct fpu_state *fpu = NULL;
    if (process) {
        fpu = kmalloc(sizeof(*fpu));
        if (!fpu)
            return false;
        fpu_clear(fpu);
    }
    struct thread *thread = allocate_thread(name, entry, argument);
    if (!thread) {
        kfree(fpu);
        return false;
    }
    thread->fpu = fpu;
    thread->process = process;
    thread->space = space;
    uint64_t flags = spin_lock(&sched_lock);
    make_ready(thread);
    spin_unlock(&sched_lock, flags);
    return true;
}

void thread_leave_process(void)
{
    uint64_t flags = spin_lock(&sched_lock);
    current->process = NULL;
    current->space = &kernel_space;
    paging_activate(kernel_space.root);
    spin_unlock(&sched_lock, flags);
}

_Noreturn void thread_exit(void)
{
    spin_lock(&sched_lock);
    current->state = THREAD_DEAD;
    enqueue(&dead, current);
    switch_to_next();
    panic("sched: dead thread %lu (%s) was resumed", current->id, current->name);
}

struct thread *thread_current(void)
{
    return current;
}

unsigned thread_count(void)
{
    return __atomic_load_n(&existing_threads, __ATOMIC_RELAXED);
}

uint64_t thread_idle_ticks(void)
{
    return __atomic_load_n(&idle_thread->cpu_ticks, __ATOMIC_RELAXED);
}

static void idle(void *argument)
{
    (void)argument;
    for (;;) {
        reap_dead_threads();
        cpu_wait_for_interrupt();
    }
}

void sched_init(void)
{
    idle_thread = allocate_thread("idle", idle, NULL);
    if (!idle_thread)
        panic("sched: out of memory while creating the idle thread");
    current = &boot_thread;
    kprintf("sched: round-robin, %lu ms time slice\n", TIME_SLICE_TICKS * 1000ul / TIMER_HZ);
}
