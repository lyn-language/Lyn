#include "lyn.h"

#define LYN_MAX_STACK 256
#define LYN_MAX_LOCALS 1024
#define LYN_MAX_FRAMES 1024
#define LYN_MAX_HOSTS 64
#define LYN_MAX_GLOBALS 256
#define LYN_BYTECODE_VERSION 5

/* operand of OP_CONVERT and OP_RETAG */
enum { LYN_KIND_INT = 0, LYN_KIND_FIXED, LYN_KIND_FIXED32, LYN_KIND_BOOL };

enum {
    OP_HALT = 0x00, OP_CONST = 0x01, OP_LOAD = 0x02, OP_STORE = 0x03,
    OP_POP = 0x07, OP_GLOAD = 0x08, OP_GSTORE = 0x09,
    OP_ADD = 0x10, OP_SUB = 0x11, OP_MUL = 0x12, OP_DIV = 0x13,
    OP_REM = 0x14, OP_NEG = 0x15,
    OP_NOT = 0x16, OP_FMUL = 0x17, OP_FDIV = 0x18,
    OP_CONVERT = 0x19, OP_RETAG = 0x1A,
    OP_EQ = 0x20, OP_NE = 0x21, OP_LT = 0x22, OP_LE = 0x23,
    OP_GT = 0x24, OP_GE = 0x25,
    OP_JMP = 0x30, OP_JZ = 0x31,
    OP_CALL = 0x40, OP_RET = 0x41, OP_CALL_HOST = 0x42,
    OP_PRINT_I32 = 0x50, OP_PRINT_STR = 0x51,
    OP_STRBUF = 0x52, OP_FMT = 0x53,
    OP_PRINT_FMT = 0x54,
    OP_DUP = 0x60,
    OP_NEW_STRUCT = 0x61,
    OP_COPY_OBJ = 0x62,
    OP_FIELD_GET_32 = 0x63,
    OP_FIELD_SET_32 = 0x64,
    OP_ARR_NEW = 0x65,
    OP_ARR_LIT = 0x66,
    OP_ARR_GET_32 = 0x67,
    OP_ARR_SET_32 = 0x68,
    OP_SLICE_MAKE = 0x69,
    OP_SLICE_GET_32 = 0x6A,
    OP_CHECK_RANGE = 0x6B,
    OP_FIELD_GET_OBJ = 0x6C,
    OP_FIELD_SET_OBJ = 0x6D,
    OP_FAULT = 0xFE,
};

typedef struct {
    uint8_t tag;
    union {
        int32_t i32; int32_t fixed; bool b;
        struct { uint8_t *ptr; uint32_t len; } str;
    } as;
} lyn_const;

/* Every heap object (struct or array) is preceded by this header. A pointer in
   a LYN_TAG_OBJ value points at the payload, just past the header. The VM
   treats the header, not the instruction operands, as the authority on how
   large an object is and what shape it has. */
#define LYN_OBJ_HDR_SIZE 16
enum { LYN_OBJ_STRUCT = 1, LYN_OBJ_ARRAY = 2 };
typedef struct {
    uint32_t size;       /* payload bytes */
    uint32_t elem_size;  /* element width in bytes, 0 for structs */
    uint32_t count;      /* 1 for structs, element count for arrays */
    uint32_t kind;       /* LYN_OBJ_STRUCT or LYN_OBJ_ARRAY */
} lyn_obj_hdr;

typedef struct {
    uint32_t pc;      /* byte offset of the instruction */
    uint32_t line;    /* source line it came from */
} lyn_line;

typedef struct {
    char *name;
    uint32_t num_locals;
    uint32_t num_consts;
    lyn_const *consts;
    uint32_t code_len;
    uint8_t *code;
    lyn_line *lines;  /* sorted by pc; empty when the bytecode has no line table */
    uint32_t num_lines;
} lyn_func;

typedef struct {
    uint32_t ip;
    uint32_t locals_base;
    uint32_t stack_base;
    uint32_t func_idx;
} lyn_frame;

struct lyn_vm {
    uint8_t *arena; size_t arena_len; size_t arena_used;
    uint8_t *metadata; size_t metadata_len; size_t metadata_used;
    size_t mem_soft; size_t mem_max;
    size_t arena_base;                 /* bytes kept alive across calls (statics) */
    lyn_val globals[LYN_MAX_GLOBALS];
    lyn_val stack[LYN_MAX_STACK]; int sp;
    lyn_val locals[LYN_MAX_LOCALS]; int locals_top;
    lyn_frame frames[LYN_MAX_FRAMES]; int fsp;
    lyn_func *funcs; uint32_t num_funcs;
    size_t instr_budget; size_t instr_used;
    struct { char name[64]; lyn_host_fn fn; } hosts[LYN_MAX_HOSTS];
    int num_hosts;
    lyn_fault fault; bool has_fault;
    char msg_buf[160]; /* storage for composed fault messages */
    lyn_write_fn write_fn; void *write_context;
    /* instruction being executed, for the line number of a fault */
    const lyn_func *cur_fn; uint32_t cur_pc;
};

/* Small freestanding replacements. The VM core does not call libc. */
static void *vm_memset(void *dst, int value, size_t n) {
    uint8_t *d = (uint8_t *)dst; size_t i;
    for (i = 0; i < n; ++i) d[i] = (uint8_t)value;
    return dst;
}
static void *vm_memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst; const uint8_t *s = (const uint8_t *)src; size_t i;
    for (i = 0; i < n; ++i) d[i] = s[i];
    return dst;
}
static int vm_memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *x = (const uint8_t *)a, *y = (const uint8_t *)b; size_t i;
    for (i = 0; i < n; ++i) if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}
static size_t vm_strlen(const char *s) { size_t n = 0; while (s && s[n]) ++n; return n; }
static int vm_streq(const char *a, const char *b) {
    size_t i = 0; if (!a || !b) return a == b;
    while (a[i] && b[i] && a[i] == b[i]) ++i;
    return a[i] == b[i];
}
static void *meta_alloc(lyn_vm *vm, size_t size) {
    size_t aligned;
    if (size > (size_t)-1 - 7u) return NULL;
    aligned = (size + 7u) & ~(size_t)7u;
    if (aligned < size || aligned > vm->metadata_len ||
        vm->metadata_used > vm->metadata_len - aligned) return NULL;
    void *p = vm->metadata + vm->metadata_used;
    vm->metadata_used += aligned;
    vm_memset(p, 0, aligned);
    return p;
}
static void *meta_array_alloc(lyn_vm *vm, size_t count, size_t item_size) {
    if (item_size != 0 && count > (size_t)-1 / item_size) return NULL;
    return meta_alloc(vm, count * item_size);
}
static int size_add(size_t a, size_t b, size_t *out) {
    if (a > (size_t)-1 - b) return -1;
    *out = a + b;
    return 0;
}
static int append_u32(char *dst, size_t cap, size_t *n, uint32_t value) {
    char rev[10]; size_t k = 0;
    do { rev[k++] = (char)('0' + value % 10u); value /= 10u; } while (value && k < sizeof rev);
    if (*n + k >= cap) return -1;
    while (k) dst[(*n)++] = rev[--k];
    return 0;
}
static int format_i32(char *dst, size_t cap, int32_t value) {
    uint32_t mag; size_t n = 0;
    if (value < 0) { if (n >= cap) return -1; dst[n++] = '-'; mag = (uint32_t)(-(int64_t)value); }
    else mag = (uint32_t)value;
    if (append_u32(dst, cap, &n, mag) != 0) return -1;
    return (int)n;
}
static lyn_val nil_value(void) {
    lyn_val value;
    value.tag = LYN_TAG_NIL;
    value.as.u32 = 0;
    return value;
}

static uint32_t rd32(const uint8_t *b, uint32_t *p) {
    uint32_t v = (uint32_t)b[*p] | ((uint32_t)b[*p+1] << 8) |
                 ((uint32_t)b[*p+2] << 16) | ((uint32_t)b[*p+3] << 24);
    *p += 4; return v;
}
static uint16_t rd16(const uint8_t *b, uint32_t *p) {
    uint16_t v = b[*p] | (b[*p+1]<<8); *p += 2; return v;
}
static uint8_t rd8(const uint8_t *b, uint32_t *p) { return b[(*p)++]; }

/* bounds-checked readers used by lyn_load */
static int ld8(const uint8_t *b, uint32_t *p, size_t len, uint8_t *v) {
    if ((size_t)*p >= len) return -1;
    *v = b[(*p)++];
    return 0;
}
static int ld32(const uint8_t *b, uint32_t *p, size_t len, uint32_t *v) {
    if ((size_t)*p + 4 > len) return -1;
    *v = (uint32_t)b[*p] | ((uint32_t)b[*p + 1] << 8)
       | ((uint32_t)b[*p + 2] << 16) | ((uint32_t)b[*p + 3] << 24);
    *p += 4;
    return 0;
}

/* the last line-table entry at or before pc, or 0 when there is none */
static int line_at(const lyn_func *fn, uint32_t pc) {
    uint32_t lo = 0, hi = fn->num_lines;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (fn->lines[mid].pc <= pc) lo = mid + 1; else hi = mid;
    }
    return lo > 0 ? (int)fn->lines[lo - 1].line : 0;
}

