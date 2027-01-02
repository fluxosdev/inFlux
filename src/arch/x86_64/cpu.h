#pragma once

#include <stdint.h>

#define RFLAGS_TF (1ull << 8)
#define RFLAGS_IF (1ull << 9)
#define RFLAGS_DF (1ull << 10)
#define RFLAGS_NT (1ull << 14)
#define RFLAGS_AC (1ull << 18)

#define CR0_MP         (1ull << 1)  /* WAIT obeys CR0_TS, like all other x87 instructions */
#define CR0_EM         (1ull << 2)  /* x87 instructions fault */
#define CR0_TS         (1ull << 3)  /* x87 and SSE instructions fault */
#define CR0_NE         (1ull << 5)  /* x87 errors cause exceptions, not interrupts */
#define CR4_OSFXSR     (1ull << 9)  /* SSE instructions work */
#define CR4_OSXMMEXCPT (1ull << 10) /* and their errors cause exceptions of their own */
#define CR4_OSXSAVE    (1ull << 18) /* AVX instructions can work */
#define CR4_SMEP       (1ull << 20) /* the kernel cannot execute user pages */
#define CR4_SMAP       (1ull << 21) /* the kernel cannot access user pages */

#define MSR_APIC_BASE 0x1Bu
#define APIC_BASE_X2APIC (1ull << 10)
#define APIC_BASE_ENABLE (1ull << 11)

#define MSR_EFER   0xC0000080u
#define MSR_STAR   0xC0000081u /* SYSCALL/SYSRET segment selectors */
#define MSR_LSTAR  0xC0000082u /* SYSCALL entry point */
#define MSR_SFMASK 0xC0000084u /* RFLAGS bits that SYSCALL clears */
#define MSR_GS_BASE        0xC0000101u
#define MSR_KERNEL_GS_BASE 0xC0000102u /* what SWAPGS exchanges the one above with */
#define EFER_SCE (1ull << 0) /* enables SYSCALL */
#define EFER_NXE (1ull << 11)

/* A device can access memory by itself, so what the program does with memory before and after
 * these has to stay before and after them. */

static inline void outb(uint16_t port, uint8_t value)
{
    __asm__ volatile("outb %0, %1" : : "a"(value), "Nd"(port) : "memory");
}

static inline uint8_t inb(uint16_t port)
{
    uint8_t value;
    __asm__ volatile("inb %1, %0" : "=a"(value) : "Nd"(port) : "memory");
    return value;
}

static inline void outw(uint16_t port, uint16_t value)
{
    __asm__ volatile("outw %0, %1" : : "a"(value), "Nd"(port) : "memory");
}

static inline uint16_t inw(uint16_t port)
{
    uint16_t value;
    __asm__ volatile("inw %1, %0" : "=a"(value) : "Nd"(port) : "memory");
    return value;
}

static inline void outl(uint16_t port, uint32_t value)
{
    __asm__ volatile("outl %0, %1" : : "a"(value), "Nd"(port) : "memory");
}

static inline uint32_t inl(uint16_t port)
{
    uint32_t value;
    __asm__ volatile("inl %1, %0" : "=a"(value) : "Nd"(port) : "memory");
    return value;
}

/* Transfer `count` 16-bit words between a port and memory. */
static inline void inw_repeated(uint16_t port, void *buffer, uint64_t count)
{
    __asm__ volatile("rep insw" : "+D"(buffer), "+c"(count) : "d"(port) : "memory");
}

static inline void outw_repeated(uint16_t port, const void *buffer, uint64_t count)
{
    __asm__ volatile("rep outsw" : "+S"(buffer), "+c"(count) : "d"(port) : "memory");
}

/* The same with 32 bits, for reading. */
static inline void inl_repeated(uint16_t port, void *buffer, uint64_t count)
{
    __asm__ volatile("rep insl" : "+D"(buffer), "+c"(count) : "d"(port) : "memory");
}

