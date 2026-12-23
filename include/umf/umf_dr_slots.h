/*
 * umf_dr_slots.h — Shared x64 DR0–DR3 slot ownership and DR7 bit encoding
 * (ADR-053). Used by umf_hwbp.c, umf_veh_watch.c, and tool/debug_controller.cpp
 * so hardware-breakpoint encoding and slot arbitration can never drift.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UMF_DR_OWNER_NONE      0
#define UMF_DR_OWNER_HWBP      1
#define UMF_DR_OWNER_VEH_WATCH 2

/* Shared x86/x64 DR7 LEN encoding: 1->0, 2->1, 4->3, 8->2 (Intel SDM Vol 3B). */
static inline uint64_t umf_dr7_encode_len(size_t size) {
    switch (size) {
        case 1: return 0ULL;
        case 2: return 1ULL;
        case 8: return 2ULL;
        case 4:
        default: return 3ULL;
    }
}

/* Shared x86/x64 DR7 R/W encoding: 0=exec, 1=write-only, 3=read/write. */
static inline uint64_t umf_dr7_encode_rw(bool on_write_only) {
    return on_write_only ? 1ULL : 3ULL;
}

/* Apply a data watchpoint on DR slot (0..3) while preserving all other slots. */
static inline uint64_t umf_dr7_program_data_slot(uint64_t base_dr7, int slot,
                                                 bool on_write_only, size_t size) {
    const uint64_t enable_mask = 3ULL << (2 * slot);
    const uint64_t ctrl_mask   = 0xFULL << (16 + 4 * slot);
    const uint64_t rw          = umf_dr7_encode_rw(on_write_only);
    const uint64_t len         = umf_dr7_encode_len(size);
    uint64_t v = base_dr7 & ~(enable_mask | ctrl_mask);
    v |= (1ULL << (2 * slot));                      /* local enable L_slot */
    v |= (rw  << (16 + 4 * slot));                  /* R/W bits */
    v |= (len << (18 + 4 * slot));                  /* LEN bits */
    return v;
}

/* Process-wide slot arbitration between umf_hwbp and umf_veh_watch. */
bool umf_dr_slot_try_claim(int slot, int owner);
void umf_dr_slot_release(int slot, int owner);
int  umf_dr_slot_owner(int slot);

#ifdef __cplusplus
}
#endif