/* `m` must outlive the VM; only the first fault of a call is kept */
static void set_fault(lyn_vm *vm, lyn_fault_kind k, const char *m) {
    if (vm->has_fault) return;
    vm->fault.kind = k;
    vm->fault.line = vm->cur_fn ? line_at(vm->cur_fn, vm->cur_pc) : 0;
    vm->fault.msg = m;
    vm->has_fault = true;
}

/* for a message held in temporary storage, such as a host or function name */
static void set_fault_copy(lyn_vm *vm, lyn_fault_kind k, const uint8_t *m, size_t n) {
    size_t i;
    if (vm->has_fault) return;
    if (n >= sizeof vm->msg_buf) n = sizeof vm->msg_buf - 1;
    for (i = 0; i < n; ++i) vm->msg_buf[i] = (char)m[i];
    vm->msg_buf[n] = 0;
    set_fault(vm, k, vm->msg_buf);
}

static void set_verify_fault(lyn_vm *vm, lyn_fault_kind k, const char *name,
                             uint32_t pc, const char *what) {
    size_t n = 0, i;
    const char *prefix = "verify: function ";
    for (i = 0; prefix[i] && n + 1 < sizeof vm->msg_buf; ++i) vm->msg_buf[n++] = prefix[i];
    for (i = 0; name && name[i] && n + 1 < sizeof vm->msg_buf; ++i) vm->msg_buf[n++] = name[i];
    prefix = ", pc ";
    for (i = 0; prefix[i] && n + 1 < sizeof vm->msg_buf; ++i) vm->msg_buf[n++] = prefix[i];
    (void)append_u32(vm->msg_buf, sizeof vm->msg_buf, &n, pc);
    prefix = ": ";
    for (i = 0; prefix[i] && n + 1 < sizeof vm->msg_buf; ++i) vm->msg_buf[n++] = prefix[i];
    for (i = 0; what && what[i] && n + 1 < sizeof vm->msg_buf; ++i) vm->msg_buf[n++] = what[i];
    vm->msg_buf[n] = 0;
    set_fault(vm, k, vm->msg_buf);
}

static uint8_t *arena_alloc(lyn_vm *vm, size_t size) {
    size_t limit = vm->mem_soft < vm->mem_max ? vm->mem_soft : vm->mem_max;
    if (limit > vm->arena_len) limit = vm->arena_len;
    /* object headers hold u32s: keep every allocation 4-byte aligned */
    if (size <= limit) size = (size + 3u) & ~(size_t)3u;
    if (size > limit || vm->arena_used > limit - size) {
        set_fault(vm, LYN_FAULT_ARENA_EXHAUSTED, "arena exhausted");
        return NULL;
    }
    uint8_t *p = vm->arena + vm->arena_used;
    vm->arena_used += size;
    return p;
}

/* allocate an object of `size` payload bytes plus its header; returns the
   payload pointer, or NULL after setting a fault */
static uint8_t *obj_alloc(lyn_vm *vm, uint64_t size, uint32_t kind,
                          uint32_t elem_size, uint32_t count) {
    if (size > UINT32_MAX || size > (uint64_t)vm->arena_len ||
        size > (uint64_t)((size_t)-1 - LYN_OBJ_HDR_SIZE)) {
        set_fault(vm, LYN_FAULT_ARENA_EXHAUSTED, "arena exhausted");
        return NULL;
    }
    uint8_t *p = arena_alloc(vm, LYN_OBJ_HDR_SIZE + (size_t)size);
    if (!p) return NULL;
    lyn_obj_hdr h = { (uint32_t)size, elem_size, count, kind };
    vm_memcpy(p, &h, sizeof h);
    vm_memset(p + LYN_OBJ_HDR_SIZE, 0, (size_t)size);
    return p + LYN_OBJ_HDR_SIZE;
}
static const lyn_obj_hdr *obj_hdr(const lyn_val *v) {
    return (const lyn_obj_hdr *)(v->as.obj.ptr - LYN_OBJ_HDR_SIZE);
}
static lyn_val obj_value(uint8_t *payload) {
    lyn_val v = nil_value();
    v.tag = LYN_TAG_OBJ;
    v.as.obj.ptr = payload;
    return v;
}
static lyn_val int_value(lyn_tag tag, int32_t x) {
    lyn_val v = nil_value();
    v.tag = tag;
    v.as.i32 = x;
    return v;
}
static lyn_val bool_value(bool b) {
    lyn_val v = nil_value();
    v.tag = LYN_TAG_BOOL;
    v.as.b = b;
    return v;
}

size_t lyn_vm_size(void) { return sizeof(lyn_vm); }
int lyn_init(void *vm_storage, size_t vm_storage_len, void *metadata,
             size_t metadata_len, void *arena, size_t arena_len) {
    lyn_vm *vm;
    if (!vm_storage || vm_storage_len < sizeof(lyn_vm) || !metadata ||
        metadata_len == 0 || !arena || arena_len == 0 ||
        ((uintptr_t)vm_storage & 7u) != 0 || ((uintptr_t)metadata & 7u) != 0 ||
        ((uintptr_t)arena & 7u) != 0) return -1;
    vm = (lyn_vm *)vm_storage;
    vm_memset(vm, 0, sizeof *vm);
    vm->metadata = (uint8_t *)metadata;
    vm->metadata_len = metadata_len;
    vm->arena = (uint8_t *)arena;
    vm->arena_len = arena_len;
    vm->mem_soft = arena_len;
    vm->mem_max = arena_len;
    vm->instr_budget = 1000000;
    return 0;
}
void lyn_set_output(lyn_vm *vm, lyn_write_fn write_fn, void *context) {
    vm->write_fn = write_fn; vm->write_context = context;
}

void lyn_set_budget(lyn_vm *vm, size_t s, size_t m, size_t i) {
    if (s > m) s = m;
    vm->mem_soft = s; vm->mem_max = m; vm->instr_budget = i;
}
void lyn_reset(lyn_vm *vm) {
    if (!vm) return;
    vm->sp = vm->locals_top = vm->fsp = 0;
    vm->arena_used = vm->arena_base;
    vm->has_fault = false; vm->instr_used = 0;
    vm->cur_fn = NULL;
}


/* ---- load-time verification (format version 3) -------------------------
   Level 1: every instruction is decoded, operands are checked against the
   function they refer to, and every jump lands on an instruction boundary.
   Level 2: the stack height is abstractly interpreted over the control flow
   graph; every path must agree on the height at each instruction, and no path
   may push past LYN_MAX_STACK or pop below zero.

   Sizes that depend on runtime values (element counts, field offsets) are
   not proven here: the object header check in the interpreter is the
   authority for those. The verifier only rejects operands that could never
   be valid for any object the arena can hold. */

static uint32_t op_encoded_len(uint8_t op) {
    switch (op) {
        case OP_HALT: case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV:
        case OP_REM: case OP_NEG: case OP_EQ: case OP_NE: case OP_LT:
        case OP_LE: case OP_GT: case OP_GE: case OP_RET: case OP_PRINT_I32:
        case OP_PRINT_STR: case OP_DUP: case OP_POP: case OP_NOT:
            return 1;
        case OP_FMUL: case OP_FDIV: case OP_CONVERT: case OP_RETAG: case OP_FAULT:
            return 2;
        case OP_LOAD: case OP_STORE: case OP_GLOAD: case OP_GSTORE:
            return 3;
        case OP_CONST: case OP_JMP: case OP_JZ: case OP_NEW_STRUCT: case OP_COPY_OBJ:
        case OP_SLICE_GET_32: case OP_CHECK_RANGE: case OP_FIELD_GET_OBJ:
            return 5;
        case OP_CALL: case OP_FMT: case OP_CALL_HOST: case OP_PRINT_FMT:
            return 6;
        case OP_STRBUF: case OP_FIELD_GET_32: case OP_FIELD_SET_32: case OP_ARR_NEW:
        case OP_ARR_LIT: case OP_ARR_GET_32: case OP_ARR_SET_32: case OP_SLICE_MAKE:
        case OP_FIELD_SET_OBJ:
            return 9;
        default:
            return 0;
    }
}

static void vfail(lyn_vm *vm, const lyn_func *fn, uint32_t pc, const char *what) {
    set_verify_fault(vm, LYN_FAULT_INVALID_BYTECODE, fn->name, pc, what);
}

