#include "arch/x86_64/usermode.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/gdt.h"
#include "lib/kprintf.h"

#define CPUID_EXTENDED_FEATURES 7
#define CPUID_EBX_SMEP (1u << 7)
#define CPUID_EBX_SMAP (1u << 20)

/* usermode.asm */
extern uint64_t syscall_stack;
void syscall_entry(void);

void syscall_set_kernel_stack(uint64_t top)
{
    syscall_stack = top;
}

void usermode_init(void)
{
    /* SYSCALL loads CS from bits 32-47 and SS from the entry after it. SYSRET loads SS from
     * the entry after bits 48-63 and CS from the one after that. */
    wrmsr(MSR_STAR, (uint64_t)GDT_KERNEL_CODE << 32 |
                    (uint64_t)(GDT_KERNEL_DATA | SELECTOR_RING3) << 48);
    wrmsr(MSR_LSTAR, (uint64_t)syscall_entry);
    /* Interrupts stay off until the entry code has switched stacks. The other flags are
     * ones a program could set to confuse the kernel. */
    wrmsr(MSR_SFMASK, RFLAGS_IF | RFLAGS_TF | RFLAGS_DF | RFLAGS_NT | RFLAGS_AC);
    wrmsr(MSR_EFER, rdmsr(MSR_EFER) | EFER_SCE);

    /* Thread switches do not save x87 and SSE registers, so make using them fault instead
     * of quietly mixing up the values of different programs. SSE is off by default. */
    write_cr0(read_cr0() | CR0_EM);

    /* The kernel only ever accesses user memory through the direct map (usercopy.h). If the
     * CPU can enforce that, let it, so that a mistake cannot go unnoticed. */
    uint32_t max_leaf, features = 0, unused;
    cpuid(0, 0, &max_leaf, &unused);
    if (max_leaf >= CPUID_EXTENDED_FEATURES)
        cpuid(CPUID_EXTENDED_FEATURES, 0, &unused, &features);
    uint64_t cr4 = read_cr4();
    if (features & CPUID_EBX_SMEP)
        cr4 |= CR4_SMEP;
    if (features & CPUID_EBX_SMAP)
        cr4 |= CR4_SMAP;
    write_cr4(cr4);

    kprintf("usermode: system calls ready, SMEP %s, SMAP %s\n",
            cr4 & CR4_SMEP ? "on" : "unavailable", cr4 & CR4_SMAP ? "on" : "unavailable");
}
