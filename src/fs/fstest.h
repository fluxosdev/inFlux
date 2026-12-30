#pragma once

/* If the command line is `test=fs`, exercise the VFS and tmpfs, panicking on the first
 * failure. The boot menu's "File system self-test" entry uses this. */
void fstest_run(const char *cmdline);

/* The tests that any file system has to pass, for the one that is mounted on the empty directory
 * /t. It is empty again at the end. */
void fstest_run_general(void);