static int verify_function(lyn_vm *vm, uint32_t fi) {
    const lyn_func *fn = &vm->funcs[fi];
    const uint8_t *code = fn->code;
    uint32_t clen = fn->code_len;
    uint64_t max_obj = vm->arena_len ? (uint64_t)vm->arena_len : (uint64_t)1 << 24;
    if (max_obj < LYN_OBJ_HDR_SIZE) max_obj = LYN_OBJ_HDR_SIZE;

    size_t meta_mark = vm->metadata_used;
    uint8_t *start = (uint8_t *)meta_array_alloc(vm, clen ? clen : 1, sizeof(uint8_t));
    int32_t *height = (int32_t *)meta_array_alloc(vm, clen ? clen : 1, sizeof(int32_t));
    uint32_t *work = (uint32_t *)meta_array_alloc(vm, clen ? clen : 1, sizeof(uint32_t));
    int rc = -1;
    if (!start || !height || !work) {
        set_fault(vm, LYN_FAULT_INVALID_BYTECODE, "verify: out of memory");
        goto out;
    }
    if (clen == 0) { vfail(vm, fn, 0, "empty function"); goto out; }

    /* pass 1: decode, and check every operand that names a function-local
       thing (constant, local, callee, width, size) */
    uint32_t pc = 0;
    while (pc < clen) {
        start[pc] = 1;
        uint8_t op = code[pc];
        uint32_t ilen = op_encoded_len(op);
        uint32_t q = pc + 1;
        if (ilen == 0) { vfail(vm, fn, pc, "unknown opcode"); goto out; }
        if (pc + ilen > clen) { vfail(vm, fn, pc, "instruction runs past the end of the code"); goto out; }
        switch (op) {
            case OP_CONST: {
                uint32_t idx = rd32(code, &q);
                if (idx >= fn->num_consts) { vfail(vm, fn, pc, "const index out of range"); goto out; }
                break;
            }
            case OP_LOAD: case OP_STORE: {
                uint16_t slot = rd16(code, &q);
                if (slot >= fn->num_locals) { vfail(vm, fn, pc, "local slot out of range"); goto out; }
                break;
            }
            case OP_CALL: {
                uint32_t fidx = rd32(code, &q);
                uint8_t argc = rd8(code, &q);
                if (fidx >= vm->num_funcs) { vfail(vm, fn, pc, "call to unknown function"); goto out; }
                if (argc > 16) { vfail(vm, fn, pc, "call arity above 16"); goto out; }
                if (argc > vm->funcs[fidx].num_locals) { vfail(vm, fn, pc, "call arity exceeds callee locals"); goto out; }
                break;
            }
            case OP_CALL_HOST: {
                uint32_t cidx = rd32(code, &q);
                uint8_t argc = rd8(code, &q);
                if (cidx >= fn->num_consts) { vfail(vm, fn, pc, "host name index out of range"); goto out; }
                if (fn->consts[cidx].tag != 2) { vfail(vm, fn, pc, "host name is not a string"); goto out; }
                if (argc > 16) { vfail(vm, fn, pc, "host call arity above 16"); goto out; }
                break;
            }
            case OP_FIELD_GET_32: case OP_FIELD_SET_32: {
                uint32_t off = rd32(code, &q);
                uint32_t w = rd32(code, &q);
                if (w != 1 && w != 2 && w != 4) { vfail(vm, fn, pc, "bad field width"); goto out; }
                if ((uint64_t)off + w > max_obj) { vfail(vm, fn, pc, "field offset out of range"); goto out; }
                break;
            }
            case OP_ARR_NEW: case OP_ARR_LIT: case OP_ARR_GET_32: case OP_ARR_SET_32: {
                uint32_t es = rd32(code, &q);
                uint32_t n = rd32(code, &q);
                if (es != 1 && es != 2 && es != 4) { vfail(vm, fn, pc, "bad element size"); goto out; }
                if ((uint64_t)es * n > max_obj) { vfail(vm, fn, pc, "array size out of range"); goto out; }
                break;
            }
            case OP_SLICE_MAKE: {
                uint32_t n = rd32(code, &q);
                uint32_t es = rd32(code, &q);
                if (es != 1 && es != 2 && es != 4) { vfail(vm, fn, pc, "bad element size"); goto out; }
                if ((uint64_t)es * n > max_obj) { vfail(vm, fn, pc, "array size out of range"); goto out; }
                break;
            }
            case OP_SLICE_GET_32: case OP_CHECK_RANGE: {
                uint32_t w = rd32(code, &q);
                if (w != 1 && w != 2 && w != 4) { vfail(vm, fn, pc, "bad width"); goto out; }
                break;
            }
            case OP_FIELD_GET_OBJ: {
                uint32_t off = rd32(code, &q);
                if (off % 4u != 0 || (uint64_t)off + LYN_OBJ_HDR_SIZE > max_obj) {
                    vfail(vm, fn, pc, "field offset out of range"); goto out;
                }
                break;
            }
            case OP_FIELD_SET_OBJ: {
                uint32_t off = rd32(code, &q);
                uint32_t sz = rd32(code, &q);
                if (off % 4u != 0 || (uint64_t)off + LYN_OBJ_HDR_SIZE + (uint64_t)sz > max_obj) {
                    vfail(vm, fn, pc, "composite field out of range"); goto out;
                }
                break;
            }
            case OP_NEW_STRUCT: case OP_COPY_OBJ: {
                uint32_t sz = rd32(code, &q);
                if ((uint64_t)sz > max_obj) { vfail(vm, fn, pc, "object size out of range"); goto out; }
                break;
            }
            case OP_FAULT: {
                uint8_t k = rd8(code, &q);
                if (k > LYN_FAULT_NO_ARM) { vfail(vm, fn, pc, "bad fault kind"); goto out; }
                break;
            }
            case OP_GLOAD: case OP_GSTORE: {
                uint16_t slot = rd16(code, &q);
                if (slot >= LYN_MAX_GLOBALS) { vfail(vm, fn, pc, "global slot out of range"); goto out; }
                break;
            }
            case OP_FMUL: case OP_FDIV: {
                uint8_t fr = rd8(code, &q);
                if (fr != 8 && fr != 16) { vfail(vm, fn, pc, "bad fixed-point scale"); goto out; }
                break;
            }
            case OP_CONVERT: {
                if (rd8(code, &q) > LYN_KIND_FIXED32) { vfail(vm, fn, pc, "bad conversion"); goto out; }
                break;
            }
            case OP_RETAG: {
                uint8_t k = rd8(code, &q);
                if (k < LYN_KIND_FIXED || k > LYN_KIND_BOOL) { vfail(vm, fn, pc, "bad retag kind"); goto out; }
                break;
            }
            case OP_STRBUF: {
                uint32_t cidx = rd32(code, &q);
                uint32_t target = rd32(code, &q);
                if (cidx >= fn->num_consts) { vfail(vm, fn, pc, "string index out of range"); goto out; }
                if (fn->consts[cidx].tag != 2) { vfail(vm, fn, pc, "strbuf is not a string constant"); goto out; }
                if (fn->consts[cidx].as.str.len > target) { vfail(vm, fn, pc, "string longer than its target buffer"); goto out; }
                if ((uint64_t)target > max_obj) { vfail(vm, fn, pc, "string buffer size out of range"); goto out; }
                break;
            }
            case OP_FMT: case OP_PRINT_FMT: {
                uint32_t cidx = rd32(code, &q);
                uint8_t argc = rd8(code, &q);
                if (cidx >= fn->num_consts) { vfail(vm, fn, pc, "format template index out of range"); goto out; }
                if (fn->consts[cidx].tag != 2) { vfail(vm, fn, pc, "format template is not a string"); goto out; }
                if (argc > 16) { vfail(vm, fn, pc, "fmt arity above 16"); goto out; }
                break;
            }
            default: break;  /* jump targets are checked in pass 2 */
        }
        pc += ilen;
    }

    /* pass 2: stack height over the control flow graph */
    for (uint32_t i = 0; i < clen; i++) height[i] = -1;
    uint32_t wtop = 0;
    height[0] = 0;
    work[wtop++] = 0;
    while (wtop > 0) {
        pc = work[--wtop];
        int32_t h = height[pc];
        uint8_t op = code[pc];
        uint32_t q = pc + 1;
        uint32_t ilen = op_encoded_len(op);
        int pops = 0, pushes = 0, term = 0;
        int32_t target = -1;

        switch (op) {
            case OP_HALT: case OP_RET: case OP_FAULT:
                term = 1; break;
            case OP_CONST: case OP_LOAD: case OP_NEW_STRUCT: case OP_ARR_NEW:
            case OP_GLOAD: case OP_STRBUF:
                pushes = 1; break;
            case OP_STORE: case OP_PRINT_I32: case OP_PRINT_STR: case OP_POP:
            case OP_GSTORE:
                pops = 1; break;
            case OP_DUP:
                pops = 1; pushes = 2; break;
            case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_REM:
            case OP_EQ: case OP_NE: case OP_LT: case OP_LE: case OP_GT: case OP_GE:
            case OP_FMUL: case OP_FDIV:
                pops = 2; pushes = 1; break;
            case OP_NEG: case OP_COPY_OBJ: case OP_FIELD_GET_32: case OP_CHECK_RANGE:
            case OP_NOT: case OP_CONVERT: case OP_RETAG: case OP_FIELD_GET_OBJ:
                pops = 1; pushes = 1; break;
            case OP_ARR_GET_32: case OP_SLICE_GET_32:
                pops = 2; pushes = 1; break;
            case OP_FMT: {
                (void)rd32(code, &q);
                uint8_t argc = rd8(code, &q);
                pops = (int)argc + 1; pushes = 1; break;
            }
            case OP_PRINT_FMT: {
                (void)rd32(code, &q);
                uint8_t argc = rd8(code, &q);
                pops = (int)argc; break;
            }
            case OP_FIELD_SET_32: case OP_FIELD_SET_OBJ:
                pops = 2; break;
            case OP_ARR_SET_32:
                pops = 3; break;
            case OP_SLICE_MAKE:
                pops = 3; pushes = 1; break;
            case OP_ARR_LIT: {
                (void)rd32(code, &q);
                uint32_t n = rd32(code, &q);
                if (n > LYN_MAX_STACK) { vfail(vm, fn, pc, "array literal longer than the stack"); goto out; }
                pops = (int)n; pushes = 1; break;
            }
            case OP_JMP: case OP_JZ: {
                int32_t off = (int32_t)rd32(code, &q);
                int64_t t = (int64_t)(pc + 5) + off;
                if (t < 0 || t >= (int64_t)clen || !start[(uint32_t)t]) {
                    vfail(vm, fn, pc, "jump target is not an instruction boundary"); goto out;
                }
                target = (int32_t)t;
                if (op == OP_JMP) term = 1; else pops = 1;
                break;
            }
            case OP_CALL: {
                (void)rd32(code, &q);
                pops = (int)rd8(code, &q); pushes = 1; break;
            }
            case OP_CALL_HOST: {
                (void)rd32(code, &q);
                pops = (int)rd8(code, &q); pushes = 1; break;
            }
            default:
                vfail(vm, fn, pc, "unknown opcode"); goto out;
        }

        if (h < pops) { vfail(vm, fn, pc, "stack underflow"); goto out; }
        int64_t nh = (int64_t)h - pops + pushes;
        if (nh > LYN_MAX_STACK) { vfail(vm, fn, pc, "stack overflow"); goto out; }

        /* merge a height into the state of an instruction */
        if (target >= 0) {
            if (height[target] < 0) { height[target] = (int32_t)nh; work[wtop++] = (uint32_t)target; }
            else if (height[target] != nh) { vfail(vm, fn, pc, "inconsistent stack depth at a join point"); goto out; }
        }
        if (!term) {
            uint32_t next = pc + ilen;
            if (next >= clen) { vfail(vm, fn, pc, "control falls off the end of the code"); goto out; }
            if (height[next] < 0) { height[next] = (int32_t)nh; work[wtop++] = next; }
            else if (height[next] != nh) { vfail(vm, fn, pc, "inconsistent stack depth at a join point"); goto out; }
        }
    }
    rc = 0;
out:
    vm->metadata_used = meta_mark;
    return rc;
}

