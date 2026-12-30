#pragma once

#include <stddef.h>

/* If the command line is `test=memory`, stress the PMM, VMM and heap, panicking on
 * the first inconsistency. The boot menu's "Memory self-test" entry uses this. */
void memtest_run(const char *cmdline);

/*
 * For tests that make sure that no frames get lost: how many are free, or kept by the kernel to be
 * used again. Those are the heap, for which there is heap_check(), and the kernel's page tables.
 * Both grow whenever more is needed at once than ever before, which can depend on timing.
 */
size_t memtest_count_frames(void);
