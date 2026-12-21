#include "umf_overlay_model.h"

/* The runtime links this into its own DLL; include the platform header only for
 * SRWLOCK. Keep the model otherwise free of Win32 UI headers so it stays portable
 * and unit-testable. */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <string.h>

static SRWLOCK g_lock = SRWLOCK_INIT;
static UmfOverlayRow g_rows[UMF_OVERLAY_MAX_ROWS];
static int g_count = 0;
static bool g_enabled = false;
static UmfOverlayRow g_stage[UMF_OVERLAY_MAX_ROWS];
static int g_stage_count = 0;

/* Pending toggle indices, as a simple ring. The tool polls one at a time; if the
 * tool is slow the oldest is dropped rather than growing without bound. */
static int g_queue[UMF_OVERLAY_MAX_ROWS * 2];
static int g_qhead = 0;
static int g_qtail = 0;

static void queue_push(int index) {
    const int cap = (int)(sizeof(g_queue) / sizeof(g_queue[0]));
    const int next = (g_qtail + 1) % cap;
    if (next == g_qhead) {
        /* Full: drop the oldest so a disconnected tool cannot grow the queue. */
        g_qhead = (g_qhead + 1) % cap;
    }
    g_queue[g_qtail] = index;
    g_qtail = next;
}

void umf_overlay_model_clear(void) {
    AcquireSRWLockExclusive(&g_lock);
    g_count = 0;
    g_qhead = g_qtail = 0;
    memset(g_rows, 0, sizeof(g_rows));
    ReleaseSRWLockExclusive(&g_lock);
}

bool umf_overlay_model_add(const char* label, int hotkey, int on) {
    bool ok = false;
    AcquireSRWLockExclusive(&g_lock);
    if (g_count < UMF_OVERLAY_MAX_ROWS) {
        UmfOverlayRow* row = &g_rows[g_count];
        memset(row, 0, sizeof(*row));
        if (label) {
            strncpy(row->label, label, UMF_OVERLAY_LABEL - 1);
            row->label[UMF_OVERLAY_LABEL - 1] = '\0';
        }
        row->hotkey = hotkey;
        row->on = on ? 1 : 0;
        g_count++;
        ok = true;
    }
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}

void umf_overlay_model_begin_batch(void) {
    AcquireSRWLockExclusive(&g_lock);
    g_stage_count = 0;
    memset(g_stage, 0, sizeof(g_stage));
    ReleaseSRWLockExclusive(&g_lock);
}

bool umf_overlay_model_stage_row(const char* label, int hotkey, int on) {
    bool ok = false;
    AcquireSRWLockExclusive(&g_lock);
    if (g_stage_count < UMF_OVERLAY_MAX_ROWS) {
        UmfOverlayRow* row = &g_stage[g_stage_count];
        memset(row, 0, sizeof(*row));
        if (label) {
            strncpy(row->label, label, UMF_OVERLAY_LABEL - 1);
            row->label[UMF_OVERLAY_LABEL - 1] = '\0';
        }
        row->hotkey = hotkey;
        row->on = on ? 1 : 0;
        g_stage_count++;
        ok = true;
    }
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}

void umf_overlay_model_commit_batch(void) {
    AcquireSRWLockExclusive(&g_lock);
    memcpy(g_rows, g_stage, sizeof(g_rows));
    g_count = g_stage_count;
    g_enabled = true;
    ReleaseSRWLockExclusive(&g_lock);
}

int umf_overlay_model_count(void) {
    AcquireSRWLockShared(&g_lock);
    const int n = g_count;
    ReleaseSRWLockShared(&g_lock);
    return n;
}

bool umf_overlay_model_get(int index, UmfOverlayRow* out) {
    bool ok = false;
    AcquireSRWLockShared(&g_lock);
    if (out && index >= 0 && index < g_count) {
        *out = g_rows[index];
        ok = true;
    }
    ReleaseSRWLockShared(&g_lock);
    return ok;
}

int umf_overlay_model_toggle(int index) {
    int state = 0;
    AcquireSRWLockExclusive(&g_lock);
    if (index >= 0 && index < g_count) {
        g_rows[index].on = g_rows[index].on ? 0 : 1;
        state = g_rows[index].on;
        queue_push(index);
    }
    ReleaseSRWLockExclusive(&g_lock);
    return state;
}

void umf_overlay_model_set_on(int index, int on) {
    AcquireSRWLockExclusive(&g_lock);
    if (index >= 0 && index < g_count) g_rows[index].on = on ? 1 : 0;
    ReleaseSRWLockExclusive(&g_lock);
}

int umf_overlay_model_poll_toggled(void) {
    int index = -1;
    AcquireSRWLockExclusive(&g_lock);
    if (g_qhead != g_qtail) {
        index = g_queue[g_qhead];
        g_qhead = (g_qhead + 1) % (int)(sizeof(g_queue) / sizeof(g_queue[0]));
    }
    ReleaseSRWLockExclusive(&g_lock);
    return index;
}

bool umf_overlay_model_enabled(void) {
    AcquireSRWLockShared(&g_lock);
    const bool e = g_enabled;
    ReleaseSRWLockShared(&g_lock);
    return e;
}

void umf_overlay_model_set_enabled(bool enabled) {
    AcquireSRWLockExclusive(&g_lock);
    g_enabled = enabled;
    ReleaseSRWLockExclusive(&g_lock);
}