int lyn_load(lyn_vm *vm, const uint8_t *bc, size_t len) {
    if (!vm || !bc) return -1;
    if (vm->funcs) { set_fault(vm, LYN_FAULT_INVALID_BYTECODE, "module already loaded"); return -1; }
    if (len < 12 || vm_memcmp(bc, "LYNB", 4) != 0) {
        set_fault(vm, LYN_FAULT_INVALID_BYTECODE, "bad magic"); return -1;
    }
    if (bc[4] != LYN_BYTECODE_VERSION) {
        set_fault(vm, LYN_FAULT_INVALID_BYTECODE, "unsupported bytecode version (recompile with this lync)");
        return -1;
    }
    uint32_t p = 8;
    uint32_t nfuncs = 0;
    if (ld32(bc, &p, len, &nfuncs) != 0 || nfuncs > (uint32_t)(len / 8)) {
        set_fault(vm, LYN_FAULT_INVALID_BYTECODE, "bad function count"); return -1;
    }
    vm->num_funcs = nfuncs;
    vm->funcs = (lyn_func *)meta_array_alloc(vm, nfuncs ? nfuncs : 1, sizeof(lyn_func));
    if (!vm->funcs) { set_fault(vm, LYN_FAULT_INVALID_BYTECODE, "oom"); return -1; }
    for (uint32_t f = 0; f < nfuncs; f++) {
        uint32_t nlen = 0;
        if (ld32(bc, &p, len, &nlen) != 0 || nlen > len - (size_t)p) goto bad;
        size_t name_size;
        if (size_add((size_t)nlen, 1, &name_size) != 0) goto bad;
        vm->funcs[f].name = (char *)meta_alloc(vm, name_size);
        if (!vm->funcs[f].name) goto bad;
        vm_memcpy(vm->funcs[f].name, bc + p, nlen);
        vm->funcs[f].name[nlen] = 0; p += nlen;
        if (ld32(bc, &p, len, &vm->funcs[f].num_locals) != 0
                || vm->funcs[f].num_locals > LYN_MAX_LOCALS) goto bad;
        uint32_t nconsts = 0;
        if (ld32(bc, &p, len, &nconsts) != 0 || nconsts > len) goto bad;
        vm->funcs[f].num_consts = nconsts;
        vm->funcs[f].consts = (lyn_const *)meta_array_alloc(vm, nconsts ? nconsts : 1, sizeof(lyn_const));
        if (!vm->funcs[f].consts) goto bad;
        for (uint32_t c = 0; c < nconsts; c++) {
            uint8_t tag = 0;
            if (ld8(bc, &p, len, &tag) != 0) goto bad;
            vm->funcs[f].consts[c].tag = tag;
            switch (tag) {
                case 0: {
                    uint32_t u = 0;
                    if (ld32(bc, &p, len, &u) != 0) goto bad;
                    vm->funcs[f].consts[c].as.i32 = (int32_t)u; break;
                }
                case 1: {
                    uint32_t u = 0;
                    if (ld32(bc, &p, len, &u) != 0) goto bad;
                    vm->funcs[f].consts[c].as.fixed = (int32_t)u; break;
                }
                case 2: {
                    uint32_t sl = 0;
                    if (ld32(bc, &p, len, &sl) != 0 || sl > len - (size_t)p) goto bad;
                    uint8_t *sb = (uint8_t *)meta_alloc(vm, sl ? sl : 1);
                    if (!sb) goto bad;
                    vm_memcpy(sb, bc + p, sl); p += sl;
                    vm->funcs[f].consts[c].as.str.ptr = sb;
                    vm->funcs[f].consts[c].as.str.len = sl;
                    break;
                }
                case 3: {
                    uint8_t b = 0;
                    if (ld8(bc, &p, len, &b) != 0) goto bad;
                    vm->funcs[f].consts[c].as.b = b != 0; break;
                }
                case 4: {
                    uint32_t u = 0;
                    if (ld32(bc, &p, len, &u) != 0) goto bad;
                    vm->funcs[f].consts[c].as.fixed = (int32_t)u; break;
                }
                default: goto bad;
            }
        }
        uint32_t clen = 0;
        if (ld32(bc, &p, len, &clen) != 0 || clen > len - (size_t)p) goto bad;
        vm->funcs[f].code_len = clen;
        /* 4 zero bytes of padding so an operand read never leaves the buffer */
        size_t code_size;
        if (size_add((size_t)clen, 4, &code_size) != 0) goto bad;
        vm->funcs[f].code = (uint8_t *)meta_alloc(vm, code_size);
        if (!vm->funcs[f].code) goto bad;
        vm_memset(vm->funcs[f].code, 0, code_size);
        vm_memcpy(vm->funcs[f].code, bc + p, clen); p += clen;
        uint32_t nlines = 0;
        if (ld32(bc, &p, len, &nlines) != 0) goto bad;
        if (nlines > clen + 1 || (size_t)nlines > (len - (size_t)p) / 8) goto bad;
        vm->funcs[f].num_lines = nlines;
        vm->funcs[f].lines = (lyn_line *)meta_array_alloc(vm, nlines ? nlines : 1, sizeof(lyn_line));
        if (!vm->funcs[f].lines) goto bad;
        for (uint32_t l = 0; l < nlines; l++) {
            uint32_t lpc = 0, lno = 0;
            if (ld32(bc, &p, len, &lpc) != 0 || ld32(bc, &p, len, &lno) != 0) goto bad;
            if (lpc > clen) goto bad;
            if (l > 0 && lpc < vm->funcs[f].lines[l - 1].pc) goto bad;
            vm->funcs[f].lines[l].pc = lpc;
            vm->funcs[f].lines[l].line = lno;
        }
    }
    for (uint32_t f = 0; f < vm->num_funcs; f++)
        if (verify_function(vm, f) != 0) return -1;
    /* run the static initialiser, if the module has one, and keep what it
       allocated in the arena alive for every later call */
    for (uint32_t f = 0; f < vm->num_funcs; f++) {
        if (!vm_streq(vm->funcs[f].name, "__init")) continue;
        if (lyn_call(vm, "__init", NULL, 0, NULL) != 0) return -1;
        vm->arena_base = vm->arena_used;
        break;
    }
    return 0;
bad:
    set_fault(vm, LYN_FAULT_INVALID_BYTECODE, "truncated bytecode or metadata storage exhausted");
    return -1;
}

int lyn_register_host(lyn_vm *vm, const char *name, lyn_host_fn fn) {
    size_t n;
    int i;
    if (!vm || !name || !fn || vm->num_hosts >= LYN_MAX_HOSTS) return -1;
    n = vm_strlen(name);
    if (n == 0 || n > 63) return -1;
    for (i = 0; i < vm->num_hosts; ++i)
        if (vm_streq(vm->hosts[i].name, name)) return -1;
    vm_memcpy(vm->hosts[vm->num_hosts].name, name, n);
    vm->hosts[vm->num_hosts].name[n] = 0;
    vm->hosts[vm->num_hosts].fn = fn;
    vm->num_hosts++;
    return 0;
}
const lyn_fault *lyn_last_fault(lyn_vm *vm) {
    return vm->has_fault ? &vm->fault : NULL;
}
uint32_t lyn_function_count(const lyn_vm *vm) { return vm->num_funcs; }
const char *lyn_function_name(const lyn_vm *vm, uint32_t i) {
    return i < vm->num_funcs ? vm->funcs[i].name : NULL;
}
void lyn_set_budget_simple(lyn_vm *vm, size_t mem, size_t instrs) {
    lyn_set_budget(vm, mem, mem, instrs);
}

