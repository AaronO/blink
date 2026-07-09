#ifndef BLINK_PROCFS_H_
#define BLINK_PROCFS_H_

#include "blink/vfs.h"

struct Machine;  // blink/machine.h

extern struct VfsSystem g_procfs;

int ProcfsRegisterExe(struct Machine *m, const char *path);

#endif  // BLINK_PROCFS_H_
