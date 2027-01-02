; Interrupt entry stubs: one per vector, all funnelling into isr_common, which
; builds a struct interrupt_frame (idt.h) and calls interrupt_dispatch().

bits 64
default rel

extern interrupt_dispatch

section .text

%macro ISR_STUB 1
isr_stub_%1:
    ; The CPU pushes an error code for these vectors only. Push a zero for the
    ; others so that every frame has the same layout.
    %if !(%1 == 8 || (%1 >= 10 && %1 <= 14) || %1 == 17 || %1 == 21 || %1 == 29 || %1 == 30)
    push qword 0
    %endif
    push qword %1
    jmp isr_common
%endmacro

%assign vector 0
%rep 256
    ISR_STUB vector
    %assign vector vector + 1
%endrep

; If the program was interrupted, GS still has its value. With the kernel it is the right one
; already, except in the few instructions at the start and end of a system call. Only what cannot
; be disabled can strike there.
%define MSR_GS_BASE 0xC0000101

isr_common:
    test byte [rsp + 24], 3     ; CS, above the vector, error code and RIP
    jz .from_kernel
    swapgs
    jmp .save
.from_kernel:
    cmp qword [rsp], 2          ; NMI
    je .check_gs
    cmp qword [rsp], 8          ; double fault
    je .check_gs
    cmp qword [rsp], 18         ; machine check
    jne .save
.check_gs:
    push rax
    push rcx
    push rdx
    mov ecx, MSR_GS_BASE
    rdmsr
    test edx, edx               ; the kernel is in the upper half, so its addresses are negative
    js .gs_checked
    swapgs                      ; these three end in a panic, so this is never undone
.gs_checked:
    pop rdx
    pop rcx
    pop rax

.save:
    push rax
    push rbx
    push rcx
    push rdx
    push rsi
    push rdi
    push rbp
    push r8
    push r9
    push r10
    push r11
    push r12
    push r13
    push r14
    push r15

    ; The CPU aligned RSP to 16 before pushing, and the frame is 22 quadwords, so
    ; the stack is correctly aligned for the call.

    ; Clear the flags that a program may have set to confuse the kernel: DF reverses string
    ; instructions, and AC disables SMAP. Interrupts are off already.
    push 2                      ; bit 1 is always set
    popfq
    mov rdi, rsp
    call interrupt_dispatch

    pop r15
    pop r14
    pop r13
    pop r12
    pop r11
    pop r10
    pop r9
    pop r8
    pop rbp
    pop rdi
    pop rsi
    pop rdx
    pop rcx
    pop rbx
    pop rax
    add rsp, 16                 ; vector and error code
    test byte [rsp + 8], 3      ; CS; interrupts are off
    jz .return
    swapgs
.return:
    iretq

section .rodata
align 8
global isr_stub_table
isr_stub_table:
%assign vector 0
%rep 256
    dq isr_stub_%+vector
    %assign vector vector + 1
%endrep

section .note.GNU-stack noalloc noexec nowrite progbits
