/* lync: command-line driver for the self-hosted compiler.
   Usage: lync <input.lyn> -o <output.lync>

   The compiler module is itself a Lyn program. The driver passes the input
   and output paths to it as arguments (arg_count / arg_read host functions).
   The module to run is out/lync.lync unless LYN_COMPILER names another. */
#include "lyn.h"
#include "host_fns.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEFAULT_COMPILER "out/lync.lync"

int main(int argc, char **argv) {
    const char *input = NULL;
    const char *output = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0) {
            if (i + 1 >= argc) { fprintf(stderr, "lync: -o needs a path\n"); return 1; }
            output = argv[++i];
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "lync: unknown option %s\n", argv[i]);
            return 1;
        } else if (!input) {
            input = argv[i];
        } else {
            fprintf(stderr, "lync: only one input file is allowed\n");
            return 1;
        }
    }
    if (!input) {
        fprintf(stderr, "usage: lync <input.lyn> -o <output.lync>\n");
        return 1;
    }
    if (!output) output = "out.lync";

    remove(output);

    const char *module = getenv("LYN_COMPILER");
    if (!module || !*module) module = DEFAULT_COMPILER;

    char *compiler_args[2];
    compiler_args[0] = (char *)input;
    compiler_args[1] = (char *)output;
    lyn_driver_set_args(2, compiler_args);

    lyn_vm *vm = lyn_driver_load("lync", module);
    if (!vm) return 1;

    int rc = lyn_call(vm, "main", NULL, 0, NULL);
    if (rc != 0) {
        const lyn_fault *ft = lyn_last_fault(vm);
        if (ft->line > 0) fprintf(stderr, "lync: runtime: line %d: %s\n", ft->line, ft->msg);
        else fprintf(stderr, "lync: runtime: %s\n", ft->msg);
        return 1;
    }

    /* the compiler writes the module only when the source is accepted */
    FILE *f = fopen(output, "rb");
    if (!f) return 1;
    fclose(f);
    return 0;
}
