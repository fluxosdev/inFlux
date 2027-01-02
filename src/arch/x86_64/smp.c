#include "arch/x86_64/smp.h"

#include <stddef.h>

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/idt.h"
#include "arch/x86_64/lapic.h"
#include "arch/x86_64/timer.h"
#include "arch/x86_64/usermode.h"
#include "kernel/boot.h"
#include "kernel/panic.h"
#include "lib/kprintf.h"
#include "mm/heap.h"
#include "proc/thread.h"

/* usermode.asm, isr.asm and smp_entry.asm */
_Static_assert(offsetof(struct cpu, kernel_stack) == 8 && offsetof(struct cpu, user_rsp) == 16,
               "the assembly code has these numbers too");
_Static_assert(offsetof(struct limine_mp_info, extra_argument) == 24, "and this one");

/* smp_entry.asm */
void smp_entry(struct limine_mp_info *info);
_Noreturn void smp_enter(struct cpu *cpu); /* called from there */

#define START_CYCLES 30000000000 /* of the time stamp counter: about 10 seconds */
#define START_TICKS  (10 * TIMER_HZ)
#define STOP_SPINS   1000000

static struct cpu cpus[MAX_CPUS];
static unsigned cpu_count = 1;
static uint8_t first_exception_stacks[IST_COUNT * IST_STACK_SIZE] __attribute__((aligned(16)));

unsigned smp_arrived;       /* how many have left the bootloader's memory; also in smp_entry.asm */
static bool may_start;
static unsigned online_count = 1;

unsigned smp_cpu_count(void)
{
    return cpu_count;
}

struct cpu *smp_cpu(unsigned number)
{
    return &cpus[number];
}

static bool is_online(const struct cpu *cpu)
{
    return __atomic_load_n(&cpu->online, __ATOMIC_ACQUIRE);
}

/* --- Starting -------------------------------------------------------------- */

void smp_init(void)
{
    cpus[0].exception_stacks = first_exception_stacks;
    cpus[0].online = true;
    gdt_init(&cpus[0]);
}

/* Returns NULL if there are too many, or memory is exhausted. */
static struct cpu *add_cpu(uint32_t apic_id)
{
    if (cpu_count == MAX_CPUS)
        return NULL;
    struct cpu *cpu = &cpus[cpu_count];
    cpu->number = cpu_count;
    cpu->apic_id = apic_id;
    cpu->exception_stacks = kmalloc(IST_COUNT * IST_STACK_SIZE);
    if (!cpu->exception_stacks || !sched_add_cpu(cpu)) {
        kfree(cpu->exception_stacks);
        return NULL;
    }
    cpu_count++;
    return cpu;
}

void smp_prepare(const struct boot_info *boot)
{
    const struct limine_mp_response *response = boot->processors;
    if (!response)
        return;
    cpus[0].apic_id = response->bsp_lapic_id;
    unsigned others = 0;
    for (uint64_t i = 0; i < response->cpu_count; i++) {
        struct limine_mp_info *info = response->cpus[i];
        if (info->lapic_id == response->bsp_lapic_id)
            continue;
        /* Those that cannot be used have to get out of there as well. They are halted then. */
        info->extra_argument = (uint64_t)add_cpu(info->lapic_id);
        __atomic_store_n(&info->goto_address, smp_entry, __ATOMIC_RELEASE);
        others++;
    }
    uint64_t start = read_tsc();
    while (__atomic_load_n(&smp_arrived, __ATOMIC_ACQUIRE) < others) {
        if (read_tsc() - start > START_CYCLES)
            panic("smp: only %u of %u other CPUs have started", smp_arrived, others);
        cpu_relax();
    }
    if (cpu_count <= others)
        kprintf("smp: ignoring %u CPUs, as there are too many\n", others + 1 - cpu_count);
}

/* The first C code on another CPU, on the stack of its idle thread. */
_Noreturn void smp_enter(struct cpu *cpu)
{
    gdt_init(cpu);
    idt_load();
    __atomic_add_fetch(&smp_arrived, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&may_start, __ATOMIC_ACQUIRE))
        cpu_relax();

    usermode_init();
    lapic_init(false);
    /* From here on others tell us when something is unmapped. Before, nobody has. */
    __atomic_store_n(&cpu->online, true, __ATOMIC_SEQ_CST);
    write_cr3(read_cr3());
    __atomic_add_fetch(&online_count, 1, __ATOMIC_RELEASE);
    sched_run_idle();
}

