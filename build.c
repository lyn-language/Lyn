/*
 * Lyn build system (self-hosted, no Zig required)
 *
 * Requirements: a C99 compiler (cc, gcc, clang or zig cc) for the VM and
 * the drivers. The compiler itself is written in Lyn. The build uses the
 * prebuilt stage-0 compiler module (seed/lync_seed.lync) to compile
 * compiler/main.lyn into out/lync.lync, then checks that the new compiler
 * compiles itself to an identical module.
 *
 *   cc build.c -o build        (Windows: zig cc -O2 -std=c99 build.c -o build.exe)
 *   ./build                    (Windows: .\build.exe)
 *
 * Options:
 *   --cc, --gcc, --clang, --zig-cc   force the C compiler
 *   --tests                          also run the VM tests, the language
 *                                    tests and the reject tests
 *   --examples                       also compile and run the examples
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define EXE ".exe"
#define SEP "\\"
#define RUN_PREFIX ".\\"
#else
#define EXE ""
#define SEP "/"
#define RUN_PREFIX "./"
#endif

#define CMD_SIZE 2048

static const char *cc = NULL;
static int run_tests = 0;
static int run_examples_flag = 0;

static int run(const char *cmd)
{
    printf("\n> %s\n", cmd);
    fflush(stdout);
    return system(cmd);
}

static int build_command(const char *cmd)
{
    if (run(cmd) != 0) {
        fprintf(stderr, "\nBuild command failed.\n");
        return -1;
    }
    return 0;
}

static int make_output_dir(void)
{
#ifdef _WIN32
    return run("if not exist out mkdir out") == 0 ? 0 : -1;
#else
    return run("mkdir -p out") == 0 ? 0 : -1;
#endif
}

static int write_text_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "\nCannot write %s\n", path);
        return -1;
    }
    size_t n = strlen(text);
    int ok = fwrite(text, 1, n, f) == n;
    if (fclose(f) != 0) ok = 0;
    if (!ok) {
        fprintf(stderr, "\nCannot write %s\n", path);
        return -1;
    }
    return 0;
}

static int same_file(const char *a, const char *b)
{
    FILE *fa = fopen(a, "rb");
    FILE *fb = fopen(b, "rb");
    if (!fa || !fb) {
        if (fa) fclose(fa);
        if (fb) fclose(fb);
        return 0;
    }
    int same = 1;
    for (;;) {
        int ca = fgetc(fa);
        int cb = fgetc(fb);
        if (ca != cb) { same = 0; break; }
        if (ca == EOF) break;
    }
    fclose(fa);
    fclose(fb);
    return same;
}

/* ---------------------------------------------------------
 * C compiler selection
 * --------------------------------------------------------- */

/* A compiler that answers --version may still be unable to link a program:
   clang on Windows defaults to the MSVC target and fails on <stdio.h> when
   no Visual Studio installation is present. Probe a small program first. */

#ifdef _WIN32
#define PROBE_REDIRECT ">NUL 2>&1"
#else
#define PROBE_REDIRECT ">/dev/null 2>&1"
#endif

static int compiles_program(const char *compiler)
{
    char cmd[CMD_SIZE];
    write_text_file("build_probe.c", "#include <stdio.h>\nint main(void){return 0;}\n");
    snprintf(cmd, sizeof(cmd),
        "%s -std=c99 build_probe.c -o build_probe%s " PROBE_REDIRECT, compiler, EXE);
    int ok = system(cmd) == 0;
    remove("build_probe.c");
    remove("build_probe" EXE);
    return ok;
}

/* A compiler that answers --version may still be unable to link a program.
   clang on Windows defaults to the MSVC target and fails on <stdio.h> when
   no Visual Studio installation is present; zig cc does the same when it
   targets the MSVC ABI. Probe a small program first, then try the mingw
   target variants, which use the headers bundled with the toolchain. */

static const char *const compiler_names[] = {
    "cc",
    "gcc",
    "clang",
    "zig cc",
#ifdef _WIN32
    "clang --target=x86_64-w64-windows-gnu",
    "zig cc -target x86_64-windows-gnu",
#endif
    NULL
};

static const char *const compiler_checks[] = {
    "cc --version",
    "gcc --version",
    "clang --version",
    "zig version",
#ifdef _WIN32
    "clang --version",
    "zig version",
#endif
    NULL
};

static const char *const compiler_families[] = {
    "cc", "gcc", "clang", "zig cc",
#ifdef _WIN32
    "clang", "zig cc",
#endif
    NULL
};

