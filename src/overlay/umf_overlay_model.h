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

#define UMF_OVERLAY_MAX_ROWS 64
#define UMF_OVERLAY_LABEL 48

typedef struct {
    char label[UMF_OVERLAY_LABEL];
    int  hotkey;   /* packed VK | (mod << 8), same encoding the tool uses */
    int  on;
} UmfOverlayRow;

void umf_overlay_model_clear(void);
bool umf_overlay_model_add(const char* label, int hotkey, int on);
/* Double-buffered batch update (eliminates empty-frame overlay flicker):
 * begin_batch clears only the staging buffer; stage_row appends to staging;
 * commit_batch atomically swaps staging into live rows and enables overlay. */
void umf_overlay_model_begin_batch(void);
bool umf_overlay_model_stage_row(const char* label, int hotkey, int on);
void umf_overlay_model_commit_batch(void);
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
