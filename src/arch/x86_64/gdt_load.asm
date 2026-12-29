bits 64
default rel

section .text

; void gdt_load(const struct gdt_pointer *pointer, uint64_t code_selector,
;               uint64_t data_selector, uint64_t tss_selector)
global gdt_load
gdt_load:
    lgdt [rdi]

    mov ds, dx
    mov es, dx
    mov ss, dx
    xor eax, eax
    mov fs, ax
    mov gs, ax

    ltr cx

    ; CS can only be reloaded by a far transfer: turn our return address into a
    ; far one.
    pop rax
    push rsi
    push rax
    retfq

section .note.GNU-stack noalloc noexec nowrite progbits
