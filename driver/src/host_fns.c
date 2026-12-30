#include "host_fns.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <io.h>
#include <fcntl.h>
#endif

/* Default memory for the driver. These are generous enough to run the
   bootstrap compiler itself (out/lyn out/main.lync), whose module needs a
   few MB of metadata and a large arena because the arena is only reset per
   top-level call. Normal programs use a tiny fraction of it, and malloc
   does not commit the pages until they are touched. Override with the
   environment variables LYN_ARENA_BYTES, LYN_METADATA_BYTES and
   LYN_INSTRUCTION_BUDGET. */
#define ARENA_BYTES ((size_t)512 * 1024 * 1024)
#define METADATA_BYTES ((size_t)4 * 1024 * 1024)
#define INSTRUCTION_BUDGET ((size_t)20000000000ULL)

static int driver_argc = 0;
static char **driver_argv = NULL;

void lyn_driver_set_args(int argc, char **argv) {
    driver_argc = argc;
    driver_argv = argv;
}

static size_t env_size(const char *name, size_t fallback) {
    const char *v = getenv(name);
    if (!v || !*v) return fallback;
    char *end = NULL;
    unsigned long long n = strtoull(v, &end, 10);
    if (end == v || n == 0) return fallback;
    return (size_t)n;
}

static int stdout_write(void *context, const uint8_t *data, size_t len) {
    (void)context;
    return fwrite(data, 1, len, stdout) == len ? 0 : -1;
}

/* print(value): write a string, slice or integer to stdout, then a newline. */
static int host_print(lyn_vm *vm, const lyn_val *args, size_t argc, lyn_val *out) {
    (void)vm;
    (void)out;
    if (argc < 1) return -1;
    const lyn_val a = args[0];
    if (a.tag == LYN_TAG_STR) {
        fwrite(a.as.str.ptr, 1, a.as.str.len, stdout);
    } else if (a.tag == LYN_TAG_SLICE) {
        if (a.as.slice.elem_size != 1) return -1;
        fwrite(a.as.slice.ptr, 1, a.as.slice.len, stdout);
    } else if (a.tag == LYN_TAG_OBJ) {
        /* a [u8; N] array: print its bytes, the header gives the length */
        const uint32_t *hdr = (const uint32_t *)(a.as.obj.ptr - 16);
        if (hdr[1] != 1) return -1;
        fwrite(a.as.obj.ptr, 1, hdr[2], stdout);
    } else if (a.tag == LYN_TAG_I32 || a.tag == LYN_TAG_U32) {
        printf("%d", a.as.i32);
    } else if (a.tag == LYN_TAG_BOOL) {
        fputs(a.as.b ? "true" : "false", stdout);
    } else if (a.tag == LYN_TAG_FIXED || a.tag == LYN_TAG_FIXED32) {
        int frac = a.tag == LYN_TAG_FIXED ? 16 : 8;
        int64_t v = a.as.i32;
        if (v < 0) { fputc('-', stdout); v = -v; }
        printf("%lld.%0*lld", (long long)(v >> frac),
               4, (long long)((v & (((int64_t)1 << frac) - 1)) * 10000 >> frac));
    } else {
        return -1;
    }
    fputc('\n', stdout);
    return 0;
}

/* Path or byte argument from a string literal, a byte array or a byte slice. */
static int arg_bytes(const lyn_val *v, const uint8_t **ptr, uint32_t *len) {
    if (v->tag == LYN_TAG_STR) {
        *ptr = v->as.str.ptr; *len = v->as.str.len; return 0;
    }
    if (v->tag == LYN_TAG_SLICE) {
        if (v->as.slice.elem_size != 1) return -1;
        *ptr = v->as.slice.ptr; *len = v->as.slice.len; return 0;
    }
    if (v->tag == LYN_TAG_OBJ) {
        const uint32_t *hdr = (const uint32_t *)(v->as.obj.ptr - 16);
        if (hdr[3] != 2 || hdr[1] != 1) return -1;   /* array of bytes only */
        *ptr = v->as.obj.ptr; *len = hdr[2]; return 0;
    }
    return -1;
}

#define PATH_MAX_BYTES 1024

static int arg_path(const lyn_val *v, char *buf) {
    const uint8_t *p; uint32_t n;
    if (arg_bytes(v, &p, &n) != 0 || n == 0 || n >= PATH_MAX_BYTES) return -1;
    memcpy(buf, p, n);
    buf[n] = 0;
    return 0;
}

/* file_size(path) -> i32: byte length of a file, or -1. */
static int host_file_size(lyn_vm *vm, const lyn_val *args, size_t argc, lyn_val *out) {
    (void)vm;
    char path[PATH_MAX_BYTES];
    int32_t n = -1;
    if (argc == 1 && arg_path(&args[0], path) == 0) {
        FILE *f = fopen(path, "rb");
        if (f) {
            if (fseek(f, 0, SEEK_END) == 0) {
                long sz = ftell(f);
                if (sz >= 0) n = (int32_t)sz;
            }
            fclose(f);
        }
    }
    *out = (lyn_val){ .tag = LYN_TAG_I32, .as = { .i32 = n } };
    return 0;
}

/* file_read(path, buffer) -> i32: bytes read into a [u8; N] array, or -1. */
static int host_file_read(lyn_vm *vm, const lyn_val *args, size_t argc, lyn_val *out) {
    (void)vm;
    char path[PATH_MAX_BYTES];
    int32_t n = -1;
    if (argc == 2 && arg_path(&args[0], path) == 0 && args[1].tag == LYN_TAG_OBJ) {
        const uint32_t *hdr = (const uint32_t *)(args[1].as.obj.ptr - 16);
        if (hdr[3] == 2 && hdr[1] == 1) {   /* a [u8; N] array */
            FILE *f = fopen(path, "rb");
            if (f) {
                size_t got = fread(args[1].as.obj.ptr, 1, hdr[2], f);
                if (ferror(f) == 0) n = (int32_t)got;
                fclose(f);
            }
        }
    }
    *out = (lyn_val){ .tag = LYN_TAG_I32, .as = { .i32 = n } };
    return 0;
}

