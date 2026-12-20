// Copyright 2026 Anthropic PBC
// SPDX-License-Identifier: Apache-2.0
//
// Darwin (Apple Silicon) global allocator bridge for Rattle's `alloc` crate.
//
// Implements the 4 external entry points referenced by `alloc.o` using
// libSystem (`malloc`, `calloc`, `posix_memalign`, `free`, `realloc`):
// - `_rt_0a7575dce5020cf0`: allocate(size, align) -> Result<*mut u8, AllocError>
// - `_rt_dfa10cc1858d7ab4`: allocate_zeroed(size, align) -> Result<*mut u8, AllocError>
// - `_rt_7313ef7ee11de1a5`: deallocate(ptr, size, align) -> ()
// - `_rt_d12a2ea960f3526b`: reallocate(ptr, old_size, new_size, align) -> Result<*mut u8, AllocError>
//
// In `arm64_baseline`'s pair-register calling convention, each argument occupies
// two 64-bit registers `(lo, hi)` and `Result<*mut u8, AllocError>` is encoded as
// a tagged enum in `(x0, x1)`:
// - `Ok(ptr)`         => `x0 = 0, x1 = ptr`
// - `Err(AllocError)` => `x0 = 1, x1 = 0`

#include <crt_externs.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// Runtime-provided input bounds static (`ItemId::input_bounds() == 2001 == 0x7d1`).
// Layout matches `library/std/src/env.rt`: `[ARGUMENTS, VARIABLES, PAST_STRINGS, ARGV, ENVP, PAST_POINTERS]`.
void *rt_static_00000000000007d1[6];

__attribute__((constructor))
static void rt_init_input_bounds_darwin(void) {
    int argc = 0;
    char **argv = NULL;
    char **envp = NULL;
    int *argc_ptr = _NSGetArgc();
    char ***argv_ptr = _NSGetArgv();
    char ***envp_ptr = _NSGetEnviron();
    if (argc_ptr != NULL) {
        argc = *argc_ptr;
    }
    if (argv_ptr != NULL) {
        argv = *argv_ptr;
    }
    if (envp_ptr != NULL) {
        envp = *envp_ptr;
    }
    if (argc < 0) {
        argc = 0;
    }

    size_t envc = 0;
    if (envp != NULL) {
        while (envp[envc] != NULL) {
            envc++;
        }
    }

    size_t argv_bytes = 0;
    for (int i = 0; i < argc; i++) {
        const char *s = (argv != NULL && argv[i] != NULL) ? argv[i] : "";
        argv_bytes += strlen(s) + 1;
    }
    size_t envp_bytes = 0;
    for (size_t i = 0; i < envc; i++) {
        envp_bytes += strlen(envp[i]) + 1;
    }

    size_t total_str_bytes = argv_bytes + envp_bytes;
    char *str_buf = (char *)malloc(total_str_bytes > 0 ? total_str_bytes : 1);
    size_t total_ptrs = (size_t)argc + 1 + envc + 1;
    char **ptr_buf = (char **)malloc(total_ptrs * sizeof(char *));
    if (str_buf == NULL || ptr_buf == NULL) {
        free(str_buf);
        free(ptr_buf);
        static char empty_str[1] = {0};
        static char *empty_ptrs[2] = {NULL, NULL};
        rt_static_00000000000007d1[0] = empty_str;
        rt_static_00000000000007d1[1] = empty_str;
        rt_static_00000000000007d1[2] = empty_str;
        rt_static_00000000000007d1[3] = &empty_ptrs[0];
        rt_static_00000000000007d1[4] = &empty_ptrs[1];
        rt_static_00000000000007d1[5] = &empty_ptrs[2];
        return;
    }

    size_t pos = 0;
    for (int i = 0; i < argc; i++) {
        const char *s = (argv != NULL && argv[i] != NULL) ? argv[i] : "";
        size_t n = strlen(s) + 1;
        memcpy(str_buf + pos, s, n);
        ptr_buf[i] = str_buf + pos;
        pos += n;
    }
    ptr_buf[argc] = NULL;

    size_t env_start = pos;
    for (size_t i = 0; i < envc; i++) {
        size_t n = strlen(envp[i]) + 1;
        memcpy(str_buf + pos, envp[i], n);
        ptr_buf[(size_t)argc + 1 + i] = str_buf + pos;
        pos += n;
    }
    ptr_buf[(size_t)argc + 1 + envc] = NULL;

    rt_static_00000000000007d1[0] = str_buf;
    rt_static_00000000000007d1[1] = str_buf + env_start;
    rt_static_00000000000007d1[2] = str_buf + pos;
    rt_static_00000000000007d1[3] = &ptr_buf[0];
    rt_static_00000000000007d1[4] = &ptr_buf[(size_t)argc + 1];
    rt_static_00000000000007d1[5] = &ptr_buf[total_ptrs];
}

