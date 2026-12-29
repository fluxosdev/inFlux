; Helpers for usertest.c.

bits 64
default rel

%define SYS_YIELD  1            ; abi/syscall.h
%define SYS_GETCWD 15

section .text

; bool registers_survive(uint64_t seed, uint64_t iterations)
;
; Keep a different value in every register that a system call must preserve, and check them
; after each of many calls. The last iterations run without calls, for the timer interrupt.

%macro FOR_EACH_REGISTER 1
    %1 rbx, 1
    %1 rdx, 2
    %1 rdi, 3
    %1 rsi, 4
    %1 rbp, 5
    %1 r8,  6
    %1 r9,  7
    %1 r10, 8
    %1 r12, 9
    %1 r13, 10
    %1 r14, 11
    %1 r15, 12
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
    push rbx
    push rbp
    push r12
    push r13
    push r14
    push r15
    push rsi                    ; [rsp + 8]: iterations left
    push rdi                    ; [rsp]: seed

    FOR_EACH_REGISTER FILL
.loop:
    test qword [rsp + 8], 1023  ; mostly spin, so that the timer gets its share as well
    jnz .skip
    mov eax, SYS_YIELD
    syscall
    test rax, rax
    jnz .changed
.skip:
    FOR_EACH_REGISTER VERIFY
    dec qword [rsp + 8]
    jnz .loop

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
    pop rbp
    pop rbx
    ret

; bool flags_survive(uint64_t iterations)
;
; Run with the direction flag and others set that the kernel must neither trip over nor
; forget. The working directory must be "/".

%define FLAGS 0x240400          ; ID, AC and DF

global flags_survive
flags_survive:
    mov r8, rdi
    sub rsp, 16
    push FLAGS | 0x202
    popfq
.loop:
    test r8, 1023
    jnz .skip
    mov qword [rsp], -1
    mov eax, SYS_GETCWD
    mov rdi, rsp
    mov esi, 16
    syscall
    cmp rax, 1
    jne .changed
    cmp dword [rsp], 0xFFFF0000 | '/'
    jne .changed
.skip:
    pushfq
    pop rax
    and eax, FLAGS
    cmp eax, FLAGS
    jne .changed
    dec r8
    jnz .loop
    mov eax, 1
    jmp .return
.changed:
    xor eax, eax
.return:
    push 0x202
    popfq
    add rsp, 16
    ret

; Each of these is expected to get the process killed.

global use_privileged_instruction
use_privileged_instruction:
    cli
    ret

global use_io_port
use_io_port:
    mov al, 0
    out 0x80, al
    ret

global use_x87
use_x87:
    fld1
    ret

global use_sse
use_sse:
    xorps xmm0, xmm0
    ret

global return_to_non_canonical
return_to_non_canonical:
    mov rax, 0x8000000000000000
    push rax
    ret

global use_bad_stack                    ; with the kernel's help: SYSCALL must cope
use_bad_stack:
    mov rsp, 0xffff800000001000
    mov eax, SYS_YIELD
    syscall
    push rax
    ud2

global use_trap_flag                    ; single-step into a system call
use_trap_flag:
    mov eax, SYS_YIELD
    pushfq
    or qword [rsp], 0x100
    popfq                       ; takes effect after the next instruction
    syscall
    ret

section .note.GNU-stack noalloc noexec nowrite progbits