static void push(lyn_vm *vm, lyn_val v) {
    if (vm->sp >= LYN_MAX_STACK) { set_fault(vm, LYN_FAULT_STACK_OVERFLOW, "stack"); return; }
    vm->stack[vm->sp++] = v;
}
static lyn_val pop(lyn_vm *vm) {
    if (vm->sp <= 0) { set_fault(vm, LYN_FAULT_STACK_UNDERFLOW, "underflow"); return nil_value(); }
    return vm->stack[--vm->sp];
}
/* the three numeric representations that share +, - and comparisons (fixed
   and fixed32 are scaled integers; only * and / need the scale) */
static bool numeric(const lyn_val *v) {
    return v->tag == LYN_TAG_I32 || v->tag == LYN_TAG_FIXED || v->tag == LYN_TAG_FIXED32;
}

/* a value that may be stored in `width` bytes of a struct or array */
static int store_scalar(lyn_vm *vm, uint8_t *dst, const lyn_val *v, uint32_t width) {
    uint32_t raw;
    if (v->tag == LYN_TAG_BOOL && width == 1) {
        raw = v->as.b ? 1u : 0u;
    } else if (numeric(v)) {
        if (width < 4 && (v->as.i32 < 0 || v->as.i32 >= ((int32_t)1 << (8 * width)))) {
            set_fault(vm, LYN_FAULT_INT_OVERFLOW, "value out of range"); return -1;
        }
        raw = (uint32_t)v->as.i32;
    } else {
        set_fault(vm, LYN_FAULT_TYPE_MISMATCH, "store"); return -1;
    }
    vm_memcpy(dst, &raw, width);
    return 0;
}

static lyn_val load_scalar(const uint8_t *src, uint32_t width) {
    uint32_t raw = 0;
    vm_memcpy(&raw, src, width);
    return int_value(LYN_TAG_I32, (int32_t)raw);
}

static int fraction_bits(lyn_tag tag) {
    return tag == LYN_TAG_FIXED ? 16 : tag == LYN_TAG_FIXED32 ? 8 : 0;
}

/* true when `inner` at `offset` is a whole object inside struct `outer` */
static bool nested_fits(const lyn_obj_hdr *outer, uint32_t offset) {
    return outer->kind == LYN_OBJ_STRUCT && offset <= outer->size &&
           outer->size - offset >= LYN_OBJ_HDR_SIZE;
}

/* copy argc values off the stack, in the order they were pushed */
static void pop_args(lyn_vm *vm, lyn_val *args, uint32_t argc) {
    while (argc > 0) args[--argc] = pop(vm);
}

static lyn_host_fn find_host(const lyn_vm *vm, const uint8_t *name, uint32_t len) {
    for (int i = 0; i < vm->num_hosts; i++) {
        const char *h = vm->hosts[i].name;
        uint32_t k = 0;
        while (k < len && h[k] && (uint8_t)h[k] == name[k]) k++;
        if (k == len && h[k] == 0) return vm->hosts[i].fn;
    }
    return NULL;
}

/* Format args into dst[0..cap] according to template t[0..tlen]. Returns the
   number of bytes written, or -1 with *fault set to a short message. `{{` and
   `}}` produce a literal brace. Shared by OP_FMT and OP_PRINT_FMT. */
static int fmt_run(uint8_t *dst, uint32_t cap, const uint8_t *t, uint32_t tlen,
                   const lyn_val *args, int argc, const char **fault) {
    uint32_t n = 0;
    int ai = 0;
    for (uint32_t i = 0; i < tlen; ) {
        char ch = (char)t[i];
        if (ch == '{' && i + 1 < tlen && t[i + 1] == '{') {
            if (n >= cap) { *fault = "fmt overflow"; return -1; }
            dst[n++] = '{'; i += 2; continue;
        }
        if (ch == '}' && i + 1 < tlen && t[i + 1] == '}') {
            if (n >= cap) { *fault = "fmt overflow"; return -1; }
            dst[n++] = '}'; i += 2; continue;
        }
        if (ch != '{') {
            if (n >= cap) { *fault = "fmt overflow"; return -1; }
            dst[n++] = (uint8_t)ch; i++; continue;
        }
        if (i + 2 >= tlen || t[i + 2] != '}') { *fault = "bad format specifier"; return -1; }
        char spec = (char)t[i + 1];
        i += 3;
        if (ai >= argc) { *fault = "fmt: too few arguments"; return -1; }
        const lyn_val *a = &args[ai++];
        char tmp[32];
        int tn = 0;
        if (spec == 's') {
            const uint8_t *sp = NULL; uint32_t sl = 0;
            if (a->tag == LYN_TAG_SLICE && a->as.slice.elem_size == 1) {
                sp = a->as.slice.ptr; sl = a->as.slice.len;
            } else if (a->tag == LYN_TAG_OBJ) {
                const lyn_obj_hdr *h = obj_hdr(a);
                if (h->kind == LYN_OBJ_ARRAY && h->elem_size == 1) { sp = a->as.obj.ptr; sl = h->count; }
            } else if (a->tag == LYN_TAG_STR) {
                sp = a->as.str.ptr; sl = a->as.str.len;
            }
            if (!sp) { *fault = "fmt: {s} needs a byte array or slice"; return -1; }
            if (n + sl > cap) { *fault = "fmt overflow"; return -1; }
            if (sl) vm_memcpy(dst + n, sp, sl);
            n += sl;
            continue;
        } else if (spec == 'd') {
            if (a->tag != LYN_TAG_I32) { *fault = "fmt: {d} needs an integer"; return -1; }
            tn = format_i32(tmp, sizeof tmp, a->as.i32);
        } else if (spec == 'b') {
            if (a->tag != LYN_TAG_BOOL) { *fault = "fmt: {b} needs a bool"; return -1; }
            if (a->as.b) { vm_memcpy(tmp, "true", 4); tn = 4; } else { vm_memcpy(tmp, "false", 5); tn = 5; }
        } else if (spec == 'f') {
            int frac;
            if (a->tag == LYN_TAG_FIXED) frac = 16;
            else if (a->tag == LYN_TAG_FIXED32) frac = 8;
            else { *fault = "fmt: {f} needs a fixed value"; return -1; }
            int64_t v = a->as.i32;
            const char *sign = v < 0 ? "-" : "";
            if (v < 0) v = -v;
            int64_t ip = v >> frac;
            int64_t rem = v & (((int64_t)1 << frac) - 1);
            int64_t thousandths = (rem * 1000 + (((int64_t)1 << (frac - 1)))) >> frac;
            if (thousandths >= 1000) { ip++; thousandths -= 1000; }
            char fr[4];
            fr[0] = (char)('0' + (thousandths / 100) % 10);
            fr[1] = (char)('0' + (thousandths / 10) % 10);
            fr[2] = (char)('0' + thousandths % 10);
            int fl = 3;
            while (fl > 1 && fr[fl - 1] == '0') fl--;
            tn = 0;
            if (sign[0]) tmp[tn++] = '-';
            { size_t pos = (size_t)tn;
              if (append_u32(tmp, sizeof tmp, &pos, (uint32_t)ip) != 0) { *fault = "fmt overflow"; return -1; }
              tn = (int)pos; }
            if ((size_t)tn + 1u + (size_t)fl > sizeof tmp) { *fault = "fmt overflow"; return -1; }
            tmp[tn++] = '.';
            for (int k = 0; k < fl; k++) tmp[tn++] = fr[k];
        } else { *fault = "bad format specifier"; return -1; }
        if (n + (uint32_t)tn > cap) { *fault = "fmt overflow"; return -1; }
        vm_memcpy(dst + n, tmp, (size_t)tn);
        n += (uint32_t)tn;
    }
    return (int)n;
}

/* room for one formatted line in OP_PRINT_FMT */
#define LYN_PRINT_FMT_MAX 256

