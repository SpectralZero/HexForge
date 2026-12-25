// In-game overlay model: rows, toggle queue, caps.
#include "test_trainer.hpp"
#include "../src/overlay/umf_overlay_model.h"
#include <functional>
#include <string>

void test_overlay_model(const std::function<void(bool, const std::string&)>& check) {
    umf_overlay_model_clear();
    check(umf_overlay_model_count() == 0, "overlay model: starts empty");

    check(umf_overlay_model_add("Infinite Ammo", 0x70, 0) &&
              umf_overlay_model_add("God Mode", 0x71, 1),
          "overlay model: rows add");
    check(umf_overlay_model_count() == 2, "overlay model: count reflects the rows");

    UmfOverlayRow row{};
    check(umf_overlay_model_get(0, &row) && std::string(row.label) == "Infinite Ammo" && row.on == 0,
          "overlay model: a row round-trips label and state");
    check(umf_overlay_model_get(1, &row) && row.on == 1, "overlay model: initial on state is preserved");
    check(!umf_overlay_model_get(2, &row) && !umf_overlay_model_get(-1, &row),
          "overlay model: out-of-range get returns false");

    // Toggle flips state and queues the index for the tool.
    check(umf_overlay_model_toggle(0) == 1, "overlay model: toggling off->on returns 1");
    check(umf_overlay_model_poll_toggled() == 0, "overlay model: the toggle is queued for the tool");
    check(umf_overlay_model_poll_toggled() == -1, "overlay model: polling an empty queue returns -1");

    // Toggling twice queues twice and ends where it started.
    umf_overlay_model_toggle(1);
    umf_overlay_model_toggle(1);
    check(umf_overlay_model_get(1, &row) && row.on == 1, "overlay model: an even number of toggles restores state");
    int queued = 0;
    while (umf_overlay_model_poll_toggled() != -1) ++queued;
    check(queued == 2, "overlay model: two toggles queue two events");

    // set_on changes state without queueing (tool applying its own write).
    umf_overlay_model_set_on(0, 0);
    check(umf_overlay_model_get(0, &row) && row.on == 0 && umf_overlay_model_poll_toggled() == -1,
          "overlay model: set_on updates without queueing a toggle");

    // Labels are bounded; a long label is truncated, never overflows.
    char longLabel[256];
    for (int i = 0; i < 255; ++i) longLabel[i] = 'A';
    longLabel[255] = '\0';
    umf_overlay_model_add(longLabel, 0, 0);
    UmfOverlayRow last{};
    check(umf_overlay_model_get(2, &last) && std::string(last.label).size() == UMF_OVERLAY_LABEL - 1,
          "overlay model: an overlong label is truncated to the field size");

    // Cap: adding past the max fails cleanly instead of overflowing.
    umf_overlay_model_clear();
    int added = 0;
    for (int i = 0; i < UMF_OVERLAY_MAX_ROWS + 5; ++i)
        if (umf_overlay_model_add("x", 0, 0)) ++added;
    check(added == UMF_OVERLAY_MAX_ROWS && umf_overlay_model_count() == UMF_OVERLAY_MAX_ROWS,
          "overlay model: never exceeds the row cap");

    // Enabled flag.
    umf_overlay_model_set_enabled(true);
    check(umf_overlay_model_enabled(), "overlay model: enabled flag set");
    umf_overlay_model_set_enabled(false);
    check(!umf_overlay_model_enabled(), "overlay model: enabled flag cleared");

    // BUG F5 regression: double-buffered batch update never drops live rows to 0 mid-sync.
    umf_overlay_model_clear();
    umf_overlay_model_add("Ammo", 0x70, 1);
    umf_overlay_model_begin_batch();
    check(umf_overlay_model_count() == 1,
          "overlay model(F5): begin_batch preserves live rows (zero empty-frame flicker)");
    umf_overlay_model_stage_row("Ammo", 0x70, 1);
    umf_overlay_model_stage_row("Health", 0x71, 0);
    check(umf_overlay_model_count() == 1,
          "overlay model(F5): stage_row does not mutate live count until commit");
    umf_overlay_model_commit_batch();
    check(umf_overlay_model_count() == 2 && umf_overlay_model_enabled(),
          "overlay model(F5): commit_batch atomically swaps staged rows into live model");

    // ADR-061: HUD toast ring (push, 4-slot cap, expiry) and live stepper row metadata.
    umf_overlay_toast_clear();
    umf_overlay_toast_push("T1", 1, 1000, 100);
    umf_overlay_toast_push("T2", 2, 1000, 100);
    umf_overlay_toast_push("T3", 0, 2000, 100);
    umf_overlay_toast_push("T4", 1, 2000, 100);
    umf_overlay_toast_push("T5", 1, 2000, 100); // drops T1
    UmfOverlayToast ts[UMF_OVERLAY_MAX_TOASTS]{};
    int tc1 = umf_overlay_toast_snapshot(ts, UMF_OVERLAY_MAX_TOASTS, 500);
    check(tc1 == 4 && std::string(ts[0].text) == "T2" && std::string(ts[3].text) == "T5",
          "overlay model(ADR-061): toast ring caps at 4 and drops oldest");
    int tc2 = umf_overlay_toast_snapshot(ts, UMF_OVERLAY_MAX_TOASTS, 1500);
    check(tc2 == 3 && std::string(ts[0].text) == "T3",
          "overlay model(ADR-061): expired toasts pruned cleanly");
    umf_overlay_toast_clear();

    umf_overlay_model_begin_batch();
    umf_overlay_model_stage_row_ex("Damage Mult", 0x70, 1, "dmg_mult", 0.5, 10.0, 0.5);
    umf_overlay_model_commit_batch();
    UmfOverlayRow sr{};
    check(umf_overlay_model_get(0, &sr) && sr.hasStepper == 1 &&
          std::string(sr.paramName) == "dmg_mult" && sr.paramStep == 0.5,
          "overlay model(ADR-061): stepper metadata round-trips through batch commit");

    umf_overlay_model_clear();
}
