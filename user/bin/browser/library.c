#include "scripts.h"

/* The script is in a file of its own. It is run at the start, as a function whose parameter
 * `native` is the object that globals_open() returns. */
__asm__(".section .rodata\n"
        ".global script_library\n"
        "script_library:\n"
        ".incbin \"user/bin/browser/library.js\"\n"
        ".byte 0\n"
        ".previous\n");
