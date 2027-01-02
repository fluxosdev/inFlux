#include "arch/x86_64/lapic.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/idt.h"
#include "kernel/panic.h"
#include "mm/memory.h"
#include "mm/vmm.h"

/* The registers are in memory, or if the firmware has chosen the newer mode (x2APIC), they are
 * model-specific registers, whose numbers are the offsets divided by 16. */
#define REGISTER_TASK_PRIORITY    0x080
#define REGISTER_END_OF_INTERRUPT 0x0B0
#define REGISTER_SPURIOUS         0x0F0
#define REGISTER_COMMAND          0x300 /* sends interrupts */
#define REGISTER_COMMAND_TARGET   0x310 /* part of the one before in the newer mode */
#define REGISTER_INPUT0           0x350
#define REGISTER_INPUT1           0x360

#define MSR_X2APIC_BASE   0x800u
#define APIC_BASE_ADDRESS 0x000FFFFFFFFFF000ull

#define SPURIOUS_ENABLE (1u << 8)

/* For the command and the inputs. */
#define MODE_NMI      (4u << 8)
#define MODE_EXTERNAL (7u << 8) /* ask the PIC for the vector */
#define MODE_MASK     (7u << 8)
#define INPUT_MASKED  (1u << 16)

#define COMMAND_PENDING (1u << 12)
#define COMMAND_ASSERT  (1u << 14)
#define COMMAND_OTHERS  (3u << 18)

static volatile uint8_t *registers; /* NULL in the newer mode; the same address on every CPU */

static uint32_t read_register(unsigned offset)
{
    if (!registers)
        return (uint32_t)rdmsr(MSR_X2APIC_BASE + offset / 16);
    return *(volatile uint32_t *)(registers + offset);
}

static void write_register(unsigned offset, uint32_t value)
{
    if (!registers)
        wrmsr(MSR_X2APIC_BASE + offset / 16, value);
    else
        *(volatile uint32_t *)(registers + offset) = value;
}

static void on_spurious(struct interrupt_frame *frame)
{
    (void)frame; /* an interrupt was withdrawn; this does not count as one */
}

static void find_registers(void)
{
    uint64_t base = rdmsr(MSR_APIC_BASE);
    if (base & APIC_BASE_X2APIC)
        return;
    registers = vmm_map_device(base & APIC_BASE_ADDRESS, PAGE_SIZE);
    if (!registers)
        panic("lapic: out of memory");
}

void lapic_init(bool is_first)
{
    if (is_first) {
        find_registers();
        interrupt_register(VECTOR_SPURIOUS, on_spurious);
    }
    write_register(REGISTER_TASK_PRIORITY, 0);
    write_register(REGISTER_SPURIOUS, SPURIOUS_ENABLE | VECTOR_SPURIOUS);

    /* The bootloader has masked the inputs on all CPUs. The PICs are connected to the first input,
     * and the second one is for severe errors of the hardware. */
    if (is_first) {
        write_register(REGISTER_INPUT0, MODE_EXTERNAL);
        uint32_t input = read_register(REGISTER_INPUT1);
        if ((input & MODE_MASK) == MODE_NMI)
            write_register(REGISTER_INPUT1, input & ~INPUT_MASKED);
    }
}

void lapic_end_of_interrupt(void)
{
    write_register(REGISTER_END_OF_INTERRUPT, 0);
}

static void send(uint32_t apic_id, uint32_t command)
{
    if (!registers) {
        /* Unlike an access to memory, this could overtake what was written before. */
        __asm__ volatile("mfence; lfence" : : : "memory");
        wrmsr(MSR_X2APIC_BASE + REGISTER_COMMAND / 16, (uint64_t)apic_id << 32 | command);
        return;
    }
    while (read_register(REGISTER_COMMAND) & COMMAND_PENDING)
        cpu_relax();
    write_register(REGISTER_COMMAND_TARGET, apic_id << 24);
    write_register(REGISTER_COMMAND, command);
}

void lapic_send(uint32_t apic_id, uint8_t vector)
{
    send(apic_id, COMMAND_ASSERT | vector);
}

void lapic_send_to_others(uint8_t vector)
{
    send(0, COMMAND_OTHERS | COMMAND_ASSERT | vector);
}

void lapic_send_nmi(uint32_t apic_id)
{
    send(apic_id, COMMAND_ASSERT | MODE_NMI);
}
