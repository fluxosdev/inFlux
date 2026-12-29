; Kernel entry point.
;
; Limine enters here in long mode with paging on, interrupts off, .bss zeroed and
; a stack in bootloader-reclaimable memory. We move to a stack of our own right
; away so that memory can be reclaimed later.

bits 64
default rel

BOOT_STACK_SIZE equ 32768

extern kmain

section .bss
align 4096
global boot_stack_guard
boot_stack_guard:               ; left unmapped by vmm_init() to catch overflows
    resb 4096
boot_stack_bottom:
    resb BOOT_STACK_SIZE
boot_stack_top:

section .text
global _start
_start:
    cli
    cld
    lea rsp, [boot_stack_top]
    xor ebp, ebp                ; terminates the frame-pointer chain
    call kmain
.hang:
    hlt
    jmp .hang

section .note.GNU-stack noalloc noexec nowrite progbits
