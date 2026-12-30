#pragma once

#include "fs/mount.h"

/* ISO 9660, the file system of CDs, with long names in the form of Rock Ridge or Joliet. It can
 * only be read. */
extern const struct file_system iso9660_file_system;
