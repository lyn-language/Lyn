#include "lyn.h"
#include <stdio.h>
#include <string.h>

#define VM_BYTES 65536
#define META_BYTES 8192
#define ARENA_BYTES 1024
#define SMALL_META_BYTES 16

typedef union { long double align; void *ptr; uint8_t bytes[VM_BYTES]; } vm_store;
typedef union { long double align; void *ptr; uint8_t bytes[META_BYTES]; } meta_store;
typedef union { long double align; void *ptr; uint8_t bytes[ARENA_BYTES]; } arena_store;
typedef union { long double align; void *ptr; uint8_t bytes[SMALL_META_BYTES]; } small_meta_store;

static vm_store vm_mem;
static meta_store meta_mem;
static arena_store arena_mem;
static small_meta_store small_meta;
static char output[64];
static size_t output_len;
static int passes, failures;

static void check(int condition, const char *name) {
    if (condition) { printf("ok    %s\n", name); passes++; }
    else { printf("FAIL  %s\n", name); failures++; }
}
static int dummy_host(lyn_vm *vm, const lyn_val *args, size_t argc, lyn_val *out) {
    (void)vm; (void)args; (void)argc; (void)out;
    return 0;
}
static int capture(void *context, const uint8_t *data, size_t len) {
    (void)context;
    if (output_len + len > sizeof output) return -1;
    memcpy(output + output_len, data, len);
    output_len += len;
    return 0;
}
static lyn_vm *new_vm(void) {
    if (lyn_init(vm_mem.bytes, sizeof vm_mem.bytes,
                 meta_mem.bytes, sizeof meta_mem.bytes,
                 arena_mem.bytes, sizeof arena_mem.bytes) != 0) return NULL;
    lyn_vm *vm = (lyn_vm *)vm_mem.bytes;
    lyn_set_output(vm, capture, NULL);
    return vm;
}
static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
/* One v5 function: main() { print_i32(42); halt }. */
static size_t make_print_module(uint8_t *b, size_t cap) {
    size_t p = 0;
#define BYTE(v) do { if (p >= cap) return 0; b[p++] = (uint8_t)(v); } while (0)
#define U32(v) do { if (p + 4 > cap) return 0; put32(b + p, (uint32_t)(v)); p += 4; } while (0)
    BYTE('L'); BYTE('Y'); BYTE('N'); BYTE('B');
    BYTE(5); BYTE(0); BYTE(0); BYTE(0); U32(1);
    U32(4); BYTE('m'); BYTE('a'); BYTE('i'); BYTE('n');
    U32(0); U32(1);             /* locals, constants */
    BYTE(0); U32(42);           /* i32 constant */
    U32(7);                     /* code length */
    BYTE(0x01); U32(0);         /* CONST 0 */
    BYTE(0x50);                 /* PRINT_I32 */
    BYTE(0x00);                 /* HALT */
    U32(1); U32(0); U32(1);    /* one line entry: pc 0, line 1 */
#undef BYTE
#undef U32
    return p;
}
/* seven() -> i32 { return 7 } */
static const uint8_t seven_module[] = {
    'L','Y','N','B', 5,0,0,0, 1,0,0,0,
    5,0,0,0, 's','e','v','e','n',
    0,0,0,0, 1,0,0,0, 0, 7,0,0,0,      /* locals, constants: i32 7 */
    6,0,0,0, 0x01, 0,0,0,0, 0x41,       /* CONST 0; RET */
    0,0,0,0                             /* no line entries */
};
int main(void) {
    uint8_t bytecode[128];
    size_t len;
    lyn_vm *vm;

    check(lyn_vm_size() <= sizeof vm_mem.bytes, "VM storage size is queryable");
    check(lyn_init(NULL, 0, meta_mem.bytes, sizeof meta_mem.bytes,
                   arena_mem.bytes, sizeof arena_mem.bytes) != 0, "reject null VM storage");

    vm = new_vm();
    check(vm != NULL, "initialize caller-owned storage");
    check(lyn_load(vm, (const uint8_t *)"NOPE", 4) != 0, "reject invalid bytecode magic");

    vm = new_vm();
    len = make_print_module(bytecode, sizeof bytecode);
    check(len != 0 && lyn_load(vm, bytecode, len) == 0, "load and verify v5 bytecode");
    output_len = 0;
    check(lyn_call(vm, "main", NULL, 0, NULL) == 0, "execute bytecode entry point");
    check(output_len == 3 && memcmp(output, "42\n", 3) == 0, "route VM output through host callback");
    check(lyn_function_count(vm) == 1, "report function count");
    check(strcmp(lyn_function_name(vm, 0), "main") == 0, "report function name");
    check(lyn_register_host(vm, "dummy", dummy_host) == 0, "register host function");
    check(lyn_register_host(vm, "dummy", dummy_host) != 0, "reject duplicate host function");

    lyn_val result;
    result.tag = LYN_TAG_BOOL;
    check(lyn_call(vm, "main", NULL, 0, &result) == 0 && result.tag == LYN_TAG_NIL,
          "set out even when there is no return value");
    check(lyn_call(vm, "missing", NULL, 0, NULL) != 0 &&
          lyn_last_fault(vm)->kind == LYN_FAULT_NO_SUCH_FUNCTION,
          "report an unknown function after a successful call");

    vm = new_vm();
    check(lyn_load(vm, seven_module, sizeof seven_module) == 0 &&
          lyn_call(vm, "seven", NULL, 0, &result) == 0 &&
          result.tag == LYN_TAG_I32 && result.as.i32 == 7, "return a value to the caller");

    bytecode[4] = 3;
    vm = new_vm();
    check(lyn_load(vm, bytecode, len) != 0, "reject old bytecode version");
    bytecode[4] = 5;

    vm = new_vm();
    check(lyn_load(vm, bytecode, len - 1) != 0, "reject truncated bytecode");

    check(lyn_init(vm_mem.bytes, sizeof vm_mem.bytes,
                   small_meta.bytes, sizeof small_meta.bytes,
                   arena_mem.bytes, sizeof arena_mem.bytes) == 0,
          "initialise VM with limited metadata storage");
    vm = (lyn_vm *)vm_mem.bytes;
    check(lyn_load(vm, bytecode, len) != 0, "reject module when metadata storage is insufficient");

    vm = new_vm();
    bytecode[37] = 0x50; /* PRINT_I32 with an empty evaluation stack. */
    check(lyn_load(vm, bytecode, len) != 0, "verifier rejects stack underflow");

    printf("\n%d passed, %d failed\n", passes, failures);
    return failures ? 1 : 0;
}
