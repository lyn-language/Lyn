# Lyn Language Reference

## 1. Language model

Lyn is a statically typed language for scripts embedded in host applications. The compiler translates Lyn source code into bytecode. A C99 virtual machine executes the bytecode.

The language is designed around the following properties:

- Values have explicit types.
- Structs and fixed-size arrays use value semantics.
- Arrays have a compile-time length.
- Slices are non-owning views of existing byte arrays or numeric arrays.
- Runtime objects are allocated from a bounded arena.
- Integer overflow, division by zero and invalid memory access produce runtime faults.
- The VM enforces an instruction budget and a memory budget.
- Host resources are represented by integer handles, not native pointers.

The VM core performs no dynamic allocation. The embedding application supplies VM storage, module-metadata storage and the runtime arena.

## 2. Source format

Lyn source files use UTF-8. Identifiers use ASCII letters, digits and underscores. An identifier must begin with a letter or underscore.

Newlines separate statements. Semicolons may also separate statements. A semicolon is optional at the end of a block statement.

The lexer supports line comments and block comments:

```lyn
// Line comment
/* Block comment */
```

### 2.1 Keywords

```text
const var let struct enum fn import if else while switch
return try as and or not true false assert test
```

### 2.2 Literals

| Literal | Example | Type or meaning |
|---|---|---|
| Decimal integer | `42`, `1_000` | Integer literal; type is selected by context, otherwise `i32` |
| Hexadecimal integer | `0x2A` | Integer literal |
| Binary integer | `0b101010` | Integer literal |
| Fixed-point | `12.5` | `fixed` literal, encoded as 16.16 |
| Boolean | `true`, `false` | `bool` |
| String | `"sensor ready"` | Compile-time byte array |
| Array | `[2, 4, 8]` | Fixed-size numeric array |
| Struct | `Point{ x: 2, y: 4 }` | Struct value |
| Enum member | `Mode.active` | Member of a payload-free enum |

A decimal integer literal must fit in `i32`; hexadecimal and binary literals may use all 32 bits. An unknown character or an unterminated string or comment is a compile error.

String escape sequences are processed by the compiler. Supported escapes are `\n`, `\t`, `\r` and `\0`; other escaped characters are emitted without the backslash. String literals are stored in bytecode as constant byte sequences; they are not null-terminated C strings. Fixed-point literals retain up to four fractional decimal digits. Additional fractional digits are discarded.

## 3. Types

### 3.1 Scalar types

| Type | Description |
|---|---|
| `bool` | Boolean value |
| `i32` | Signed 32-bit integer |
| `u32` | Unsigned 32-bit integer |
| `u16` | Unsigned 16-bit integer |
| `u8` | Unsigned 8-bit integer |
| `fixed` | Signed 16.16 fixed-point value stored in 32 bits |
| `fixed32` | Signed 24.8 fixed-point value stored in 32 bits |
| `handle` | Opaque 32-bit host-resource identifier |

The VM computes all integer arithmetic in signed 32 bits, so `u32` values are currently limited to `0` through `2147483647`.

Integer arithmetic is checked by the VM. An arithmetic overflow produces a fault. Division or remainder by zero produces a fault.

### 3.2 Structs

A struct contains named fields. Fields are stored in declaration order. A field may have a literal default value.

```lyn
struct Position {
    x: i32,
    y: i32,
}

struct Device {
    address: u8 = 32,
    enabled: bool = false,
}

fn main() {
    var p = Position{ x: 10, y: 20 }
    p.x = 12
    let d = Device{ enabled: true }
}
```

Struct values use value semantics when assigned or passed to functions. A struct literal may omit fields. Omitted scalar fields are zero-initialised unless a default value is declared. Omitted composite fields are zero-initialised unless a default value is declared. A `var` declared without an initialiser applies the same defaults.

Slices cannot be stored in struct fields. Struct fields may use supported scalar, enum, struct or fixed-size array types.

### 3.3 Enums

Enums contain named members and have no payloads. A member is represented by its zero-based position in the declaration.

```lyn
enum DeviceState {
    stopped,
    starting,
    running,
    fault,
}

fn state_code(state: DeviceState): i32 {
    return state as i32
}
```

Values of two different enums cannot be assigned or compared without a conversion. Enum members are accessed with `EnumName.member`. Enum values can be converted to integer types with `as`.

### 3.4 Fixed-size arrays

An array type has the form `[T; N]`, where `T` is a scalar type and `N` is an integer literal or constant.

```lyn
var samples: [i32; 4]
var levels = [10, 20, 30]
levels[1] = 25
```

Array literals infer their element type from the first element. Elements can be any scalar type, including `bool` and enums. Arrays of structs or arrays are not supported. An array literal holds at most 256 elements.

Array assignment uses value semantics. Array indexing is bounds-checked. An invalid index produces a runtime fault.

