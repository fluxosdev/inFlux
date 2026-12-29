#pragma once

/* If the command line is `test=memory`, stress the PMM, VMM and heap, panicking on
 * the first inconsistency. The boot menu's "Memory self-test" entry uses this. */
void memtest_run(const char *cmdline);