/* Accepts the first candidate that answers and can compile a C program.
   With preference set only that family is tried. */
static int select_compiler(const char *preference)
{
    for (int i = 0; compiler_names[i]; i++) {
        if (preference && strcmp(preference, compiler_families[i]) != 0)
            continue;
        if (run(compiler_checks[i]) != 0)
            continue;
        if (!compiles_program(compiler_names[i])) {
            printf("\n%s is installed but cannot compile a C program "
                "(missing system headers or linker).\n", compiler_names[i]);
            continue;
        }
        cc = compiler_names[i];
        printf("\nUsing %s.\n", cc);
        return 0;
    }

    if (preference) {
        fprintf(stderr, "\nRequested compiler '%s' is not installed or cannot compile a C program.\n",
            preference);
        return -1;
    }
    fprintf(stderr,
        "\nNo working C compiler found.\n"
        "Install one and add it to PATH: zig (recommended on Windows),\n"
        "gcc or clang with the Windows SDK / MinGW headers.\n");
    return -1;
}

/* ---------------------------------------------------------
 * C targets: drivers and VM
 * --------------------------------------------------------- */

static int build_driver(const char *name, const char *source)
{
    char cmd[CMD_SIZE];

    snprintf(cmd, sizeof(cmd),
        "%s -O2 -std=c99 -Wall -Wextra "
        "-Ivm/include -Idriver/src "
        "-o out" SEP "%s%s "
        "vm/src/lyn.c %s driver/src/host_fns.c",
        cc, name, EXE, source);

    return build_command(cmd);
}

static int build_freestanding_vm(void)
{
    char cmd[CMD_SIZE];

    snprintf(cmd, sizeof(cmd),
        "%s -O2 -std=c99 -Wall -Wextra -Wpedantic "
        "-ffreestanding -fno-builtin "
        "-Ivm/include "
        "-c vm/src/lyn.c "
        "-o out" SEP "lyn_vm_freestanding.o",
        cc);

    return build_command(cmd);
}

static int build_vm_tests(void)
{
    char cmd[CMD_SIZE];

    snprintf(cmd, sizeof(cmd),
        "%s -O2 -std=c99 -Wall -Wextra -Wpedantic "
        "-Ivm/include "
        "-o out" SEP "lyn_vm_test%s "
        "vm/src/lyn.c vm/tests/test_vm.c",
        cc, EXE);

    if (build_command(cmd) != 0)
        return -1;

    snprintf(cmd, sizeof(cmd),
        RUN_PREFIX "out" SEP "lyn_vm_test%s", EXE);

    return build_command(cmd);
}

/* ---------------------------------------------------------
 * Lyn compiler: compile compiler/main.lyn with the seed module,
 * then compile it again with the new compiler and compare.
 * --------------------------------------------------------- */

static int build_compiler(void)
{
    char cmd[CMD_SIZE];
    char rest[CMD_SIZE];

    /* first pass: the seed module compiles compiler/main.lyn, because the
       self-built out/lync does not exist yet. LYN_COMPILER selects the seed. */
    snprintf(rest, sizeof(rest),
        RUN_PREFIX "out" SEP "lync%s compiler/main.lyn -o out" SEP "lync.lync",
        EXE);
#ifdef _WIN32
    snprintf(cmd, sizeof(cmd), "set \"LYN_COMPILER=seed" SEP "lync_seed.lync\" && %s", rest);
#else
    snprintf(cmd, sizeof(cmd), "LYN_COMPILER=seed" SEP "lync_seed.lync %s", rest);
#endif
    if (build_command(cmd) != 0)
        return -1;

    /* second pass: the new compiler compiles the same source; the two
       modules must be identical */
    snprintf(cmd, sizeof(cmd),
        RUN_PREFIX "out" SEP "lync%s compiler/main.lyn -o out" SEP "lync2.lync",
        EXE);

    if (build_command(cmd) != 0)
        return -1;

    if (!same_file("out/lync.lync", "out/lync2.lync")) {
        fprintf(stderr,
            "\nSelf-compiled compiler differs from the seed-built module: "
            "out" SEP "lync.lync vs out" SEP "lync2.lync\n");
        return -1;
    }

    printf("\nSelf-compile ok: out" SEP "lync.lync and out" SEP "lync2.lync are identical.\n");
    return 0;
}

/* ---------------------------------------------------------
 * Language tests, examples and compile errors
 * --------------------------------------------------------- */