### 3.5 Slices

A slice type has the form `[T]`. A slice is a non-owning view containing a pointer to existing data, a length and an element width.

A slice is created from an array with a range expression:

```lyn
let view = samples[1..3]
```

The lower bound is inclusive. The upper bound is exclusive. Slice indexing is bounds-checked. A slice cannot be sliced again by the current compiler.

A slice can be held in a local (`let` or `var` with an initialiser), indexed, and passed to host functions and `fmt`. Slices cannot be globals, function parameters, return types or struct fields, and they are read-only except as a `fmt` destination.

### 3.6 Strings and byte buffers

A string literal is a compile-time byte sequence. The compiler can use a string literal where a byte array is expected.

Runtime byte buffers use `[u8; N]`. A slice of a byte buffer can represent the written portion of that buffer. Lyn does not provide a dynamically allocated string type.

## 4. Declarations

The compiler accepts the following top-level declarations:

```lyn
const MAX_ITEMS = 16
var active_count: i32 = 0

struct Point {
    x: i32,
    y: i32,
}

enum ResultCode {
    ok,
    invalid_input,
}

fn add(a: i32, b: i32): i32 {
    return a + b
}

test "addition returns the sum" {
    assert add(2, 3) == 5
}
```

`const` declarations require a literal or an earlier constant. Constants can be used as array lengths and `switch` cases. A top-level `var` declares mutable global state. Its initialiser is executed by the module initialisation function, and may only call functions declared above it. Assigning to a struct or array global copies into its permanent storage.

A function parameter has the form `name: Type`. A function declaration has the form `fn name(parameters): Type`. The return type after the closing parenthesis is optional. A function without a return type returns no value. A function with a return type must return a value of that type on every terminating path.

A `test` declaration takes a string description and a block. The compiler converts the description into a function name beginning with `test_`. The `lyn_test` driver executes functions with this prefix.

### 4.1 Imports

An import names a source file relative to the importing source file:

```lyn
import "math"
```

The compiler searches for `math.lyn` and then `math` in the source file directory. Imported declarations share the importing module's declaration namespace. The maximum import depth is eight. A source file is imported only once in a compilation.

## 5. Statements

### 5.1 Local declarations

`let` declares an immutable local. `var` declares a mutable local.

```lyn
let limit = 100
var count: u16 = 0
count = count + 1
```

A type annotation is optional when the compiler can infer the type from the initialiser. A mutable variable without an initialiser requires a type annotation and is zero-initialised.

Assignment to an immutable local or field produces a compile-time error.

### 5.2 Conditional statements

```lyn
if temperature > 80 {
    state = DeviceState.fault
} else {
    state = DeviceState.running
}
```

`if` can also be used as an expression. Both branches must produce the same type.

```lyn
let target = if enabled { 100 } else { 0 }
```

### 5.3 Loops

`while` repeats its block while the condition is true.

```lyn
var index: i32 = 0
while index < 4 {
    index = index + 1
}
```

### 5.4 Switch

`switch` compares one value against literal, constant or enum-member cases. `_` defines the default case and must come last. Each case uses `=>`.

```lyn
switch state {
    DeviceState.stopped => start_device(),
    DeviceState.running => update_device(),
    _ => report_fault(),
}
```

`switch` can be used as an expression. All expression arms must produce the same type. Arms can contain a block or a single expression. A switch without `_` produces a no-matching-arm runtime fault when no case matches. The compiler also reports a warning when an enum switch has no `_` arm.

### 5.5 Return

`return` exits the current function. A value is required when the function declares a return type. A value is not permitted in a function without a return type.

### 5.6 Assertions

`assert` requires a boolean expression. If the expression is false, execution stops with an assertion fault.

```lyn
assert count <= limit
```

### 5.7 `try`

`try expression` is an early-return operator for a user-defined result struct. The expression must return a struct containing:

- `ok: bool`
- `code: EnumType`

The enclosing function must return the same struct type. If `ok` is false, the result struct is returned immediately. If `ok` is true, the expression evaluates to the `value` field when that field exists; otherwise it evaluates to the result struct.

```lyn
enum ErrorCode {
    none,
    invalid_value,
}

struct Result {
    ok: bool,
    code: ErrorCode,
    value: i32,
}

fn checked_value(): Result {
    return Result{ ok: true, code: ErrorCode.none, value: 7 }
}

fn use_value(): Result {
    let value = try checked_value()
    return Result{ ok: true, code: ErrorCode.none, value: value }
}
```

## 6. Expressions

### 6.1 Operators

| Category | Operators |
|---|---|
| Unary | `-`, `not`, `try` |
| Multiplicative | `*`, `/`, `%` |
| Additive | `+`, `-` |
| Comparison | `==`, `!=`, `<`, `<=`, `>`, `>=` |
| Logical | `and`, `or` |
| Conversion | `as` |