static void vm_exec(lyn_vm *vm) {
    while (!vm->has_fault && vm->fsp > 0) {
        if (vm->instr_used >= vm->instr_budget) {
            set_fault(vm, LYN_FAULT_BUDGET_EXHAUSTED, "instruction budget"); break;
        }
        vm->instr_used++;

        lyn_frame *frame = &vm->frames[vm->fsp - 1];
        lyn_func  *fn    = &vm->funcs[frame->func_idx];
        uint32_t ip = frame->ip;
        const uint8_t *code = fn->code;

        /* The verifier has already proved that ip stays inside the code and
           that every constant, slot, width and callee operand is valid. */
        vm->cur_fn = fn;
        vm->cur_pc = ip;
        uint8_t op = code[ip++];

        switch (op) {
            case OP_HALT: { vm->fsp = 0; continue; }
            case OP_CONST: {
                const lyn_const *c = &fn->consts[rd32(code, &ip)];
                lyn_val v = nil_value();
                if (c->tag == 0) { v.tag = LYN_TAG_I32; v.as.i32 = c->as.i32; }
                else if (c->tag == 1) { v.tag = LYN_TAG_FIXED; v.as.fixed = c->as.fixed; }
                else if (c->tag == 4) { v.tag = LYN_TAG_FIXED32; v.as.fixed32 = c->as.fixed; }
                else if (c->tag == 2) { v.tag = LYN_TAG_STR; v.as.str.ptr = c->as.str.ptr; v.as.str.len = c->as.str.len; }
                else if (c->tag == 3) { v.tag = LYN_TAG_BOOL; v.as.b = c->as.b; }
                push(vm, v); break;
            }
            case OP_LOAD: {
                uint16_t s = rd16(code, &ip);
                push(vm, vm->locals[frame->locals_base + s]); break;
            }
            case OP_STORE: {
                uint16_t s = rd16(code, &ip);
                vm->locals[frame->locals_base + s] = pop(vm); break;
            }
            case OP_POP: {
                pop(vm); break;
            }
            case OP_GLOAD: {
                push(vm, vm->globals[rd16(code, &ip)]); break;
            }
            case OP_GSTORE: {
                uint16_t g = rd16(code, &ip);
                lyn_val v = pop(vm);
                lyn_val *dst = &vm->globals[g];
                /* The arena is rewound between calls, so a composite global
                   must stay in the storage __init gave it: copy into it. */
                if (v.tag == LYN_TAG_OBJ && dst->tag == LYN_TAG_OBJ &&
                    dst->as.obj.ptr < vm->arena + vm->arena_base) {
                    const lyn_obj_hdr *from = obj_hdr(&v), *to = obj_hdr(dst);
                    if (from->size != to->size || from->kind != to->kind) {
                        set_fault(vm, LYN_FAULT_BAD_STRUCT, "global shape"); break;
                    }
                    if (v.as.obj.ptr != dst->as.obj.ptr)
                        vm_memcpy(dst->as.obj.ptr, v.as.obj.ptr, to->size);
                } else {
                    *dst = v;
                }
                break;
            }
            case OP_DUP: {
                if (vm->sp <= 0) { set_fault(vm, LYN_FAULT_STACK_UNDERFLOW, "dup"); break; }
                push(vm, vm->stack[vm->sp - 1]); break;
            }
            case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_REM: {
                lyn_val b = pop(vm), a = pop(vm);
                if (!numeric(&a) || a.tag != b.tag) {
                    set_fault(vm, LYN_FAULT_TYPE_MISMATCH, "arith"); break;
                }
                if (a.tag != LYN_TAG_I32 && op != OP_ADD && op != OP_SUB) {
                    set_fault(vm, LYN_FAULT_TYPE_MISMATCH, "arith"); break;
                }
                int32_t r = 0;
                if (op == OP_ADD || op == OP_SUB || op == OP_MUL) {
                    int64_t wide = op == OP_ADD ? (int64_t)a.as.i32 + b.as.i32
                                  : op == OP_SUB ? (int64_t)a.as.i32 - b.as.i32
                                                 : (int64_t)a.as.i32 * b.as.i32;
                    if (wide < INT32_MIN || wide > INT32_MAX) {
                        set_fault(vm, LYN_FAULT_INT_OVERFLOW,
                                  op == OP_ADD ? "add" : op == OP_SUB ? "sub" : "mul");
                        break;
                    }
                    r = (int32_t)wide;
                }
                else if (op == OP_DIV) {
                    if (b.as.i32 == 0) { set_fault(vm, LYN_FAULT_DIV_BY_ZERO, "div"); break; }
                    if (a.as.i32 == INT32_MIN && b.as.i32 == -1) { set_fault(vm, LYN_FAULT_INT_OVERFLOW, "div"); break; }
                    r = a.as.i32 / b.as.i32;
                } else if (op == OP_REM) {
                    if (b.as.i32 == 0) { set_fault(vm, LYN_FAULT_DIV_BY_ZERO, "rem"); break; }
                    if (a.as.i32 == INT32_MIN && b.as.i32 == -1) r = 0;
                    else r = a.as.i32 % b.as.i32;
                }
                push(vm, int_value(a.tag, r)); break;
            }
            case OP_NEG: {
                lyn_val a = pop(vm);
                if (!numeric(&a)) { set_fault(vm, LYN_FAULT_TYPE_MISMATCH, "neg"); break; }
                if (a.as.i32 == INT32_MIN) { set_fault(vm, LYN_FAULT_INT_OVERFLOW, "neg"); break; }
                push(vm, int_value(a.tag, -a.as.i32)); break;
            }
            case OP_NOT: {
                lyn_val a = pop(vm);
                if (a.tag != LYN_TAG_BOOL) { set_fault(vm, LYN_FAULT_TYPE_MISMATCH, "not"); break; }
                push(vm, bool_value(!a.as.b)); break;
            }
            case OP_CONVERT: {
                uint8_t k = rd8(code, &ip);
                lyn_val a = pop(vm);
                if (!numeric(&a)) { set_fault(vm, LYN_FAULT_TYPE_MISMATCH, "convert"); break; }
                lyn_tag to = k == LYN_KIND_FIXED ? LYN_TAG_FIXED
                           : k == LYN_KIND_FIXED32 ? LYN_TAG_FIXED32 : LYN_TAG_I32;
                int shift = fraction_bits(to) - fraction_bits(a.tag);
                int64_t r = a.as.i32;
                if (shift > 0) r *= (int64_t)1 << shift;
                else r /= (int64_t)1 << -shift;   /* rounds toward zero */
                if (r < INT32_MIN || r > INT32_MAX) { set_fault(vm, LYN_FAULT_INT_OVERFLOW, "convert"); break; }
                push(vm, int_value(to, (int32_t)r)); break;
            }
            case OP_RETAG: {
                uint8_t k = rd8(code, &ip);
                lyn_val a = pop(vm);
                if (a.tag != LYN_TAG_I32) { set_fault(vm, LYN_FAULT_TYPE_MISMATCH, "retag"); break; }
                if (k == LYN_KIND_BOOL) push(vm, bool_value(a.as.i32 != 0));
                else push(vm, int_value(k == LYN_KIND_FIXED ? LYN_TAG_FIXED : LYN_TAG_FIXED32, a.as.i32));
                break;
            }
            case OP_FMUL: case OP_FDIV: {
                uint8_t fr = rd8(code, &ip);
                lyn_val b = pop(vm), a = pop(vm);
                if (fraction_bits(a.tag) != fr || a.tag != b.tag) {
                    set_fault(vm, LYN_FAULT_TYPE_MISMATCH, "fixed arith"); break;
                }
                int64_t scale = (int64_t)1 << fr;
                int64_t r;
                if (op == OP_FMUL) {
                    r = ((int64_t)a.as.i32 * (int64_t)b.as.i32) / scale;
                } else {
                    if (b.as.i32 == 0) { set_fault(vm, LYN_FAULT_DIV_BY_ZERO, "fixed div"); break; }
                    r = ((int64_t)a.as.i32 * scale) / (int64_t)b.as.i32;
                }
                if (r < INT32_MIN || r > INT32_MAX) { set_fault(vm, LYN_FAULT_INT_OVERFLOW, "fixed arith"); break; }
                push(vm, int_value(a.tag, (int32_t)r)); break;
            }
            case OP_EQ: case OP_NE: case OP_LT: case OP_LE: case OP_GT: case OP_GE: {
                lyn_val b = pop(vm), a = pop(vm);
                if (!(numeric(&a) && numeric(&b) && a.tag == b.tag)
                        && !(a.tag == LYN_TAG_BOOL && b.tag == LYN_TAG_BOOL && (op == OP_EQ || op == OP_NE))) {
                    set_fault(vm, LYN_FAULT_TYPE_MISMATCH, "cmp"); break;
                }
                if (a.tag == LYN_TAG_BOOL) {
                    bool r = (op == OP_EQ) ? a.as.b == b.as.b : a.as.b != b.as.b;
                    push(vm, bool_value(r)); break;
                }
                bool r = false;
                if (op == OP_EQ) r = a.as.i32 == b.as.i32;
                else if (op == OP_NE) r = a.as.i32 != b.as.i32;
                else if (op == OP_LT) r = a.as.i32 <  b.as.i32;
                else if (op == OP_LE) r = a.as.i32 <= b.as.i32;
                else if (op == OP_GT) r = a.as.i32 >  b.as.i32;
                else if (op == OP_GE) r = a.as.i32 >= b.as.i32;
                push(vm, bool_value(r)); break;
            }
            case OP_JMP: { int32_t o = (int32_t)rd32(code, &ip); ip = (uint32_t)((int32_t)ip + o); break; }
            case OP_JZ: {
                int32_t o = (int32_t)rd32(code, &ip);
                lyn_val v = pop(vm);
                if (v.tag != LYN_TAG_BOOL) { set_fault(vm, LYN_FAULT_TYPE_MISMATCH, "condition"); break; }
                if (!v.as.b) ip = (uint32_t)((int32_t)ip + o);
                break;
            }
            case OP_CALL: {
                uint32_t fidx = rd32(code, &ip);
                uint8_t argc = rd8(code, &ip);
                if (vm->fsp >= LYN_MAX_FRAMES) { set_fault(vm, LYN_FAULT_STACK_OVERFLOW, "frames"); break; }
                if (vm->locals_top + vm->funcs[fidx].num_locals > LYN_MAX_LOCALS) {
                    set_fault(vm, LYN_FAULT_STACK_OVERFLOW, "locals"); break;
                }
                lyn_val args[16];
                pop_args(vm, args, argc);
                frame->ip = ip;
                lyn_frame *nf = &vm->frames[vm->fsp++];
                nf->ip = 0;
                nf->locals_base = vm->locals_top;
                nf->stack_base = vm->sp;
                nf->func_idx = fidx;
                for (int i = 0; i < argc; i++) vm->locals[vm->locals_top + i] = args[i];
                for (uint32_t i = argc; i < vm->funcs[fidx].num_locals; i++)
                    vm->locals[vm->locals_top + i] = nil_value();
                vm->locals_top += vm->funcs[fidx].num_locals;
                continue;
            }
            case OP_RET: {
                lyn_val result = nil_value();
                if (vm->sp > (int)frame->stack_base) result = pop(vm);
                vm->sp = frame->stack_base;
                vm->locals_top -= fn->num_locals;
                vm->fsp--;
                push(vm, result);   /* the outermost result is lyn_call's `out` */
                continue;
            }
            case OP_PRINT_I32: {
                lyn_val v = pop(vm);
                if (v.tag != LYN_TAG_I32) { set_fault(vm, LYN_FAULT_TYPE_MISMATCH, "print_i32"); break; }
                { char text[16]; int n = format_i32(text, sizeof text, v.as.i32);
                  if (n < 0 || !vm->write_fn || vm->write_fn(vm->write_context, (const uint8_t *)text, (size_t)n) != 0 ||
                      vm->write_fn(vm->write_context, (const uint8_t *)"\n", 1) != 0)
                      set_fault(vm, LYN_FAULT_HOST_ERROR, "output callback"); }
                break;
            }
            case OP_PRINT_STR: {
                lyn_val v = pop(vm);
                if (v.tag != LYN_TAG_STR) { set_fault(vm, LYN_FAULT_TYPE_MISMATCH, "print_str"); break; }
                if (!vm->write_fn || vm->write_fn(vm->write_context, v.as.str.ptr, v.as.str.len) != 0 ||
                    vm->write_fn(vm->write_context, (const uint8_t *)"\n", 1) != 0)
                    set_fault(vm, LYN_FAULT_HOST_ERROR, "output callback");
                break;
            }
            case OP_CALL_HOST: {
                const lyn_const *c = &fn->consts[rd32(code, &ip)];
                uint8_t argc = rd8(code, &ip);
                lyn_host_fn hfn = find_host(vm, c->as.str.ptr, c->as.str.len);
                if (!hfn) { set_fault_copy(vm, LYN_FAULT_NO_SUCH_HOST, c->as.str.ptr, c->as.str.len); break; }
                lyn_val args[16];
                pop_args(vm, args, argc);
                lyn_val out = nil_value();
                if (hfn(vm, args, argc, &out) != 0) {
                    set_fault_copy(vm, LYN_FAULT_HOST_ERROR, c->as.str.ptr, c->as.str.len); break;
                }
                push(vm, out);
                break;
            }
            case OP_FIELD_GET_OBJ: {
                uint32_t offset = rd32(code, &ip);
                lyn_val obj = pop(vm);
                if (obj.tag != LYN_TAG_OBJ) { set_fault(vm, LYN_FAULT_TYPE_MISMATCH, "field get"); break; }
                const lyn_obj_hdr *h = obj_hdr(&obj);
                if (!nested_fits(h, offset)) {
                    set_fault(vm, LYN_FAULT_BAD_STRUCT, "composite field out of range"); break;
                }
                /* a struct shares the arena with its parent: no copy on read */
                uint8_t *inner = obj.as.obj.ptr + offset + LYN_OBJ_HDR_SIZE;
                lyn_val out = obj_value(inner);
                if (obj_hdr(&out)->size > h->size - offset - LYN_OBJ_HDR_SIZE) {
                    set_fault(vm, LYN_FAULT_BAD_STRUCT, "composite field size"); break;
                }
                push(vm, out);
                break;
            }
            case OP_FIELD_SET_OBJ: {
                uint32_t offset = rd32(code, &ip);
                uint32_t size = rd32(code, &ip);
                lyn_val val = pop(vm);
                lyn_val obj = pop(vm);
                if (obj.tag != LYN_TAG_OBJ || val.tag != LYN_TAG_OBJ) {
                    set_fault(vm, LYN_FAULT_TYPE_MISMATCH, "composite field set"); break;
                }
                const lyn_obj_hdr *h = obj_hdr(&obj);
                if (h->kind != LYN_OBJ_STRUCT || offset > h->size
                        || h->size - offset < LYN_OBJ_HDR_SIZE + size) {
                    set_fault(vm, LYN_FAULT_BAD_STRUCT, "composite field out of range"); break;
                }
                const lyn_obj_hdr *vh = obj_hdr(&val);
                if (vh->size != size) {
                    set_fault(vm, LYN_FAULT_BAD_STRUCT, "composite field size"); break;
                }
                vm_memcpy(obj.as.obj.ptr + offset, vh, LYN_OBJ_HDR_SIZE + size);
                break;
            }
            case OP_NEW_STRUCT: {
                uint32_t size = rd32(code, &ip);
                uint8_t *p = obj_alloc(vm, size, LYN_OBJ_STRUCT, 0, 1);
                if (!p) break;
                push(vm, obj_value(p));
                break;
            }
            case OP_COPY_OBJ: {
                uint32_t size = rd32(code, &ip);
                lyn_val obj = pop(vm);
                if (obj.tag != LYN_TAG_OBJ) { set_fault(vm, LYN_FAULT_TYPE_MISMATCH, "copy obj"); break; }
                const lyn_obj_hdr *h = obj_hdr(&obj);
                if (size != h->size) { set_fault(vm, LYN_FAULT_BAD_STRUCT, "copy obj size"); break; }
                uint8_t *p = obj_alloc(vm, size, h->kind, h->elem_size, h->count);
                if (!p) break;
                vm_memcpy(p, obj.as.obj.ptr, size);
                push(vm, obj_value(p));
                break;
            }
            case OP_FIELD_GET_32: {
                uint32_t offset = rd32(code, &ip);
                uint32_t width = rd32(code, &ip);
                lyn_val obj = pop(vm);
                if (obj.tag != LYN_TAG_OBJ) { set_fault(vm, LYN_FAULT_TYPE_MISMATCH, "field get"); break; }
                const lyn_obj_hdr *h = obj_hdr(&obj);
                if (h->kind != LYN_OBJ_STRUCT || offset > h->size || width > h->size - offset) {
                    set_fault(vm, LYN_FAULT_BAD_STRUCT, "field out of range"); break;
                }
                push(vm, load_scalar(obj.as.obj.ptr + offset, width));
                break;
            }
            case OP_FIELD_SET_32: {
                uint32_t offset = rd32(code, &ip);
                uint32_t width = rd32(code, &ip);
                lyn_val val = pop(vm);
                lyn_val obj = pop(vm);
                if (obj.tag != LYN_TAG_OBJ) { set_fault(vm, LYN_FAULT_TYPE_MISMATCH, "field set"); break; }
                const lyn_obj_hdr *h = obj_hdr(&obj);
                if (h->kind != LYN_OBJ_STRUCT || offset > h->size || width > h->size - offset) {
                    set_fault(vm, LYN_FAULT_BAD_STRUCT, "field out of range"); break;
                }
                (void)store_scalar(vm, obj.as.obj.ptr + offset, &val, width);
                break;
            }
            case OP_CHECK_RANGE: {
                uint32_t width = rd32(code, &ip);
                lyn_val v = pop(vm);
                if (v.tag != LYN_TAG_I32) { set_fault(vm, LYN_FAULT_TYPE_MISMATCH, "range"); break; }
                int64_t x = v.as.i32;
                int64_t limit = width == 4 ? ((int64_t)1 << 32) : ((int64_t)1 << (8 * width));
                if (x < 0 || x >= limit) { set_fault(vm, LYN_FAULT_INT_OVERFLOW, "range"); break; }
                push(vm, v);
                break;
            }
            case OP_ARR_NEW: {
                uint32_t elem_size = rd32(code, &ip);
                uint32_t len = rd32(code, &ip);
                uint8_t *p = obj_alloc(vm, (uint64_t)elem_size * len, LYN_OBJ_ARRAY, elem_size, len);
                if (!p) break;
                push(vm, obj_value(p));
                break;
            }
            case OP_ARR_LIT: {
                uint32_t elem_size = rd32(code, &ip);
                uint32_t len = rd32(code, &ip);
                if (vm->sp < (int)len) { set_fault(vm, LYN_FAULT_STACK_UNDERFLOW, "arr lit"); break; }
                uint8_t *p = obj_alloc(vm, (uint64_t)elem_size * len, LYN_OBJ_ARRAY, elem_size, len);
                if (!p) break;
                for (uint32_t i = len; i-- > 0;) {
                    lyn_val v = pop(vm);
                    if (store_scalar(vm, p + (size_t)i * elem_size, &v, elem_size) != 0) break;
                }
                push(vm, obj_value(p));
                break;
            }
            case OP_ARR_GET_32: {
                uint32_t elem_size = rd32(code, &ip);
                uint32_t len = rd32(code, &ip);
                lyn_val idx = pop(vm);
                lyn_val arr = pop(vm);
                if (arr.tag != LYN_TAG_OBJ || idx.tag != LYN_TAG_I32) {
                    set_fault(vm, LYN_FAULT_TYPE_MISMATCH, "arr get"); break;
                }
                const lyn_obj_hdr *h = obj_hdr(&arr);
                if (h->kind != LYN_OBJ_ARRAY || h->elem_size != elem_size || h->count != len) {
                    set_fault(vm, LYN_FAULT_BAD_STRUCT, "array shape"); break;
                }
                int32_t i = idx.as.i32;
                if (i < 0 || (uint32_t)i >= h->count) { set_fault(vm, LYN_FAULT_OUT_OF_BOUNDS, "arr bounds"); break; }
                push(vm, load_scalar(arr.as.obj.ptr + (size_t)i * elem_size, elem_size));
                break;
            }
            case OP_ARR_SET_32: {
                uint32_t elem_size = rd32(code, &ip);
                uint32_t len = rd32(code, &ip);
                lyn_val val = pop(vm);
                lyn_val idx = pop(vm);
                lyn_val arr = pop(vm);
                if (arr.tag != LYN_TAG_OBJ || idx.tag != LYN_TAG_I32) {
                    set_fault(vm, LYN_FAULT_TYPE_MISMATCH, "arr set"); break;
                }
                const lyn_obj_hdr *h = obj_hdr(&arr);
                if (h->kind != LYN_OBJ_ARRAY || h->elem_size != elem_size || h->count != len) {
                    set_fault(vm, LYN_FAULT_BAD_STRUCT, "array shape"); break;
                }
                int32_t i = idx.as.i32;
                if (i < 0 || (uint32_t)i >= h->count) { set_fault(vm, LYN_FAULT_OUT_OF_BOUNDS, "arr bounds"); break; }
                (void)store_scalar(vm, arr.as.obj.ptr + (size_t)i * elem_size, &val, elem_size);
                break;
            }
            case OP_SLICE_MAKE: {
                uint32_t arr_len = rd32(code, &ip);
                uint32_t elem_size = rd32(code, &ip);
                lyn_val hi = pop(vm);
                lyn_val lo = pop(vm);
                lyn_val arr = pop(vm);
                if (arr.tag != LYN_TAG_OBJ || lo.tag != LYN_TAG_I32 || hi.tag != LYN_TAG_I32) {
                    set_fault(vm, LYN_FAULT_TYPE_MISMATCH, "slice make"); break;
                }
                const lyn_obj_hdr *h = obj_hdr(&arr);
                if (h->kind != LYN_OBJ_ARRAY || h->elem_size != elem_size || h->count != arr_len) {
                    set_fault(vm, LYN_FAULT_BAD_STRUCT, "slice shape"); break;
                }
                int32_t l = lo.as.i32, hh = hi.as.i32;
                if (l < 0 || hh < l || (uint32_t)hh > h->count) {
                    set_fault(vm, LYN_FAULT_OUT_OF_BOUNDS, "slice bounds"); break;
                }
                lyn_val out = nil_value(); out.tag = LYN_TAG_SLICE;
                out.as.slice.ptr = arr.as.obj.ptr + (size_t)l * h->elem_size;
                out.as.slice.len = (uint32_t)(hh - l);
                out.as.slice.elem_size = h->elem_size;
                push(vm, out);
                break;
            }
            case OP_SLICE_GET_32: {
                uint32_t elem_size = rd32(code, &ip);
                lyn_val idx = pop(vm);
                lyn_val slc = pop(vm);
                if (slc.tag != LYN_TAG_SLICE || idx.tag != LYN_TAG_I32) {
                    set_fault(vm, LYN_FAULT_TYPE_MISMATCH, "slice get"); break;
                }
                if (elem_size != slc.as.slice.elem_size) {
                    set_fault(vm, LYN_FAULT_BAD_STRUCT, "slice shape"); break;
                }
                int32_t i = idx.as.i32;
                if (i < 0 || (uint32_t)i >= slc.as.slice.len) {
                    set_fault(vm, LYN_FAULT_OUT_OF_BOUNDS, "slice bounds"); break;
                }
                push(vm, load_scalar(slc.as.slice.ptr + (size_t)i * elem_size, elem_size));
                break;
            }
            case OP_STRBUF: {
                uint32_t cidx = rd32(code, &ip);
                uint32_t target = rd32(code, &ip);
                const lyn_const *c = &fn->consts[cidx];
                uint8_t *p = obj_alloc(vm, target, LYN_OBJ_ARRAY, 1, target);
                if (!p) break;
                if (c->as.str.len) vm_memcpy(p, c->as.str.ptr, c->as.str.len);
                push(vm, obj_value(p));
                break;
            }
            case OP_FMT: {
                uint32_t cidx = rd32(code, &ip);
                uint8_t argc = rd8(code, &ip);
                if (vm->sp < argc + 1) { set_fault(vm, LYN_FAULT_STACK_UNDERFLOW, "fmt"); break; }
                lyn_val args[16];
                pop_args(vm, args, argc);
                lyn_val buf = pop(vm);
                uint8_t *dst = NULL; uint32_t cap = 0;
                if (buf.tag == LYN_TAG_OBJ) {
                    const lyn_obj_hdr *h = obj_hdr(&buf);
                    if (h->kind == LYN_OBJ_ARRAY && h->elem_size == 1) { dst = buf.as.obj.ptr; cap = h->count; }
                } else if (buf.tag == LYN_TAG_SLICE && buf.as.slice.elem_size == 1) {
                    dst = (uint8_t *)buf.as.slice.ptr; cap = buf.as.slice.len;
                }
                if (!dst) { set_fault(vm, LYN_FAULT_TYPE_MISMATCH, "fmt buffer"); break; }
                const char *fault = NULL;
                int n = fmt_run(dst, cap, fn->consts[cidx].as.str.ptr, fn->consts[cidx].as.str.len,
                                args, (int)argc, &fault);
                if (n < 0) { set_fault(vm, LYN_FAULT_OUT_OF_BOUNDS, fault); break; }
                push(vm, int_value(LYN_TAG_I32, (int32_t)n));
                break;
            }
            case OP_PRINT_FMT: {
                uint32_t cidx = rd32(code, &ip);
                uint8_t argc = rd8(code, &ip);
                if (vm->sp < argc) { set_fault(vm, LYN_FAULT_STACK_UNDERFLOW, "print"); break; }
                lyn_val args[16];
                pop_args(vm, args, argc);
                uint8_t scratch[LYN_PRINT_FMT_MAX];
                const char *fault = NULL;
                int n = fmt_run(scratch, (uint32_t)sizeof scratch, fn->consts[cidx].as.str.ptr,
                                fn->consts[cidx].as.str.len, args, (int)argc, &fault);
                if (n < 0) { set_fault(vm, LYN_FAULT_OUT_OF_BOUNDS, fault); break; }
                if (!vm->write_fn || vm->write_fn(vm->write_context, scratch, (size_t)n) != 0 ||
                    vm->write_fn(vm->write_context, (const uint8_t *)"\n", 1) != 0)
                    set_fault(vm, LYN_FAULT_HOST_ERROR, "output callback");
                break;
            }
            case OP_FAULT: {
                uint8_t k = rd8(code, &ip);
                const char *m = (k == LYN_FAULT_ASSERT) ? "assert"
                              : (k == LYN_FAULT_NO_ARM) ? "no matching switch arm" : "explicit";
                set_fault(vm, (lyn_fault_kind)k, m); break;
            }
            default: set_fault(vm, LYN_FAULT_INVALID_OPCODE, "opcode"); break;
        }
        vm->frames[vm->fsp - 1].ip = ip;
    }
}

