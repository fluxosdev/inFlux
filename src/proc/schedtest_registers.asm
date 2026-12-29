; Helper for schedtest.c.

bits 64
default rel

section .text

; bool registers_survive(uint64_t seed, const volatile bool *stop)
;
; Keep a different value in every general-purpose register until *stop is set, checking
; them over and over. Returns false if one changed, which would mean that an interrupt
; or a thread switch does not restore it.

%macro FOR_EACH_REGISTER 1
    %1 rax, 1
    %1 rbx, 2
    %1 rcx, 3
    %1 rdx, 4
    %1 rdi, 5
    %1 rbp, 6
    %1 r8,  7
    %1 r9,  8
    %1 r10, 9
    %1 r11, 10
    %1 r12, 11
    %1 r13, 12
    %1 r14, 13
    %1 r15, 14
%endmacro

%macro FILL 2
    mov %1, [rsp]
    add %1, %2
%endmacro

%macro VERIFY 2
    sub %1, %2
    cmp %1, [rsp]
    jne .changed
    add %1, %2
%endmacro

global registers_survive
registers_survive:
    push rbp
    push rbx
    push r12
    push r13
    push r14
    push r15
    push rsi                    ; [rsp + 8]: stop
    push rdi                    ; [rsp]: seed

    FOR_EACH_REGISTER FILL
.loop:
    FOR_EACH_REGISTER VERIFY
    cmp rsi, [rsp + 8]
    jne .changed
    cmp byte [rsi], 0
    je .loop

    mov eax, 1
    jmp .return
.changed:
    xor eax, eax
.return:
    add rsp, 16
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    pop rbp
    ret

section .note.GNU-stack noalloc noexec nowrite progbits
