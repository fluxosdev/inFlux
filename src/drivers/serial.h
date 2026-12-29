#pragma once

#include <stdbool.h>

/* Set up COM1 at 115200 8N1. Returns false if no working UART answered, in which
 * case serial_putc() discards its output. */
bool serial_init(void);

void serial_putc(char c);