Multiplication, division and remainder have higher precedence than addition and subtraction. Comparisons have lower precedence than arithmetic. `not` is evaluated before comparisons. `and` has higher precedence than `or`.

`and` and `or` use short-circuit evaluation. Logical operands must be boolean values. Boolean values support equality and inequality comparisons.

Remainder is not supported for fixed-point values.

### 6.2 Numeric conversions

The `as` operator converts a value to a supported numeric or handle type. It binds more tightly than arithmetic: `value * 2 as fixed` means `value * (2 as fixed)`.

```lyn
let raw = 255 as u8
let ratio = 12 as fixed
let id = 4 as handle
```

Conversions to `u8`, `u16` and `u32` perform range checks. A value outside the target range produces a runtime fault. Conversion between integer and fixed-point types adjusts the fixed-point scale.

### 6.3 Function calls

Functions are called by name. Arguments must match the declared parameter types. The compiler checks the argument count and types.

```lyn
fn clamp_low(value: i32, minimum: i32): i32 {
    if value < minimum {
        return minimum
    }
    return value
}
```

### 6.4 Array indexing and ranges

Array and slice indices use `i32` expressions. An out-of-range index produces a runtime fault. An array range creates a non-owning slice using `[start..end]` notation.

### 6.5 Fixed-point arithmetic

`fixed` uses a 16-bit fractional field. `fixed32` uses an 8-bit fractional field. Both types are stored in signed 32-bit values.

The compiler converts decimal fixed-point literals to `fixed`. The `as` operator converts between `fixed`, `fixed32` and integer types. Fixed-point multiplication and division preserve the selected scale.

## 7. Built-in functions

### 7.1 `print_i32`

```lyn
print_i32(value)
```

Writes an integer value followed by a newline through the VM output callback. The argument must have an integer-compatible type: `i32`, `u32`, `u16`, `u8`, `handle` or an enum.

### 7.2 `print_str`

```lyn
print_str("system ready")
```

Writes a string literal followed by a newline through the VM output callback. The current compiler requires a string literal argument.

### 7.3 `fmt`

```lyn
var buffer: [u8; 64]
let length = fmt(buffer, "value={d}, enabled={b}", 42, true)
```

Writes formatted bytes into a caller-provided byte array or byte slice. The return value is the number of bytes written. The output does not include a terminating zero byte.

Supported format specifiers:

| Specifier | Argument |
|---|---|
| `{s}` | String, byte array or byte slice |
| `{d}` | Integer |
| `{b}` | Boolean |
| `{f}` | `fixed` or `fixed32` |

The number of format arguments is limited to 16. A format mismatch or output overflow produces a runtime fault. A literal brace is written `{{` or `}}`.

### 7.4 `print`

```lyn
let id = 42
let limit = 100
print("id={id}, limit={limit}")
print("id={{literal}}")
```

When the argument is a string literal, `print` is compiled to a bytecode instruction that formats the literal, writes the result and a newline. A placeholder `{name}` or `{name.field}` names a local, a global or a field of one. The value is loaded at the point of the call.

The compiler selects the format specifier from the type of the value:

| Type | Specifier |
|---|---|
| `i32`, `u32`, `u16`, `u8`, `handle`, enum | `{d}` |
| `bool` | `{b}` |
| `fixed`, `fixed32` | `{f}` |
| `[u8; N]` and byte slice | `{s}` |

A placeholder that names an unknown variable, names an invalid field, or refers to an unsupported type such as a struct is a compile error. Expressions and function calls are not permitted inside a placeholder. A literal brace is written `{{` or `}}`.

The formatted output is limited to 256 bytes. A longer result produces a runtime fault.

When the argument is not a string literal, the call remains a host function. See section 7.5.

### 7.5 Host functions

Any function call whose name is not a Lyn function or built-in is emitted as a host-function call. The command-line drivers register a host function named `print`. It accepts a string, byte array, byte slice, integer, boolean or fixed-point value and writes it followed by a newline. A string literal argument is compiled to the bytecode instruction described in section 7.4 and does not call this host function. A slice passed to this driver function must contain bytes. This function is provided by the driver, not by the language or VM core. The host application registers the function by name with `lyn_register_host()`.

The drivers also register three file functions. They return an `i32` value. A path can be a string literal, a byte array or a byte slice. The maximum path length is 1023 bytes.

| Function | Result |
|---|---|
| `file_size(path)` | Byte length of the file, or `-1` |
| `file_read(path, buffer)` | Number of bytes read into a `[u8; N]` array, or `-1` |
| `file_write(path, data)` | Number of bytes written from a string, byte array or byte slice, or `-1` |
| `file_append(path, data)` | Same as `file_write`, but appends instead of truncating; creates the file if missing |

