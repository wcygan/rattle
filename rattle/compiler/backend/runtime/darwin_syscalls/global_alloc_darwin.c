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

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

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
