bits 64
default rel

section .text

; void context_switch(uint64_t *save_rsp, uint64_t load_rsp)
;
; Leave the current thread's stack for another one. To the caller this is an ordinary
; function call that happens to return much later, so only the registers a function has
; to preserve need saving. Everything else is on the stack already, either saved by the
; compiler or, if the thread was preempted, by isr_common.
global context_switch
context_switch:
    push rbp
    push rbx
    push r12
    push r13
    push r14
    push r15
    mov [rdi], rsp

    mov rsp, rsi
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    pop rbp
    ret

section .note.GNU-stack noalloc noexec nowrite progbits
