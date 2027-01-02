#pragma once

#include <stdint.h>

/* Registers of a program making a system call, in the order usermode.asm pushes them. */
struct syscall_frame {
    uint64_t arguments[6]; /* RDI, RSI, RDX, R10, R8, R9 */
    uint64_t number;       /* RAX */
    uint64_t rip, rflags, rsp;
};

/* Set up the running CPU for user mode and system calls. */
void usermode_init(void);

/* Set the stack that system calls run on, on this CPU. Interrupts must be disabled. */
void syscall_set_kernel_stack(uint64_t top);

/* Start running in ring 3, with all general-purpose registers cleared. */
_Noreturn void enter_user_mode(uint64_t rip, uint64_t rsp);
