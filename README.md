# Lyn

Lyn is a statically typed language for small, predictable scripts embedded in applications.


The language uses value semantics, fixed-size arrays, fixed-point numbers and explicit memory limits. Scripts execute in a compact C99 virtual machine. The VM core performs no dynamic allocation and has no libc dependency; the embedding application supplies its storage and host functions.

## Features

- Static types with local type inference
- Functions, structs and payload-free enums
- Fixed-size arrays and non-owning slices
- Checked integer arithmetic and bounds-checked access
- `fixed` (16.16) and `fixed32` (24.8) fixed-point values
- `if`, `while`, `switch`, `assert` and `try`
- Host functions and opaque resource handles
- Instruction and runtime-memory budgets
- Version 5 bytecode verification and source-line fault reporting
- C99 embedding API with caller-owned memory

## Build

Requirements:

- A C99 compiler (`cc`, `gcc`, `clang` or `zig cc`)

```sh
cc build.c -o build
./build
```

The build has four steps:

1. Build the drivers (`out/lyn`, `out/lyn_test`, `out/lync`) in C.
2. Build the VM in freestanding mode and run the VM tests (`out/lyn_vm_test`).
3. Build the compiler in Lyn. The prebuilt stage-0 module `seed/lync_seed.lync` compiles `compiler/main.lyn` into `out/lync.lync`. Then `out/lync` compiles `compiler/main.lyn` again into `out/lync2.lync`, and the build fails if the two modules differ.
4. Run the language tests, the examples and the reject tests with `out/lync`.

On Windows, compile `build.c` with a C compiler, for example `zig cc -O2 -std=c99 build.c -o build.exe`, then run `.\build.exe`.

`seed/lync_seed.lync` is the bootstrap image: it is itself `compiler/main.lyn` compiled by the former stage-0 compiler. It is kept only to start the chain. After step 3 the compiler builds itself.

## Compile and run

```sh
./out/lync examples/hello.lyn -o out/hello.lync
./out/lyn out/hello.lync
```

Run `out/lync` from the repository root. The compiler module reads its input and output paths from two files (`compiler/dump_path.txt` and `compiler/out_path.txt`); the `lync` driver writes these files and then calls the compiler module at `out/lync.lync`. Set `LYN_COMPILER` to load a different compiler module.

Compile and run the language tests:

```sh
./out/lync examples/tests.lyn -o out/tests.lync
./out/lyn_test out/tests.lync
```

Compile the compiler with itself:

```sh
./out/lync compiler/main.lyn -o out/lync.lync
```

The `lyn` and `lyn_test` drivers register the host functions `print`, `file_size`, `file_read`, `file_write` and `file_append`. The `lyn` driver's memory defaults (512 MB arena, 4 MB metadata, 2e10 instructions) are large enough to run the compiler; override them with `LYN_ARENA_BYTES`, `LYN_METADATA_BYTES` and `LYN_INSTRUCTION_BUDGET`.

## Embed

Include `vm/include/lyn.h` and compile `vm/src/lyn.c` into the host application. Allocate aligned storage for the VM, loaded-module metadata and runtime arena. Use `lyn_vm_size()` to obtain the required VM storage size, then initialise the VM with `lyn_init()`.

The host application owns all supplied buffers and keeps them valid for the VM lifetime. Register host functions with `lyn_register_host()`. Set an output callback with `lyn_set_output()` when the script uses `print_i32` or `print_str`.

See [docs/lyn_doc.md](docs/lyn_doc.md) for the language reference, [docs/compiler.md](docs/compiler.md) for the compiler implementation and [examples/](examples/) for programs.
