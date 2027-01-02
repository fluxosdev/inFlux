#include "proc/thread.h"

#include <stddef.h>

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/fpu.h"
#include "arch/x86_64/gdt.h"
#include "arch/x86_64/smp.h"
#include "arch/x86_64/timer.h"
#include "arch/x86_64/usermode.h"
#include "kernel/panic.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/memory.h"
#include "mm/vmm.h"

/*
 * Preemptive round-robin scheduling. All CPUs take the next thread from the same queue, so none is
 * idle while a thread is waiting for its turn.
 *
 * Every thread has its own kernel stack. An interrupt saves the general-purpose
 * registers there (isr.asm); if the scheduler then picks another thread,
 * context_switch() moves to that thread's stack, and returning from the interrupt
 * restores the registers saved on it. The kernel itself does not touch the registers for
 * floating-point numbers, so those of programs only have to be exchanged at that point.
 *
 * sched_lock protects all scheduler state and is held across context_switch(): the
 * thread switched to releases it. That way nobody can touch, free, or run on a stack before
 * the CPU has left it.
 *
 * A thread can go on on another CPU after every switch, and, unless interrupts are disabled, at any
 * time. So this_cpu() has to be asked again after a switch.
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
static struct thread_queue ready;
static struct thread_queue dead;     /* waiting for reap_dead_threads() */
static struct thread *sleeping;      /* sorted by wake_tick */
static struct thread *timed;         /* on wait queues with a time limit; in no order */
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

/* Whether a CPU has nothing to do, and has not been told yet that this has changed. */
static bool is_free(const struct cpu *cpu)
{
    return cpu->online && cpu->thread == cpu->idle && !cpu->reschedule;
}

/* Have a CPU without work look at the queue, this one if possible. */
static void find_cpu(void)
{
    struct cpu *own = this_cpu();
    if (is_free(own)) {
        own->reschedule = true; /* we are in an interrupt, and it ends with sched_preempt() */
        return;
    }
    for (unsigned i = 0; i < smp_cpu_count(); i++) {
        struct cpu *cpu = smp_cpu(i);
        if (is_free(cpu)) {
            cpu->reschedule = true;
            smp_send_reschedule(cpu);
            return;
        }
    }
}

static void make_ready(struct thread *thread)
{
    thread->state = THREAD_READY;
    enqueue(&ready, thread);
    find_cpu();
}

/* The same for the running thread, which is about to make room for another one. That does not
 * change how many CPUs are needed. */
static void queue_current(void)
{
    struct thread *thread = thread_current();
    thread->state = THREAD_READY;
    enqueue(&ready, thread);
}

/* --- Switching ------------------------------------------------------------- */

/* Run the next ready thread. The caller holds sched_lock and has already queued the
 * current thread wherever it belongs. Returns when that thread is resumed. */
static void switch_to_next(void)
{
    struct cpu *cpu = this_cpu();
    struct thread *previous = cpu->thread;
    struct thread *next = dequeue(&ready);
    if (!next)
        next = cpu->idle;

    cpu->reschedule = false;
    cpu->slice_ticks = 0;
    next->state = THREAD_RUNNING;
    if (next == previous)
        return;
    cpu->thread = next;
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
    struct thread *current = thread_current();
    current->entry(current->argument);
    thread_exit();
}

void sched_wake_due(void)
{
    spin_acquire(&sched_lock);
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
    spin_release(&sched_lock);
}

/* This needs no lock, as it only changes what belongs to this CPU. */
void sched_tick(void)
{
    struct cpu *cpu = this_cpu();
    /* If this CPU was held up, several ticks can have become one interrupt. */
    uint64_t now = timer_ticks(), elapsed = now - cpu->last_tick;
    cpu->last_tick = now;
    __atomic_store_n(&cpu->thread->cpu_ticks, cpu->thread->cpu_ticks + elapsed, __ATOMIC_RELAXED);
    cpu->slice_ticks += elapsed;
    if (__atomic_load_n(&ready.head, __ATOMIC_RELAXED) &&
        (cpu->thread == cpu->idle || cpu->slice_ticks >= TIME_SLICE_TICKS))
        __atomic_store_n(&cpu->reschedule, true, __ATOMIC_RELAXED);
}

void sched_preempt(void)
{
    const struct cpu *cpu = this_cpu();
    if (!__atomic_load_n(&cpu->reschedule, __ATOMIC_RELAXED))
        return;
    spin_acquire(&sched_lock);
    if (cpu->thread != cpu->idle)
        queue_current();
    switch_to_next();
    spin_release(&sched_lock);
}

void thread_yield(void)
{
    uint64_t flags = spin_lock(&sched_lock);
    queue_current();
    switch_to_next();
    spin_unlock(&sched_lock, flags);
}

void thread_sleep(uint64_t milliseconds)
{
    struct thread *current = thread_current();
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
    struct thread *current = thread_current();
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
    struct thread *current = thread_current();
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
    return !__atomic_load_n(&thread_current()->interrupted, __ATOMIC_RELAXED);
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
    struct thread *current = thread_current();
    uint64_t flags = spin_lock(&sched_lock);
    current->process = NULL;
    current->space = &kernel_space;
    paging_activate(kernel_space.root);
    spin_unlock(&sched_lock, flags);
}

_Noreturn void thread_exit(void)
{
    struct thread *current = thread_current();
    spin_lock(&sched_lock);
    current->state = THREAD_DEAD;
    enqueue(&dead, current);
    switch_to_next();
    panic("sched: dead thread %lu (%s) was resumed", current->id, current->name);
}

struct thread *thread_current(void)
{
    /* With a single instruction, as the thread could be on another CPU after it. */
    struct thread *thread;
    __asm__ volatile("mov %%gs:%c1, %0" : "=r"(thread) : "i"(offsetof(struct cpu, thread)));
    return thread;
}

unsigned thread_count(void)
{
    return __atomic_load_n(&existing_threads, __ATOMIC_RELAXED);
}

uint64_t thread_idle_ticks(void)
{
    uint64_t ticks = 0;
    unsigned count = smp_cpu_count();
    for (unsigned i = 0; i < count; i++)
        ticks += thread_cpu_idle_ticks(i);
    return ticks / count;
}

uint64_t thread_cpu_idle_ticks(unsigned number)
{
    return __atomic_load_n(&smp_cpu(number)->idle->cpu_ticks, __ATOMIC_RELAXED);
}

_Noreturn static void idle(void *argument)
{
    (void)argument;
    for (;;) {
        reap_dead_threads();
        cpu_wait_for_interrupt();
    }
}

bool sched_add_cpu(struct cpu *cpu)
{
    struct thread *thread = allocate_thread("idle", idle, NULL);
    if (!thread)
        return false;
    cpu->idle = cpu->thread = thread;
    cpu->kernel_stack = thread->stack + STACK_SIZE;
    return true;
}

_Noreturn void sched_run_idle(void)
{
    struct cpu *cpu = this_cpu();
    cpu->thread->state = THREAD_RUNNING;
    cpu->thread->cpu_ticks = cpu->last_tick = timer_ticks(); /* it had nothing to do until now */
    interrupts_enable();
    idle(NULL);
}

void sched_init(void)
{
    struct cpu *cpu = this_cpu();
    if (!sched_add_cpu(cpu))
        panic("sched: out of memory while creating the idle thread");
    cpu->thread = &boot_thread;
    kprintf("sched: round-robin, %lu ms time slice\n", TIME_SLICE_TICKS * 1000ul / TIMER_HZ);
}
