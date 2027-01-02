#include "proc/schedtest.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/smp.h"
#include "arch/x86_64/timer.h"
#include "kernel/panic.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/memory.h"
#include "mm/pmm.h"
#include "mm/vmm.h"
#include "proc/spinlock.h"
#include "proc/thread.h"

#define CHECK(condition) \
    do { \
        if (!(condition)) \
            panic("schedtest: failed at %s:%d: %s", __FILE__, __LINE__, #condition); \
    } while (0)

#define WORKERS 4

/* schedtest_registers.asm */
bool registers_survive(uint64_t seed, const volatile bool *stop);

/* Lets the main thread wait until all workers are done. */
static struct spinlock done_lock;
static struct wait_queue done_queue;
static int workers_running;

static void worker_done(void)
{
    uint64_t flags = spin_lock(&done_lock);
    workers_running--;
    spin_unlock(&done_lock, flags);
    wait_queue_wake_all(&done_queue);
}

static void start_workers(void (*entry)(void *), int count)
{
    workers_running = count;
    for (int i = 0; i < count; i++)
        CHECK(thread_create("worker", entry, (void *)(uint64_t)i));
}

static void wait_for_workers(void)
{
    uint64_t flags = spin_lock(&done_lock);
    while (workers_running > 0)
        wait_queue_sleep(&done_queue, &done_lock);
    spin_unlock(&done_lock, flags);
}

/* --- Preemption and fairness: threads that never give up the CPU ------------ */

#define SPIN_TICKS 400

static uint64_t spin_deadline;
static uint64_t spin_ticks[WORKERS];

static void spin_worker(void *argument)
{
    while (timer_ticks() < spin_deadline)
        cpu_relax();
    spin_ticks[(uint64_t)argument] = thread_current()->cpu_ticks;
    worker_done();
}

static void test_preemption(void)
{
    spin_deadline = timer_ticks() + SPIN_TICKS;
    start_workers(spin_worker, WORKERS);
    wait_for_workers();

    uint64_t least = UINT64_MAX, most = 0;
    for (int i = 0; i < WORKERS; i++) {
        if (spin_ticks[i] < least)
            least = spin_ticks[i];
        if (spin_ticks[i] > most)
            most = spin_ticks[i];
    }
    /* Two time slices of leeway for where the deadline happens to fall. */
    CHECK(least > 0 && most - least <= 2 * TIMER_HZ / 100);
    kprintf("schedtest: preemption ok, %d threads got %lu-%lu ticks each\n", WORKERS, least,
            most);
}

/* --- Register preservation --------------------------------------------------- */

static volatile bool registers_stop;
static bool registers_ok[WORKERS];

static void registers_worker(void *argument)
{
    uint64_t index = (uint64_t)argument;
    registers_ok[index] = registers_survive((index + 1) * 0x1111111111111111ul, &registers_stop);
    worker_done();
}

static void test_registers(void)
{
    registers_stop = false;
    start_workers(registers_worker, WORKERS);
    thread_sleep(400);
    registers_stop = true;
    wait_for_workers();
    for (int i = 0; i < WORKERS; i++)
        CHECK(registers_ok[i]);
    kprintf("schedtest: registers ok\n");
}

/* --- Mutual exclusion --------------------------------------------------------- */

/* The tests below run for a fixed time rather than a fixed amount of work: threads only
 * get in each other's way if they run for many time slices, however fast the CPU. */
#define CONTENTION_TICKS 400

static uint64_t contention_deadline;

static struct spinlock counter_lock;
static volatile uint64_t counter;
static uint64_t increments[WORKERS];

static void counter_worker(void *argument)
{
    uint64_t own = 0;
    for (; timer_ticks() < contention_deadline; own++) {
        /* Being preempted between the read and the write would lose updates. */
        uint64_t flags = spin_lock(&counter_lock);
        uint64_t value = counter;
        for (int j = 0; j < 20; j++)
            cpu_relax();
        counter = value + 1;
        spin_unlock(&counter_lock, flags);
    }
    increments[(uint64_t)argument] = own;
    worker_done();
}

static void test_spinlock(void)
{
    counter = 0;
    contention_deadline = timer_ticks() + CONTENTION_TICKS;
    start_workers(counter_worker, WORKERS);
    wait_for_workers();

    uint64_t total = 0;
    for (int i = 0; i < WORKERS; i++)
        total += increments[i];
    CHECK(counter == total);
    kprintf("schedtest: spinlock ok, %lu increments\n", counter);
}

/* --- Several CPUs -------------------------------------------------------------- */

#define MEETING_ROUNDS 200
#define FLUSH_ROUNDS   2000
#define CPU_TIMEOUT    (5 * TIMER_HZ)

static unsigned meeting; /* goes up by one whenever a thread gets to the next meeting */

/* All have to be there before anybody may go on. As interrupts are disabled, none of the threads can
 * make room for another one meanwhile, so each needs a CPU of its own. */
static void meeting_worker(void *argument)
{
    (void)argument;
    unsigned count = smp_cpu_count();
    for (unsigned round = 1; round <= MEETING_ROUNDS; round++) {
        uint64_t flags = interrupts_save();
        __atomic_add_fetch(&meeting, 1, __ATOMIC_ACQ_REL);
        while (__atomic_load_n(&meeting, __ATOMIC_ACQUIRE) < round * count) {
            smp_poll();
            cpu_relax();
        }
        interrupts_restore(flags);
    }
    worker_done();
}

/* What main and the other thread tell each other: which round is to be read, or has been. */
static volatile uint64_t *flush_page;
static uint64_t flush_asked, flush_answered, flush_wrong;

/* Read the page again and again with interrupts disabled, so that this CPU never switches threads
 * and has no other reason to forget where the page was. */
static void flush_worker(void *argument)
{
    (void)argument;
    uint64_t flags = interrupts_save();
    for (uint64_t round = 1; round <= FLUSH_ROUNDS; round++) {
        while (__atomic_load_n(&flush_asked, __ATOMIC_ACQUIRE) < round) {
            smp_poll();
            cpu_relax();
        }
        flush_wrong += *flush_page != round;
        __atomic_store_n(&flush_answered, round, __ATOMIC_RELEASE);
    }
    interrupts_restore(flags);
    worker_done();
}

static void test_flushing(void)
{
    /* The slot of a stack that is not used, as there are not that many threads. */
    uint64_t page = KERNEL_STACKS_BASE + KERNEL_STACKS_SIZE - PAGE_SIZE;
    flush_page = (volatile uint64_t *)page;
    flush_asked = flush_answered = flush_wrong = 0;
    start_workers(flush_worker, 1);
    uint64_t kept = 0;
    for (uint64_t round = 1; round <= FLUSH_ROUNDS; round++) {
        CHECK(vmm_alloc(&kernel_space, page, PAGE_SIZE, PAGE_WRITE | PAGE_NOEXEC));
        if (kept)
            pmm_free(kept);
        *flush_page = round;
        __atomic_store_n(&flush_asked, round, __ATOMIC_RELEASE);
        uint64_t deadline = timer_ticks() + CPU_TIMEOUT;
        while (__atomic_load_n(&flush_answered, __ATOMIC_ACQUIRE) < round)
            CHECK(timer_ticks() < deadline);
        vmm_free(&kernel_space, page, PAGE_SIZE);
        /* Take the frame, which still has the old number in it, so that the next one differs. */
        kept = pmm_alloc();
        CHECK(kept);
    }
    pmm_free(kept);
    wait_for_workers();
    CHECK(flush_wrong == 0);
}

static void test_cpus(void)
{
    unsigned count = smp_cpu_count();
    if (count == 1) {
        kprintf("schedtest: only one CPU\n");
        return;
    }
    meeting = 0;
    start_workers(meeting_worker, (int)count);
    wait_for_workers();
    CHECK(meeting == MEETING_ROUNDS * count);
    test_flushing();
    kprintf("schedtest: %u CPUs ok\n", count);
}

/* --- Concurrent heap use ------------------------------------------------------ */

#define HEAP_SLOTS     16
#define HEAP_MAX_ALLOC 128 /* small, to spend most of the time in the allocator */

static void heap_worker(void *argument)
{
    uint8_t fill = (uint8_t)((uint64_t)argument + 1);
    uint64_t random = fill * 0x9E3779B97F4A7C15ul;
    uint8_t *blocks[HEAP_SLOTS] = { 0 };
    size_t sizes[HEAP_SLOTS] = { 0 };

    while (timer_ticks() < contention_deadline) {
        random ^= random << 13;
        random ^= random >> 7;
        random ^= random << 17;
        size_t slot = random % HEAP_SLOTS;
        for (size_t j = 0; j < sizes[slot]; j++)
            CHECK(blocks[slot][j] == fill);
        kfree(blocks[slot]);
        sizes[slot] = (random >> 32) % HEAP_MAX_ALLOC;
        blocks[slot] = kmalloc(sizes[slot]);
        CHECK(blocks[slot]);
        memset(blocks[slot], fill, sizes[slot]);
    }
    for (int slot = 0; slot < HEAP_SLOTS; slot++)
        kfree(blocks[slot]);
    worker_done();
}

static void test_heap(void)
{
    contention_deadline = timer_ticks() + CONTENTION_TICKS;
    start_workers(heap_worker, WORKERS);
    wait_for_workers();
    heap_check();
    kprintf("schedtest: concurrent heap ok\n");
}

/* --- Sleeping ------------------------------------------------------------------ */

static void test_sleep(void)
{
    for (uint64_t duration = 1; duration <= 64; duration *= 4) {
        uint64_t start = timer_ticks();
        thread_sleep(duration);
        uint64_t elapsed = timer_ticks() - start;
        CHECK(elapsed >= duration * TIMER_HZ / 1000);
        CHECK(elapsed <= duration * TIMER_HZ / 1000 + 20);
    }
    kprintf("schedtest: sleep ok\n");
}

/* --- Thread creation and cleanup ------------------------------------------------ */

#define MANY_THREADS     200
#define CLEANUP_TIMEOUT  (5 * TIMER_HZ)

static struct spinlock gate_lock;
static struct wait_queue gate_queue;
static bool gate_open;

static void gated_worker(void *argument)
{
    (void)argument;
    uint64_t flags = spin_lock(&gate_lock);
    while (!gate_open)
        wait_queue_sleep(&gate_queue, &gate_lock);
    spin_unlock(&gate_lock, flags);
    worker_done();
}

static void set_gate(bool open)
{
    uint64_t flags = spin_lock(&gate_lock);
    gate_open = open;
    spin_unlock(&gate_lock, flags);
    wait_queue_wake_all(&gate_queue);
}

static void wait_for_cleanup(unsigned threads)
{
    uint64_t deadline = timer_ticks() + CLEANUP_TIMEOUT;
    while (thread_count() > threads) {
        CHECK(timer_ticks() < deadline);
        thread_sleep(1);
    }
}

static void test_lifecycle(unsigned threads_before)
{
    size_t frames = 0, bytes = 0;
    wait_for_cleanup(threads_before);
    /* The gate keeps all threads alive at once, so that every round needs the same
     * memory. The first one grows the heap and creates page tables, which are kept. */
    for (int round = 0; round < 4; round++) {
        set_gate(false);
        start_workers(gated_worker, MANY_THREADS);
        CHECK(thread_count() == threads_before + MANY_THREADS);
        set_gate(true);
        wait_for_workers();
        wait_for_cleanup(threads_before);
        if (round == 0) {
            frames = pmm_free_frames();
            bytes = heap_check();
        }
        CHECK(pmm_free_frames() == frames);
        CHECK(heap_check() == bytes);
    }
    kprintf("schedtest: lifecycle ok, 4 x %d threads without a leak\n", MANY_THREADS);
}

void schedtest_run(const char *cmdline)
{
    if (strcmp(cmdline, "test=sched") != 0)
        return;
    unsigned threads_before = thread_count();
    test_preemption();
    test_registers();
    test_spinlock();
    test_cpus();
    test_heap();
    test_sleep();
    test_lifecycle(threads_before);
    kprintf("schedtest: all passed\n");
}
