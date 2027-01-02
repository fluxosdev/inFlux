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

; bool fpu_survives(uint64_t seed, uint64_t iterations)
;
; The same for the registers for floating-point numbers, along with their control registers. The seed
; must be less than 4 to fit into those, as the rounding mode.

global fpu_survives
fpu_survives:
    push rbx
    push rbp
    mov rbp, rsp
    mov rbx, rsi
    sub rsp, 1024 + 32
    and rsp, -16                ; [rsp]: the state as it should be; [rsp + 512]: as it is

    fninit
    mov eax, edi
    shl eax, 10
    or eax, 0x037F
    mov [rsp + 1024], eax
    fldcw [rsp + 1024]
    mov eax, edi
    shl eax, 13
    or eax, 0x1F80
    mov [rsp + 1024], eax
    ldmxcsr [rsp + 1024]
%assign number 0
%rep 8
    lea rax, [rdi + 10 * number]
    mov [rsp + 1024], rax
    fild qword [rsp + 1024]
    %assign number number + 1
%endrep
%assign number 0
%rep 16
    lea rax, [rdi + 1000 * number]
    movq xmm%+number, rax
    punpcklqdq xmm%+number, xmm%+number
    %assign number number + 1
%endrep
    ; FXSAVE can leave reserved bytes between the x87 values untouched.
    ; Start both images with the same padding before comparing them.
    cld
    xor eax, eax
    mov rdi, rsp
    mov ecx, 1024 / 8
    rep stosq
    fxsave64 [rsp]
.loop:
    test rbx, 1023
    jnz .skip
    mov eax, SYS_YIELD
    syscall
    test rax, rax
    jnz .changed
    fxsave64 [rsp + 512]
    mov rsi, rsp
    lea rdi, [rsp + 512]
    mov ecx, 416 / 8            ; the rest is reserved
    repe cmpsq
    jne .changed
.skip:
    dec rbx
    jnz .loop
    mov eax, 1
    jmp .return
.changed:
    xor eax, eax
.return:
    fninit
    mov dword [rsp + 1024], 0x1F80
    ldmxcsr [rsp + 1024]
    mov rsp, rbp
    pop rbp
    pop rbx
    ret

; bool fpu_is_clear(void)
;
; Whether the control registers have their usual contents, and there is nothing in the others. This
; only works at the very start of a program.

global fpu_is_clear
fpu_is_clear:
    push rbp
    mov rbp, rsp
    sub rsp, 512
    and rsp, -16
    cld
    xor eax, eax
    mov rdi, rsp
    mov ecx, 512 / 8
    rep stosq
    fxsave64 [rsp]
    cmp word [rsp], 0x037F
    jne .no
    cmp dword [rsp + 24], 0x1F80
    jne .no
    cld
    xor eax, eax
    lea rdi, [rsp + 32]
    mov ecx, 384 / 8
    repe scasq
    jne .no
    mov eax, 1
    leave
    ret
.no:
    xor eax, eax
    leave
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

global fail_in_x87                      ; divide by zero, with the exception for that enabled
fail_in_x87:
    push 0x037B
    fldcw [rsp]
    fld1
    fldz
    fdivp
    fwait
    pop rax
    ret

global fail_in_sse
fail_in_sse:
    push 0x1D80
    ldmxcsr [rsp]
    pop rax
    mov eax, 1
    cvtsi2ss xmm0, eax
    xorps xmm1, xmm1
    divss xmm0, xmm1
    ; Some emulators only set the status flag. Return MXCSR in that case.
    sub rsp, 8
    stmxcsr [rsp]
    pop rax
    ret

global use_avx                          ; whose registers would not survive a thread switch
use_avx:
    vxorps ymm0, ymm0, ymm0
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
