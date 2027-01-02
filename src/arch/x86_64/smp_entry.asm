; Where the other CPUs enter the kernel.
;
; Like the first one, they come from Limine in long mode with interrupts off, on its page tables and
; a stack in bootloader-reclaimable memory. RDI is the address of a struct limine_mp_info there.

bits 64
default rel

CPU_KERNEL_STACK equ 8          ; in struct cpu, smp.h
EXTRA_ARGUMENT   equ 24         ; in struct limine_mp_info

extern kernel_space             ; starts with the address of the page tables
extern smp_arrived
extern smp_enter

section .text

; void smp_entry(struct limine_mp_info *info)
global smp_entry
smp_entry:
    cli
    cld
    mov rdi, [rdi + EXTRA_ARGUMENT]
    mov rax, [kernel_space]
    mov cr3, rax
    xor ebp, ebp                ; terminates the frame-pointer chain
    test rdi, rdi
    jz .unused
    mov rsp, [rdi + CPU_KERNEL_STACK]
    call smp_enter              ; (struct cpu *)

.unused:                        ; there is nothing for this CPU to do
    lock inc dword [smp_arrived]
.hang:
    hlt
    jmp .hang

section .note.GNU-stack noalloc noexec nowrite progbits