/* --- Interrupts from other CPUs -------------------------------------------- */

static void on_tick(struct interrupt_frame *frame)
{
    (void)frame;
    lapic_end_of_interrupt(); /* first, as it can take long until this thread is back */
    sched_tick();
    sched_preempt();
}

static void on_reschedule(struct interrupt_frame *frame)
{
    (void)frame;
    lapic_end_of_interrupt();
    sched_preempt();
}

static void on_flush(struct interrupt_frame *frame)
{
    (void)frame;
    smp_poll();
    lapic_end_of_interrupt();
}

void smp_start(void)
{
    if (cpu_count == 1)
        return;
    interrupt_register(VECTOR_TICK, on_tick);
    interrupt_register(VECTOR_RESCHEDULE, on_reschedule);
    interrupt_register(VECTOR_FLUSH, on_flush);
    __atomic_store_n(&may_start, true, __ATOMIC_RELEASE);

    uint64_t deadline = timer_ticks() + START_TICKS;
    while (__atomic_load_n(&online_count, __ATOMIC_ACQUIRE) < cpu_count) {
        if (timer_ticks() >= deadline)
            panic("smp: only %u of %u CPUs are running", online_count, cpu_count);
        cpu_relax();
    }
    kprintf("smp: %u CPUs are running\n", cpu_count);
}

void smp_send_tick(void)
{
    if (__atomic_load_n(&online_count, __ATOMIC_RELAXED) > 1)
        lapic_send_to_others(VECTOR_TICK);
}

void smp_send_reschedule(const struct cpu *cpu)
{
    lapic_send(cpu->apic_id, VECTOR_RESCHEDULE);
}

/* --- Page tables ----------------------------------------------------------- */

void smp_poll(void)
{
    struct cpu *cpu = this_cpu();
    uint64_t wanted = __atomic_load_n(&cpu->flushes_wanted, __ATOMIC_ACQUIRE);
    if (wanted == cpu->flushes_done)
        return;
    write_cr3(read_cr3());
    /* Not what is wanted by now, as that could be about something that has changed since. */
    __atomic_store_n(&cpu->flushes_done, wanted, __ATOMIC_RELEASE);
}

void smp_flush_tlbs(void)
{
    /* The change of the page tables has to be visible before we look who is online: whoever gets
     * there later starts with an empty TLB. */
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (__atomic_load_n(&online_count, __ATOMIC_ACQUIRE) == 1 &&
        !__atomic_load_n(&may_start, __ATOMIC_ACQUIRE))
        return;

    uint64_t wanted[MAX_CPUS] = { 0 }; /* 0 for those that need not do anything */
    uint64_t flags = interrupts_save();
    /* The thread can have come to this CPU after it has unmapped something on another one. */
    write_cr3(read_cr3());
    const struct cpu *own = this_cpu();
    for (unsigned i = 0; i < cpu_count; i++) {
        if (&cpus[i] != own && is_online(&cpus[i]))
            wanted[i] = __atomic_add_fetch(&cpus[i].flushes_wanted, 1, __ATOMIC_SEQ_CST);
    }
    lapic_send_to_others(VECTOR_FLUSH);
    for (unsigned i = 0; i < cpu_count; i++) {
        while (__atomic_load_n(&cpus[i].flushes_done, __ATOMIC_ACQUIRE) < wanted[i]) {
            smp_poll();
            cpu_relax();
        }
    }
    interrupts_restore(flags);
}

/* --- Panic ----------------------------------------------------------------- */

void smp_stop_others(void)
{
    const struct cpu *own = this_cpu();
    for (unsigned i = 0; i < cpu_count; i++) {
        struct cpu *cpu = &cpus[i];
        if (cpu == own || !is_online(cpu))
            continue;
        /* Nothing else gets through if it has disabled interrupts. Nobody handles this one, so it
         * panics as well, and then notices that we were first. */
        lapic_send_nmi(cpu->apic_id);
        for (int spins = 0; spins < STOP_SPINS; spins++) {
            if (__atomic_load_n(&cpu->stopped, __ATOMIC_ACQUIRE))
                break;
            cpu_relax();
        }
    }
}

_Noreturn void smp_stop(void)
{
    __atomic_store_n(&this_cpu()->stopped, true, __ATOMIC_RELEASE);
    cpu_halt_forever();
}
