#pragma once

/* If the command line is `test=disk`, exercise the first FAT32 disk and the first CD that are
 * found, and mounting and formatting, panicking on the first failure. On the disk, everything
 * happens in a directory of its own, which is removed again, and only disks in memory get
 * formatted. The boot menu's "Disk self-test" entry uses this. */
void disktest_run(const char *cmdline);
