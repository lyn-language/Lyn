/* lyn: load bytecode into a sandboxed VM and call the script's main(). */
#include "lyn.h"
#include "host_fns.h"
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    int arg = argc > 1 && strcmp(argv[1], "run") == 0 ? 2 : 1;
    if (argc != arg + 1) { fprintf(stderr, "usage: lyn [run] <file.lync>\n"); return 1; }

    lyn_vm *vm = lyn_driver_load("lyn", argv[arg]);
    if (!vm) return 1;
    if (lyn_call(vm, "main", NULL, 0, NULL) != 0) {
        const lyn_fault *ft = lyn_last_fault(vm);
        if (ft->line > 0) fprintf(stderr, "runtime: line %d: %s\n", ft->line, ft->msg);
        else fprintf(stderr, "runtime: %s\n", ft->msg);
        return 1;
    }
    return 0;
}
