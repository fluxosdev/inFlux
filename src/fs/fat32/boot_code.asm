; What the BIOS runs if somebody starts a computer from a disk that inFlux has formatted. It is
; copied into the first sector of the disk, which the BIOS loads to a fixed address, and the CPU
; is in 16-bit mode there.

LOAD_ADDRESS equ 0x7C00
CODE_OFFSET  equ 90     ; in the sector, after the description of the file system

BIOS_SCREEN     equ 0x10
BIOS_PRINT_CHAR equ 0x0E
BIOS_KEYBOARD   equ 0x16
BIOS_WAIT_KEY   equ 0x00
BIOS_RESTART    equ 0x19

global fat_boot_code
global fat_boot_code_end

section .rodata
bits 16

fat_boot_code:
    cli
    xor ax, ax
    mov ds, ax
    mov ss, ax
    mov sp, LOAD_ADDRESS
    sti
    cld
    mov si, LOAD_ADDRESS + CODE_OFFSET + (message - fat_boot_code)
.next:
    lodsb
    test al, al
    jz .wait
    mov ah, BIOS_PRINT_CHAR
    mov bx, 7
    int BIOS_SCREEN
    jmp .next
.wait:
    mov ah, BIOS_WAIT_KEY
    int BIOS_KEYBOARD
    int BIOS_RESTART
.stop:
    hlt
    jmp .stop

message:
    db "There is no operating system on this disk.", 13, 10
    db "Remove it, and press any key to try again.", 13, 10, 0
fat_boot_code_end:

%if fat_boot_code_end - fat_boot_code > 420
%error "the boot code does not fit into the sector"
%endif
