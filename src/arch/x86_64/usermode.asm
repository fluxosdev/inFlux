bits 64
default rel

%define USER_CODE_SELECTOR (0x20 | 3)   ; GDT_USER_CODE, GDT_USER_DATA in gdt.h
%define USER_DATA_SELECTOR (0x18 | 3)
%define RFLAGS_IF_ONLY     0x202        ; bit 1 is always set

extern syscall_dispatch

; In struct cpu (smp.h), where GS leads to after SWAPGS.
%define KERNEL_STACK gs:8       ; top of the running thread's kernel stack
%define USER_RSP     gs:16      ; only used while interrupts are disabled

section .text

; Where SYSCALL lands. The CPU has saved RIP in RCX and RFLAGS in R11 and disabled
; interrupts, but RSP and GS are still the program's.
global syscall_entry
syscall_entry:
    swapgs
    mov [USER_RSP], rsp
    mov rsp, [KERNEL_STACK]

    ; struct syscall_frame, ten quadwords, which keeps the stack aligned to 16.
    push qword [USER_RSP]
    push r11
    push rcx
    push rax
    push r9
    push r8
    push r10
    push rdx
    push rsi
    push rdi

    sti
    mov rdi, rsp
    call syscall_dispatch       ; leaves the result in RAX and preserves RBX, RBP, R12-R15
    cli

    ; Restoring the rest also makes sure that no kernel values leak out.
    pop rdi
    pop rsi
    pop rdx
    pop r10
    pop r8
    pop r9
    add rsp, 8                  ; the system call number
    pop rcx
    pop r11
    pop rsp
    swapgs
    o64 sysret

; void enter_user_mode(uint64_t rip, uint64_t rsp)
global enter_user_mode
enter_user_mode:
    cli
    push USER_DATA_SELECTOR
    push rsi
    push RFLAGS_IF_ONLY
    push USER_CODE_SELECTOR
    push rdi

    xor eax, eax
    xor ebx, ebx
    xor ecx, ecx
    xor edx, edx
    xor esi, esi
    xor edi, edi
    xor ebp, ebp
    xor r8d, r8d
    xor r9d, r9d
    xor r10d, r10d
    xor r11d, r11d
    xor r12d, r12d
    xor r13d, r13d
    xor r14d, r14d
    xor r15d, r15d
    swapgs
    iretq

section .note.GNU-stack noalloc noexec nowrite progbits
