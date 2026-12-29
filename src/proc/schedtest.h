#pragma once

/* If the command line is `test=sched`, exercise threads, locks and the scheduler,
 * panicking on the first failure. The boot menu's "Scheduler self-test" uses this. */
void schedtest_run(const char *cmdline);
