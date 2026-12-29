#pragma once

/* If the command line is `test=user`, run /bin/usertest and check that nothing it did costs
 * any memory for good. The boot menu's "User space self-test" entry uses this. */
void usertest_run(const char *cmdline);
