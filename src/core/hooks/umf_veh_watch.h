/*
 * umf_veh_watch.h — In-process VEH + DR0 data watchpoint (ADR-053).
 *
 * Eliminates the Windows DebugActiveProcess detach-window crash (A3) by
 * arming DR0 via a dedicated sweep thread and capturing hits in a permanent,
 * lock-free, allocation-free first-chance Vectored Exception Handler.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UMF_VEH_WATCH_MAX_HITS 256

typedef struct {
    uint64_t rip;
    uint32_t tid;
    uint32_t count;
    uint64_t rcx, rdx, r8, r9, rsp;
    uint64_t xmm0, xmm1, xmm2, xmm3;
    uint64_t stack[4];
    uint32_t stack_count;
} UmfVehHit;

bool     umf_veh_watch_start(uintptr_t addr, size_t size, bool on_write_only,
                             char* err_buf, size_t err_cap);
bool     umf_veh_watch_stop(bool* out_verified);
bool     umf_veh_watch_active(void);
bool     umf_veh_watch_ever_registered(void);
uint64_t umf_veh_watch_dropped(void);
size_t   umf_veh_watch_poll(size_t cursor, UmfVehHit* out, size_t max_out,
                            size_t* out_total, uint64_t* out_dropped);

#ifdef __cplusplus
}
#endif
