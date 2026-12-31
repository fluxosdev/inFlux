#pragma once

/* If the command line is `test=net`, exercise the network code on the loopback interface, also
 * while packets get lost, damaged, doubled and mixed up, panicking on the first failure. The boot
 * menu's "Network self-test" entry uses this. */
void nettest_run(const char *cmdline);