typedef struct {
    uint64_t lo;
    uint64_t hi;
} rt_alloc_result_t;

// global::allocate(size: (x0, x1), align: (x2, x3)) -> Result<*mut u8, AllocError>
rt_alloc_result_t rt_0a7575dce5020cf0(
    uint64_t size,
    uint64_t size_hi,
    uint64_t align,
    uint64_t align_hi
) {
    (void)size_hi;
    (void)align_hi;
    rt_alloc_result_t res = {1, 0};

    if (align <= 16) {
        void *p = malloc((size_t)size);
        if (p != NULL) {
            res.lo = 0;
            res.hi = (uint64_t)(uintptr_t)p;
        }
        return res;
    }

    if (align < sizeof(void *)) {
        align = sizeof(void *);
    }
    void *p = NULL;
    if (posix_memalign(&p, (size_t)align, (size_t)size) == 0 && p != NULL) {
        res.lo = 0;
        res.hi = (uint64_t)(uintptr_t)p;
    }
    return res;
}

// global::allocate_zeroed(size: (x0, x1), align: (x2, x3)) -> Result<*mut u8, AllocError>
rt_alloc_result_t rt_dfa10cc1858d7ab4(
    uint64_t size,
    uint64_t size_hi,
    uint64_t align,
    uint64_t align_hi
) {
    (void)size_hi;
    (void)align_hi;
    rt_alloc_result_t res = {1, 0};

    if (align <= 16) {
        void *p = calloc(1, (size_t)size);
        if (p != NULL) {
            res.lo = 0;
            res.hi = (uint64_t)(uintptr_t)p;
        }
        return res;
    }

    if (align < sizeof(void *)) {
        align = sizeof(void *);
    }
    void *p = NULL;
    if (posix_memalign(&p, (size_t)align, (size_t)size) == 0 && p != NULL) {
        if (size > 0) {
            memset(p, 0, (size_t)size);
        }
        res.lo = 0;
        res.hi = (uint64_t)(uintptr_t)p;
    }
    return res;
}

// global::deallocate(ptr: (x0, x1), size: (x2, x3), align: (x4, x5)) -> ()
rt_alloc_result_t rt_7313ef7ee11de1a5(
    uint64_t ptr,
    uint64_t ptr_hi,
    uint64_t size,
    uint64_t size_hi,
    uint64_t align,
    uint64_t align_hi
) {
    (void)ptr_hi;
    (void)size;
    (void)size_hi;
    (void)align;
    (void)align_hi;
    free((void *)(uintptr_t)ptr);
    rt_alloc_result_t res = {0, 0};
    return res;
}

// global::reallocate(ptr: (x0, x1), old_size: (x2, x3), new_size: (x4, x5), align: (x6, x7))
rt_alloc_result_t rt_d12a2ea960f3526b(
    uint64_t ptr,
    uint64_t ptr_hi,
    uint64_t old_size,
    uint64_t old_size_hi,
    uint64_t new_size,
    uint64_t new_size_hi,
    uint64_t align,
    uint64_t align_hi
) {
    (void)ptr_hi;
    (void)old_size_hi;
    (void)new_size_hi;
    (void)align_hi;
    rt_alloc_result_t res = {1, 0};

    void *old_ptr = (void *)(uintptr_t)ptr;
    if (align <= 16) {
        void *p = realloc(old_ptr, (size_t)new_size);
        if (p != NULL) {
            res.lo = 0;
            res.hi = (uint64_t)(uintptr_t)p;
        }
        return res;
    }

    if (align < sizeof(void *)) {
        align = sizeof(void *);
    }
    void *new_ptr = NULL;
    if (posix_memalign(&new_ptr, (size_t)align, (size_t)new_size) != 0 || new_ptr == NULL) {
        return res;
    }
    if (old_ptr != NULL) {
        size_t copy_len = (old_size < new_size) ? (size_t)old_size : (size_t)new_size;
        if (copy_len > 0) {
            memcpy(new_ptr, old_ptr, copy_len);
        }
        free(old_ptr);
    }
    res.lo = 0;
    res.hi = (uint64_t)(uintptr_t)new_ptr;
    return res;
}
