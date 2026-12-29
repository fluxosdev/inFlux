#pragma once

/* If the command line is `test=fs`, exercise the VFS and tmpfs, panicking on the first
 * failure. The boot menu's "File system self-test" entry uses this. */
void fstest_run(const char *cmdline);
