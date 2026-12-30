/* lyn test: run every function named test_* in a compiled .lync file and
   report pass/fail. A test fails if the call faults (an assert fault counts). */
#include "lyn.h"
#include "host_fns.h"
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    if (argc != 2) { fprintf(stderr, "usage: lyn_test <file.lync>\n"); return 1; }
    lyn_vm *vm = lyn_driver_load("lyn_test", argv[1]);
    if (!vm) return 1;

    int passed = 0, failed = 0;
    uint32_t n = lyn_function_count(vm);
    for (uint32_t i = 0; i < n; i++) {
        const char *name = lyn_function_name(vm, i);
        if (!name || strncmp(name, "test_", 5) != 0) continue;
        if (lyn_call(vm, name, NULL, 0, NULL) == 0) {
            printf("ok    %s\n", name);
            passed++;
        } else {
            const lyn_fault *ft = lyn_last_fault(vm);
            if (ft->line > 0) printf("FAIL  %s: %s (line %d)\n", name, ft->msg, ft->line);
            else printf("FAIL  %s: %s\n", name, ft->msg);
            failed++;
        }
    }

    if (passed + failed == 0) printf("no test_* functions found in %s\n", argv[1]);
    printf("\n%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
