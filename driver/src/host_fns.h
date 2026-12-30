#ifndef LYN_HOST_FNS_H
#define LYN_HOST_FNS_H

#include "lyn.h"
#include <stddef.h>

/* Create a sandboxed VM with the drivers' output and host functions and load
   the .lync file at `path` into it. On failure prints why, prefixed with
   `tool`, and returns NULL. The VM lives until the process exits. */
lyn_vm *lyn_driver_load(const char *tool, const char *path);

/* Command-line arguments visible to the loaded program through the host
   functions arg_count() and arg_read(index, buffer). The strings must stay
   valid while the VM runs. */
void lyn_driver_set_args(int argc, char **argv);

#endif
