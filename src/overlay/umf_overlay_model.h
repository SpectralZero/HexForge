#pragma once

// In-game overlay model.
//
// The overlay lives inside the target process. It has no access to the tool's
// Cheat list, so the tool pushes a small snapshot (label, hotkey, on/off) over
// IPC and reads back the rows the user toggled in-game. This module is that
// snapshot plus a thread-safe pending-toggle queue: the Present-hook draw thread
// reads it every frame while the IPC thread writes it, so all access is locked.
//
// Pure C with no Win32 UI dependency, so it is unit tested.

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UMF_OVERLAY_MAX_ROWS    64
#define UMF_OVERLAY_LABEL       48
#define UMF_OVERLAY_PARAM_NAME  32
#define UMF_OVERLAY_MAX_TOASTS  4
#define UMF_OVERLAY_TOAST_TEXT  96

typedef struct {
    char   label[UMF_OVERLAY_LABEL];
    int    hotkey;   /* packed VK | (mod << 8), same encoding the tool uses */
    int    on;
    /* Optional live parameter stepper (ADR-061). */
    char   paramName[UMF_OVERLAY_PARAM_NAME];
    double paramMin;
    double paramMax;
    double paramStep;
    int    hasStepper;
} UmfOverlayRow;

typedef struct {
    char     text[UMF_OVERLAY_TOAST_TEXT];
    int      kind;         /* 0 = info, 1 = enabled/ok, 2 = disabled/warn */
    uint64_t expiresAtMs;
} UmfOverlayToast;

void umf_overlay_model_clear(void);
bool umf_overlay_model_add(const char* label, int hotkey, int on);
/* Double-buffered batch update (eliminates empty-frame overlay flicker):
 * begin_batch clears only the staging buffer; stage_row appends to staging;
 * commit_batch atomically swaps staging into live rows and enables overlay. */
void umf_overlay_model_begin_batch(void);
bool umf_overlay_model_stage_row(const char* label, int hotkey, int on);
bool umf_overlay_model_stage_row_ex(const char* label, int hotkey, int on,
                                    const char* paramName, double pmin, double pmax, double pstep);
void umf_overlay_model_commit_batch(void);

/* Bounded 4-slot transient HUD toast queue (ADR-061). */
void umf_overlay_toast_push(const char* text, int kind, uint32_t ttlMs, uint64_t nowMs);
int  umf_overlay_toast_snapshot(UmfOverlayToast* out, int maxOut, uint64_t nowMs);
void umf_overlay_toast_clear(void);
int  umf_overlay_model_count(void);
bool umf_overlay_model_get(int index, UmfOverlayRow* out);

/* Flip row `index`, queue it for the tool, return the new state (0/1). */
int  umf_overlay_model_toggle(int index);
/* Overwrite a row's on/off without queueing (tool applying its own change). */
void umf_overlay_model_set_on(int index, int on);

/* Pop one queued toggle index, or -1 when the queue is empty. */
int  umf_overlay_model_poll_toggled(void);

bool umf_overlay_model_enabled(void);
void umf_overlay_model_set_enabled(bool enabled);

#ifdef __cplusplus
}
#endif
