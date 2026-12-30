#ifndef LYN_H
#define LYN_H
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct lyn_vm lyn_vm;

typedef enum {
    LYN_TAG_NIL = 0, LYN_TAG_BOOL, LYN_TAG_I32, LYN_TAG_U32,
    LYN_TAG_U16, LYN_TAG_U8, LYN_TAG_FIXED, LYN_TAG_FIXED32,
    LYN_TAG_HANDLE, LYN_TAG_STR, LYN_TAG_OBJ, LYN_TAG_SLICE,
} lyn_tag;

typedef struct {
    lyn_tag tag;
    union {
        bool b;
        int32_t i32;
        uint32_t u32;
        uint16_t u16;
        uint8_t u8;
        int32_t fixed;
        int32_t fixed32;
        uint32_t handle;
        struct { const uint8_t *ptr; uint32_t len; } str;
        struct { uint8_t *ptr; } obj;
        struct { uint8_t *ptr; uint32_t len; uint32_t elem_size; } slice;
    } as;
} lyn_val;

typedef enum {
    LYN_OK = 0,
    LYN_FAULT_INVALID_BYTECODE, LYN_FAULT_STACK_OVERFLOW,
    LYN_FAULT_STACK_UNDERFLOW, LYN_FAULT_INT_OVERFLOW,
    LYN_FAULT_DIV_BY_ZERO, LYN_FAULT_ARENA_EXHAUSTED,
    LYN_FAULT_BUDGET_EXHAUSTED, LYN_FAULT_INVALID_OPCODE,
    LYN_FAULT_INVALID_CONST, LYN_FAULT_INVALID_SLOT,
    LYN_FAULT_NO_SUCH_FUNCTION, LYN_FAULT_NO_SUCH_HOST,
    LYN_FAULT_TYPE_MISMATCH, LYN_FAULT_HOST_ERROR, LYN_FAULT_EXPLICIT,
    LYN_FAULT_OUT_OF_BOUNDS, LYN_FAULT_BAD_STRUCT, LYN_FAULT_BAD_ARITY,
    LYN_FAULT_ASSERT, LYN_FAULT_NO_ARM,
} lyn_fault_kind;

typedef struct { lyn_fault_kind kind; int line; const char *msg; } lyn_fault;
typedef int (*lyn_host_fn)(lyn_vm *vm, const lyn_val *args, size_t argc, lyn_val *out);
typedef int (*lyn_write_fn)(void *context, const uint8_t *data, size_t len);

/* The VM performs no dynamic allocation. The caller owns all storage and must
   keep it alive until the VM is no longer used. All buffers must be suitably
   aligned for ordinary C objects (at least 8-byte alignment). */
size_t  lyn_vm_size(void);
/* Returns 0 on success. The three storage regions must not overlap. */
int     lyn_init(void *vm_storage, size_t vm_storage_len,
                 void *metadata, size_t metadata_len,
                 void *arena, size_t arena_len);
/* Output callbacks return 0 on success and non-zero on failure. */
void    lyn_set_output(lyn_vm *vm, lyn_write_fn write_fn, void *context);
void    lyn_set_budget(lyn_vm *vm, size_t mem_soft, size_t mem_max, size_t instrs);
void    lyn_set_budget_simple(lyn_vm *vm, size_t mem, size_t instrs);
/* Loads and verifies one module (bytecode format 5) and runs its global
   initialisers. */
int     lyn_load(lyn_vm *vm, const uint8_t *bytecode, size_t len);
/* On success `out`, if not NULL, receives the return value (LYN_TAG_NIL for a
   function without one). Objects and slices stay valid until the next call. */
int     lyn_call(lyn_vm *vm, const char *fn_name, const lyn_val *args, size_t argc, lyn_val *out);
/* Host names must be unique and contain 1 to 63 characters. */
int     lyn_register_host(lyn_vm *vm, const char *name, lyn_host_fn fn);
const lyn_fault *lyn_last_fault(lyn_vm *vm);
uint32_t lyn_function_count(const lyn_vm *vm);
const char *lyn_function_name(const lyn_vm *vm, uint32_t index);
/* Reset execution state and runtime allocations; retain module and globals. */
void    lyn_reset(lyn_vm *vm);

#ifdef __cplusplus
}
#endif
#endif