These functions are provided by the driver, not by the language or VM core. A host application that runs untrusted scripts must register only the host functions it needs.

Host functions receive the VM pointer, an argument array, an argument count and an output value. The current compiler emits host calls with a result value of type `i32`.

A host function can use `handle` values to identify resources owned by the application. The VM does not resolve or dereference host handles.

## 8. Runtime behaviour

### 8.1 Memory regions

The embedding application supplies three memory regions:

| Region | Purpose |
|---|---|
| VM storage | Internal VM state |
| Metadata storage | Function tables, constants, bytecode copies, line tables and verifier workspace |
| Runtime arena | Structs, arrays and other script runtime objects |

The VM does not allocate or release memory dynamically. All supplied regions must remain valid while the VM uses them. Buffers must be aligned to at least eight bytes.

The runtime arena is a bump allocator, so every struct or array created during a call, including in a loop, counts against the memory budget until the call ends. Objects are not individually freed. The arena is reset before each function call, except for storage retained by module initialisation.

### 8.2 Memory and instruction budgets

`lyn_set_budget()` sets the soft memory limit, hard memory limit and instruction limit. The effective runtime arena limit cannot exceed the supplied arena size. If the soft limit exceeds the hard limit, the soft limit is reduced to the hard limit.

`lyn_set_budget_simple()` sets the soft and hard memory limits to the same value.

Instruction use is counted during execution. Reaching the instruction limit produces a budget fault.

### 8.3 Runtime faults

Runtime faults stop the current call. The embedding application can retrieve the fault with `lyn_last_fault()`.

Fault categories include:

- Invalid bytecode or opcode
- Stack overflow or underflow
- Integer overflow
- Division by zero
- Arena or instruction-budget exhaustion
- Invalid constant, local slot or function reference
- Type mismatch
- Host-function failure
- Out-of-bounds access
- Invalid struct access
- Invalid function arity
- Assertion failure
- No matching switch arm

The bytecode contains source-line information. The VM reports the source line associated with the faulting instruction.

### 8.4 Bytecode verification

The VM loads only version 5 bytecode and verifies it during loading. Verification checks instruction encoding, operand ranges, function and constant references, jump destinations, stack underflow, stack overflow and stack-height consistency at control-flow joins.

Older bytecode is rejected; recompile it from source. The verifier does not prove the layout of nested structs, so do not treat it as a sandbox for hostile, hand-crafted bytecode. Load modules built by a compiler you trust.

## 9. C embedding API

Include `lyn.h` and compile `vm/src/lyn.c` with the host application.

### 9.1 Initialisation

```c
size_t vm_size = lyn_vm_size();
lyn_init(vm_storage, vm_size,
         metadata, metadata_size,
         arena, arena_size);
```

The application allocates and owns all three buffers. The buffers must be aligned to at least eight bytes. The VM storage buffer must contain at least `lyn_vm_size()` bytes.

### 9.2 Loading and execution

```c
lyn_load(vm, bytecode, bytecode_size);
lyn_call(vm, "main", NULL, 0, NULL);
```

Load one module per VM initialisation. A second call to `lyn_load()` on the same VM is rejected.

### 9.3 Host registration and output

```c
lyn_register_host(vm, "read_sensor", read_sensor);
lyn_set_output(vm, write_output, output_context);
```

The output callback is used by `print_i32` and `print_str`. The callback returns zero on success and a non-zero value on failure. Host functions are invoked by name. Registered names must contain 1 to 63 characters and must be unique within the VM.

### 9.4 API reference

| Function | Purpose |
|---|---|
| `lyn_vm_size()` | Return the required VM storage size |
| `lyn_init()` | Initialise caller-owned VM, metadata and arena buffers |
| `lyn_set_output()` | Set the output callback and context |
| `lyn_set_budget()` | Set memory and instruction limits |
| `lyn_set_budget_simple()` | Set equal soft and hard memory limits |
| `lyn_load()` | Load and verify a bytecode module |
| `lyn_call()` | Execute a named function |
| `lyn_register_host()` | Register a host function |
| `lyn_last_fault()` | Return the last runtime or loading fault |
| `lyn_function_count()` | Return the number of loaded functions |
| `lyn_function_name()` | Return a function name by index |
| `lyn_reset()` | Reset execution state and runtime allocations |

`lyn_reset()` clears execution state and releases runtime-arena allocations made after module initialisation. It preserves loaded module metadata and global values. The VM does not provide a deallocation function. The embedding application releases the supplied buffers after the VM is no longer in use.

## 10. Compiler and tools

The compiler is implemented in Lyn and compiles itself. See `docs/compiler.md` for the module layout and the build chain.

```sh
./out/lync input.lyn -o output.lync
./out/lyn output.lync
./out/lyn_test tests.lync
```