/* file_write(path, data) -> i32: bytes written from a string, byte array or
   byte slice, or -1. */
static int host_file_write(lyn_vm *vm, const lyn_val *args, size_t argc, lyn_val *out) {
    (void)vm;
    char path[PATH_MAX_BYTES];
    const uint8_t *p; uint32_t len;
    int32_t n = -1;
    if (argc == 2 && arg_path(&args[0], path) == 0 && arg_bytes(&args[1], &p, &len) == 0) {
        FILE *f = fopen(path, "wb");
        if (f) {
            if (fwrite(p, 1, len, f) == len) n = (int32_t)len;
            fclose(f);
        }
    }
    *out = (lyn_val){ .tag = LYN_TAG_I32, .as = { .i32 = n } };
    return 0;
}

/* file_append(path, data) -> i32: append bytes to a file (created if
   missing), like file_write but without truncating. */
static int host_file_append(lyn_vm *vm, const lyn_val *args, size_t argc, lyn_val *out) {
    (void)vm;
    char path[PATH_MAX_BYTES];
    const uint8_t *p; uint32_t len;
    int32_t n = -1;
    if (argc == 2 && arg_path(&args[0], path) == 0 && arg_bytes(&args[1], &p, &len) == 0) {
        FILE *f = fopen(path, "ab");
        if (f) {
            if (fwrite(p, 1, len, f) == len) n = (int32_t)len;
            fclose(f);
        }
    }
    *out = (lyn_val){ .tag = LYN_TAG_I32, .as = { .i32 = n } };
    return 0;
}

/* arg_count() -> i32: number of command-line arguments given to the program. */
static int host_arg_count(lyn_vm *vm, const lyn_val *args, size_t argc, lyn_val *out) {
    (void)vm; (void)args; (void)argc;
    *out = (lyn_val){ .tag = LYN_TAG_I32, .as = { .i32 = driver_argc } };
    return 0;
}

/* arg_read(index, buffer) -> i32: copy argument `index` into a [u8; N]
   array without a terminating zero. Returns the byte count, or -1 when the
   index is out of range or the argument does not fit. */
static int host_arg_read(lyn_vm *vm, const lyn_val *args, size_t argc, lyn_val *out) {
    (void)vm;
    int32_t n = -1;
    if (argc == 2 && args[0].tag == LYN_TAG_I32 && args[1].tag == LYN_TAG_OBJ) {
        int32_t i = args[0].as.i32;
        const uint32_t *hdr = (const uint32_t *)(args[1].as.obj.ptr - 16);
        if (i >= 0 && i < driver_argc && hdr[3] == 2 && hdr[1] == 1) {
            const char *a = driver_argv[i];
            size_t len = strlen(a);
            if (len <= hdr[2]) {
                memcpy(args[1].as.obj.ptr, a, len);
                n = (int32_t)len;
            }
        }
    }
    *out = (lyn_val){ .tag = LYN_TAG_I32, .as = { .i32 = n } };
    return 0;
}

/* Read a whole file into a heap buffer. Returns NULL on failure. */
static unsigned char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    rewind(f);
    unsigned char *buf = malloc((size_t)sz ? (size_t)sz : 1);
    if (!buf) { fclose(f); return NULL; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { free(buf); fclose(f); return NULL; }
    fclose(f);
    *len = (size_t)sz;
    return buf;
}

lyn_vm *lyn_driver_load(const char *tool, const char *path) {
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
#endif
    size_t len = 0;
    unsigned char *code = read_file(path, &len);
    if (!code) { fprintf(stderr, "%s: cannot read %s\n", tool, path); return NULL; }

    const size_t arena_bytes = env_size("LYN_ARENA_BYTES", ARENA_BYTES);
    const size_t metadata_bytes = env_size("LYN_METADATA_BYTES", METADATA_BYTES);
    const size_t instruction_budget = env_size("LYN_INSTRUCTION_BUDGET", INSTRUCTION_BUDGET);
    void *storage = malloc(lyn_vm_size());
    void *metadata = malloc(metadata_bytes);
    void *arena = malloc(arena_bytes);
    if (!storage || !metadata || !arena ||
        lyn_init(storage, lyn_vm_size(), metadata, metadata_bytes, arena, arena_bytes) != 0) {
        fprintf(stderr, "%s: cannot allocate VM storage\n", tool);
        free(storage); free(metadata); free(arena); free(code);
        return NULL;
    }
    lyn_vm *vm = (lyn_vm *)storage;
    lyn_set_output(vm, stdout_write, NULL);
    lyn_set_budget_simple(vm, arena_bytes, instruction_budget);
    lyn_register_host(vm, "print", host_print);
    lyn_register_host(vm, "file_size", host_file_size);
    lyn_register_host(vm, "file_read", host_file_read);
    lyn_register_host(vm, "file_write", host_file_write);
    lyn_register_host(vm, "file_append", host_file_append);
    lyn_register_host(vm, "arg_count", host_arg_count);
    lyn_register_host(vm, "arg_read", host_arg_read);

    int rc = lyn_load(vm, code, len);
    free(code);   /* the VM keeps its own copy in the metadata region */
    if (rc != 0) {
        const lyn_fault *ft = lyn_last_fault(vm);
        fprintf(stderr, "load: %s\n", ft && ft->msg ? ft->msg : "?");
        free(storage); free(metadata); free(arena);
        return NULL;
    }
    return vm;
}