static int run_language_tests(void)
{
    char cmd[CMD_SIZE];

    snprintf(cmd, sizeof(cmd),
        RUN_PREFIX "out" SEP "lync%s "
        "examples/tests.lyn -o out" SEP "tests.lync",
        EXE);

    if (build_command(cmd) != 0)
        return -1;

    snprintf(cmd, sizeof(cmd),
        RUN_PREFIX "out" SEP "lyn_test%s out" SEP "tests.lync",
        EXE);

    return build_command(cmd);
}

static int run_examples(void)
{
    static const char *examples[] = {
        "hello",
        "02_structs",
        "03_arrays",
        "04_control_flow",
        "05_enums",
        "06_fixed_point",
        "07_formatting",
        "08_globals",
        "09_try",
        "10_imports"
    };

    char cmd[CMD_SIZE];

    for (size_t i = 0; i < sizeof(examples) / sizeof(examples[0]); ++i) {
        snprintf(cmd, sizeof(cmd),
            RUN_PREFIX "out" SEP "lync%s examples/%s.lyn -o out" SEP "%s.lync",
            EXE, examples[i], examples[i]);

        if (build_command(cmd) != 0)
            return -1;

        snprintf(cmd, sizeof(cmd),
            RUN_PREFIX "out" SEP "lyn%s out" SEP "%s.lync",
            EXE, examples[i]);

        if (build_command(cmd) != 0)
            return -1;
    }

    return 0;
}

/* each of these programs must be refused by the compiler */
static int run_reject_tests(void)
{
    static const char *cases[] = {
        "assign_let",
        "bad_character",
        "enum_mismatch",
        "number_too_large",
        "type_mismatch",
        "unterminated_comment",
        "used_before_declaration"
    };

    char cmd[CMD_SIZE];

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        snprintf(cmd, sizeof(cmd),
            RUN_PREFIX "out" SEP "lync%s tests/reject/%s.lyn -o out" SEP "reject.lync",
            EXE, cases[i]);

        if (run(cmd) == 0) {
            fprintf(stderr, "\nExpected a compile error: %s\n", cases[i]);
            return -1;
        }
    }

    return 0;
}

/* ---------------------------------------------------------
 * Main
 * --------------------------------------------------------- */

int main(int argc, char **argv)
{
    const char *preference = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--cc") == 0) preference = "cc";
        else if (strcmp(argv[i], "--gcc") == 0) preference = "gcc";
        else if (strcmp(argv[i], "--clang") == 0) preference = "clang";
        else if (strcmp(argv[i], "--zig-cc") == 0) preference = "zig cc";
        else if (strcmp(argv[i], "--tests") == 0) run_tests = 1;
        else if (strcmp(argv[i], "--examples") == 0) run_examples_flag = 1;
        else {
            fprintf(stderr,
                "usage: build [--cc|--gcc|--clang|--zig-cc] [--tests] [--examples]\n");
            return 1;
        }
    }

    printf("=================================\n");
    printf("          Lyn Build System       \n");
    printf("=================================\n");

    if (make_output_dir() != 0)
        return 1;

    if (select_compiler(preference) != 0)
        return 1;

    printf("\n[1/4] Building driver...\n");

    if (build_driver("lyn", "driver/src/main.c") != 0)
        return 1;

    if (build_driver("lyn_test", "driver/tests/test_main.c") != 0)
        return 1;

    if (build_driver("lync", "driver/src/lync_main.c") != 0)
        return 1;

    printf("\n[2/4] Building freestanding VM...\n");

    if (build_freestanding_vm() != 0)
        return 1;

    if (run_tests && build_vm_tests() != 0)
        return 1;

    printf("\n[3/4] Building compiler (Lyn)...\n");

    if (build_compiler() != 0)
        return 1;

    if (run_tests || run_examples_flag)
        printf("\n[4/4] Running selected checks...\n");

    if (run_tests && run_language_tests() != 0)
        return 1;

    if (run_examples_flag && run_examples() != 0)
        return 1;

    if (run_tests && run_reject_tests() != 0)
        return 1;

    printf("\n=================================\n");
    printf("          BUILD SUCCESS          \n");
    printf("=================================\n");

    printf("\nCompile:\n");
    printf("  " RUN_PREFIX "out" SEP "lync%s examples/hello.lyn -o out" SEP "hello.lync\n", EXE);

    printf("\nRun:\n");
    printf("  " RUN_PREFIX "out" SEP "lyn%s out" SEP "hello.lync\n", EXE);

    printf("\nCompile the compiler with itself:\n");
    printf("  " RUN_PREFIX "out" SEP "lync%s compiler/main.lyn -o out" SEP "lync.lync\n", EXE);

    return 0;
}