/* For registers that are accessed like memory. What the program does
 * before and after this stays before and after it. The CPU itself does not reorder these accesses in
 * a way that matters, so this only concerns the compiler. */
static inline void memory_barrier(void)
{
    __asm__ volatile("" : : : "memory");
}

#define CACHE_LINE 64

/* Write what the caches have of some memory back to it, and forget it there. This is for devices
 * that access memory without looking into the caches: before they read, and before we read what they
 * have written. */
static inline void cache_flush(const volatile void *data, uint64_t size)
{
    uint64_t end = (uint64_t)data + size;
    for (uint64_t line = (uint64_t)data & ~(CACHE_LINE - 1ul); line < end; line += CACHE_LINE)
        __asm__ volatile("clflush (%0)" : : "r"(line) : "memory");
    __asm__ volatile("mfence" : : : "memory");
}

static inline void cpu_relax(void)
{
    __asm__ volatile("pause");
}

static inline void interrupts_disable(void)
{
    __asm__ volatile("cli" : : : "memory");
}

static inline void interrupts_enable(void)
{
    __asm__ volatile("sti" : : : "memory");
}

/* Disable interrupts and return the flags needed to undo that. */
static inline uint64_t interrupts_save(void)
{
    uint64_t flags;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(flags) : : "memory");
    return flags;
}

static inline void interrupts_restore(uint64_t flags)
{
    if (flags & RFLAGS_IF)
        interrupts_enable();
}

/* Enable interrupts and sleep until one arrives. STI takes effect only after the next
 * instruction, so an interrupt cannot slip in between and leave us asleep. */
static inline void cpu_wait_for_interrupt(void)
{
    __asm__ volatile("sti; hlt" : : : "memory");
}

_Noreturn static inline void cpu_halt_forever(void)
{
    for (;;)
        __asm__ volatile("cli; hlt" : : : "memory");
}

static inline uint64_t read_cr0(void)
{
    uint64_t value;
    __asm__ volatile("mov %%cr0, %0" : "=r"(value));
    return value;
}

static inline void write_cr0(uint64_t value)
{
    __asm__ volatile("mov %0, %%cr0" : : "r"(value) : "memory");
}

static inline uint64_t read_cr2(void)
{
    uint64_t value;
    __asm__ volatile("mov %%cr2, %0" : "=r"(value));
    return value;
}

static inline uint64_t read_cr3(void)
{
    uint64_t value;
    __asm__ volatile("mov %%cr3, %0" : "=r"(value));
    return value;
}

/* Also flushes the TLB. */
static inline void write_cr3(uint64_t value)
{
    __asm__ volatile("mov %0, %%cr3" : : "r"(value) : "memory");
}

/* Drop the TLB entry for one page. */
static inline void invlpg(uint64_t virt)
{
    __asm__ volatile("invlpg (%0)" : : "r"(virt) : "memory");
}

static inline uint64_t read_cr4(void)
{
    uint64_t value;
    __asm__ volatile("mov %%cr4, %0" : "=r"(value));
    return value;
}

static inline void write_cr4(uint64_t value)
{
    __asm__ volatile("mov %0, %%cr4" : : "r"(value) : "memory");
}

static inline void cpuid(uint32_t leaf, uint32_t subleaf, uint32_t *eax, uint32_t *ebx)
{
    uint32_t ecx = subleaf, edx;
    __asm__ volatile("cpuid" : "=a"(*eax), "=b"(*ebx), "+c"(ecx), "=d"(edx) : "a"(leaf));
}

/* A counter that goes up very fast. */
static inline uint64_t read_tsc(void)
{
    uint32_t low, high;
    __asm__ volatile("rdtsc" : "=a"(low), "=d"(high));
    return (uint64_t)high << 32 | low;
}

static inline uint64_t rdmsr(uint32_t msr)
{
    uint32_t lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}

static inline void wrmsr(uint32_t msr, uint64_t value)
{
    __asm__ volatile("wrmsr" : : "c"(msr), "a"((uint32_t)value), "d"((uint32_t)(value >> 32)));
}
