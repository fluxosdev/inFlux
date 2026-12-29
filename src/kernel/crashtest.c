#include "kernel/crashtest.h"

#include <stdint.h>

#include "kernel/panic.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "proc/thread.h"

static void divide_error(void)
{
    __asm__ volatile("xor %%edx, %%edx; mov $1, %%eax; xor %%ecx, %%ecx; div %%ecx"
                     : : : "rax", "rcx", "rdx", "cc");
}

static void invalid_opcode(void)
{
    __asm__ volatile("ud2");
}

static void general_protection(void)
{
    /* Bits 63:47 of an address must all be equal; these are not. */
    __asm__ volatile("mov (%0), %%rax" : : "r"(0x1234000000000000ull) : "rax");
}

static void page_fault(void)
{
    __asm__ volatile("movq $1, (%0)" : : "r"(0xDEADB000ull) : "memory");
}

static void double_fault(void)
{
    /* The push page-faults, and so does the CPU's attempt to push an exception
     * frame onto the same stack. Only the dedicated IST stack lets us report it. */
    __asm__ volatile("mov $0x1000, %%esp; push %%rax" : : : "memory");
}

static void write_read_only(void)
{
    /* This function's own code. */
    *(volatile uint8_t *)(uint64_t)write_read_only = 0;
}

static void execute_data(void)
{
    static uint8_t code[] = { 0xC3 }; /* ret */
    ((void (*)(void))(uint64_t)code)();
}

__attribute__((noinline)) static uint64_t recurse(volatile uint64_t *depth)
{
    volatile uint64_t next = *depth + 1;
    return next ? recurse(&next) + next : 0;
}

static void stack_overflow(void)
{
    volatile uint64_t depth = 0;
    recurse(&depth);
}

static void overflowing_thread(void *argument)
{
    (void)argument;
    stack_overflow();
}

static void thread_stack_overflow(void)
{
    thread_create("overflowing", overflowing_thread, NULL);
    thread_sleep(1000);
}

static void heap_double_free(void)
{
    void *pointer = kmalloc(100);
    kfree(pointer);
    kfree(pointer);
}

static void heap_overflow(void)
{
    uint8_t *pointer = kmalloc(64);
    void *neighbour = kmalloc(64);
    memset(pointer, 0xFF, 64 + 32);
    kfree(pointer);
    kfree(neighbour);
}

static void software_panic(void)
{
    panic("Requested from the command line (answer: %d)", 42);
}

static const struct {
    const char *name;
    void (*trigger)(void);
} tests[] = {
    { "de", divide_error },
    { "ud", invalid_opcode },
    { "gp", general_protection },
    { "pf", page_fault },
    { "df", double_fault },
    { "ro", write_read_only },
    { "nx", execute_data },
    { "stack", stack_overflow },
    { "threadstack", thread_stack_overflow },
    { "doublefree", heap_double_free },
    { "overflow", heap_overflow },
    { "panic", software_panic },
};

void crashtest_run(const char *cmdline)
{
    static const char option[] = "crash=";
    if (strncmp(cmdline, option, sizeof(option) - 1) != 0)
        return;

    const char *name = cmdline + sizeof(option) - 1;
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        if (strcmp(name, tests[i].name) == 0) {
            kprintf("crashtest: triggering '%s'\n", name);
            tests[i].trigger();
            panic("crash test '%s' did not fault", name);
        }
    }
    kprintf("crashtest: unknown test '%s'\n", name);
}
