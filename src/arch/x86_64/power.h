#pragma once

struct boot_info;

/* Find out from the firmware (ACPI) how to switch the computer off. */
void power_init(const struct boot_info *boot);

/* Switch the computer off. Returns if that is not possible. */
void power_off(void);

_Noreturn void power_restart(void);
