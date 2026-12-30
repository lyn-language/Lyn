# Lyn compiler

The Lyn compiler is written in Lyn. `compiler/main.lyn` is the entry point. It compiles a source file to a version 5 bytecode module. The modules are byte-for-byte identical to the modules of the former stage-0 compiler on the example corpus.

## Modules

| File | Contents |
|---|---|
| `compiler/main.lyn` | Driver: reads the paths, runs the lexer, parser and emitter, writes the module |
| `compiler/lex.lyn` | Token kinds, keyword table, `scan`, `skipWs`, number and string scanning |
| `compiler/ast.lyn` | `Op`, `Scalar`, `Ty`, `Const`, declaration records, `LVal`, `ExprResult`, `StmtRes` |
| `compiler/parser.lyn` | Pools, names, types, declarations, imports, the module writer call |
| `compiler/parse_stmt.lyn` | Blocks, statements, assignments, control flow, scopes |
| `compiler/parse_expr.lyn` | Expression precedence chain, literals, postfix access, calls, print formatting |
| `compiler/parse_expr2.lyn` | Print placeholders and `try` expressions (split from `parse_expr.lyn` to fit the source limit) |
| `compiler/emit.lyn` | Code and constant pools, jumps, `hoist`, function store, `writeModule` |
| `compiler/lib/buf.lyn` | Byte buffer helpers |

## Constraints

The compiler obeys the language limits it targets:

- No dynamic allocation. Every table is a fixed global array with a length counter. Every global array is allocated by `__init` at load time.
- Slices are not parameters, returns or struct fields. Buffers are passed as an array plus start and length.
- Strings are byte arrays, not null-terminated.
- Lyn arrays hold at most 50000 elements and an array literal holds at most 256 elements. Code and module buffers are therefore split into 48000-byte chunks.
- Names are one 32-bit integer: `offset * 32768 + length` into the name pool.
- A source file is limited to 46000 bytes. Each module stays below that limit.

## Interface

The `lync` driver (`driver/src/lync_main.c`) accepts `lync <input.lyn> -o <output.lync>`, writes the two path files, removes the output file, runs the compiler module `out/lync.lync`, and exits with status 1 when no module was written.

## Caps

| Area | Limit |
|---|---|
| Source bytes | 46000 |
| Tokens | 16384 |
| Names | 60000 bytes |
| Strings | 48000 bytes |
| Structs, fields | 128, 1024 |
| Enums, members | 64, 1024 |
| Functions, params | 512, 1024 |
| Globals | 256 |
| Constants | 512 definitions, 4096 pool entries |
| Items | 1024 |
| Code per function | 40000 bytes |
| Line entries | 4096 |
| Locals, scopes | 512, 64 |
| Imported files | 32, depth 4 |

Running out of a pool reports `TooComplex`, not a fault.

## Self-compilation

`out/lync.lync` is `compiler/main.lyn` compiled by the stage-0 seed module (`seed/lync_seed.lync`). `out/lync` then compiles `compiler/main.lyn` with `out/lync.lync`, and the two modules are identical. The compiler also reproduces the former stage-0 modules for all examples and rejects the seven files in `tests/reject/`.

The self-compile takes about 0.6 s on the reference machine.

## History

The compiler was first written in Zig (`compiler/src/lync.zig`, 2356 lines). It was rewritten in Lyn in six milestones (lexer, AST, declarations, statements, expressions and emission, self-compile). The Zig source is not part of this repository. The stage-0 module built from it is kept as `seed/lync_seed.lync`.
