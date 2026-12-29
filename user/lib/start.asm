bits 64
default rel

extern main
extern exit

section .text

; Where the kernel starts a program: RSP points to the argument count, followed by the
; argument pointers, and is aligned to 16.
global _start
_start:
    xor ebp, ebp
    mov rdi, [rsp]
    lea rsi, [rsp + 8]
    call main
    mov edi, eax
    call exit
    ud2

; int64_t system_call(uint64_t number, uint64_t a, uint64_t b, uint64_t c, uint64_t d)
global system_call
system_call:
    mov rax, rdi
    mov rdi, rsi
    mov rsi, rdx
    mov rdx, rcx
    mov r10, r8
    syscall
    ret

section .note.GNU-stack noalloc noexec nowrite progbits
