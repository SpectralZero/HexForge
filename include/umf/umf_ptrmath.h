/*
 * umf_ptrmath.h — Shared signed pointer arithmetic (C and C++).
 *
 * One implementation of the "base + signed offset, rejecting overflow" idiom
 * used by the Lua pointer API, the auto-assembler's rel32 target math and the
 * backend's pointer-chain walkers. Keeping it in one place means the subtle
 * underflow/overflow guards cannot drift between call sites.
 */
#ifndef UMF_PTRMATH_H
#define UMF_PTRMATH_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Computes base + off in 64-bit unsigned arithmetic, rejecting a result outside
 * [0, UINTPTR_MAX] (i.e. signed overflow/underflow). `out` is written only on
 * success. The magnitude of INT64_MIN is handled without overflow. A successful
 * result may be zero; callers that require a non-null address check it. */
static inline bool umf_ptr_add_signed(uintptr_t base, int64_t off, uintptr_t* out) {
    const uint64_t mag = (off < 0) ? (uint64_t)0 - (uint64_t)off : (uint64_t)off;
    const uint64_t ubase = (uint64_t)base;
    if (off < 0) {
        if (mag > ubase) return false;
        if (out) *out = (uintptr_t)(ubase - mag);
    } else {
        if (mag > (uint64_t)UINTPTR_MAX - ubase) return false;
        if (out) *out = (uintptr_t)(ubase + mag);
    }
    return true;
}

#ifdef __cplusplus
} /* extern "C" */

/* C++ ergonomic overload matching the call sites' `uintptr_t& out` form. */
static inline bool add_signed(uintptr_t base, int64_t off, uintptr_t& out) {
    return umf_ptr_add_signed(base, off, &out);
}
#endif

#endif /* UMF_PTRMATH_H */