int lyn_call(lyn_vm *vm, const char *fn_name, const lyn_val *args, size_t argc, lyn_val *out) {
    uint32_t fidx = UINT32_MAX;
    vm->has_fault = false;
    vm->cur_fn = NULL;
    for (uint32_t i = 0; i < vm->num_funcs; i++)
        if (vm_streq(vm->funcs[i].name, fn_name)) { fidx = i; break; }
    if (fidx == UINT32_MAX) {
        set_fault_copy(vm, LYN_FAULT_NO_SUCH_FUNCTION, (const uint8_t *)fn_name, vm_strlen(fn_name));
        return -1;
    }
    if (argc > vm->funcs[fidx].num_locals || (argc > 0 && !args)) {
        set_fault(vm, LYN_FAULT_BAD_ARITY, "wrong number of arguments"); return -1;
    }

    vm->fsp = 0; vm->sp = 0; vm->locals_top = 0;
    vm->instr_used = 0;
    vm->arena_used = vm->arena_base;

    lyn_frame *f = &vm->frames[vm->fsp++];
    f->ip = 0; f->locals_base = 0; f->stack_base = 0; f->func_idx = fidx;
    for (uint32_t i = 0; i < vm->funcs[fidx].num_locals; i++) vm->locals[i] = nil_value();
    for (size_t i = 0; i < argc; i++) vm->locals[i] = args[i];
    vm->locals_top = vm->funcs[fidx].num_locals;

    vm_exec(vm);
    if (vm->has_fault) return -1;
    if (out) *out = vm->sp > 0 ? vm->stack[vm->sp - 1] : nil_value();
    return 0;
}
