#pragma once

/* If the command line is `crash=<kind>`, fault on purpose. The boot menu's "Crash
 * tests" entries use this to exercise the panic path. Returns otherwise. */
void crashtest_run(const char *cmdline);
