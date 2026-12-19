// app_worker.cpp — scan / auto-track launcher workers (moved out of app.cpp).
#include "app_worker.hpp"
#include "app_state.hpp"
#include "app_utils.hpp"

#include <windows.h>

#include <cstring>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

extern HWND g_hwnd;

bool start_first_scan(App& app, bool unknown, int typeIndex, const char* input, uintptr_t rangeLo, uintptr_t rangeHi, bool forceWritable) {
    if (typeIndex == -1) typeIndex = app.scanType;
    if (!input) input = app.scanValue;
    hx::ScanValue value;
    std::string error;
    const size_t inputLength = unknown ? 0 : strnlen_s(input, sizeof(app.scanValue));
    const std::string_view text(input, inputLength);
    if (typeIndex < 0 || typeIndex >= 6 ||
        (!unknown && (inputLength == sizeof(app.scanValue) ||
                      !hx::parse_scan_value(scanTypeOf(typeIndex), text, value, &error)))) {
        app.addlog("first scan refused: " + (error.empty() ? std::string("invalid scan type or input length") : error));
        app.toast("invalid scan input - see Log");
        return false;
    }
    if (app.scanThread.joinable()) app.scanThread.join();
    app.scanType = typeIndex;
    if (!unknown && input != app.scanValue) copy_ui_text(app.scanValue, text);
    app.scanCancel = false;
    app.scanProgress = 0.0f;
    app.scanPage = 0;
    app.scanning = true;
    hx::ScanType type = scanTypeOf(typeIndex);
    bool wo = forceWritable ? true : app.writableOnly;
    const size_t scanCapOverride = app.scanCapMillions > 0 ? (size_t)app.scanCapMillions * 1000000u : 0;
    app.scanThread = std::thread([&app, unknown, type, value, wo, rangeLo, rangeHi, scanCapOverride] {
        size_t n = unknown
            ? app.target.first_scan_unknown(type, wo, &app.scanCancel, &app.scanProgress, scanCapOverride, rangeLo, rangeHi)
            : app.target.first_scan(type, value, wo, &app.scanCancel, &app.scanProgress);
        app.scanResultCount = n;
        app.scanResultCancelled = app.scanCancel.load();
        app.scanJustFinished = true;
        app.hasScanned = true;
        app.scanning = false;
    });
    return true;
}

bool start_next_scan(App& app, int compare, const char* input) {
    if (app.scanning.load()) return false;
    if (compare == -1) compare = app.scanCompare;
    if (!input) input = app.scanValue;
    hx::ScanValue value;
    std::string error;
    const size_t inputLength = compare == 0 ? strnlen_s(input, sizeof(app.scanValue)) : 0;
    const std::string_view text(input, inputLength);
    if (compare < 0 || compare >= 5 ||
        (compare == 0 && (inputLength == sizeof(app.scanValue) ||
                         !hx::parse_scan_value(app.target.scan_type(), text, value, &error)))) {
        app.addlog("next scan refused: " + (error.empty() ? std::string("invalid comparison or input length") : error));
        app.toast("invalid scan input - see Log");
        return false;
    }
    if (app.scanThread.joinable()) app.scanThread.join();
    app.scanCompare = compare;
    if (compare == 0 && input != app.scanValue) copy_ui_text(app.scanValue, text);
    app.scanCancel = false;
    app.scanProgress = 0.0f;
    app.scanPage = 0;
    app.scanning = true;
    app.scanThread = std::thread([&app, compare, value] {
        size_t n = app.target.next_scan((hx::ScanCompare)compare, value, &app.scanCancel, &app.scanProgress);
        app.scanResultCount = n;
        app.scanResultCancelled = app.scanCancel.load();
        app.scanJustFinished = true;
        app.scanning = false;
    });
    return true;
}

// ── Auto-Track: narrow an unknown value while you play ───────────────────────
// Three global hotkeys (Ctrl+F5/F6/F7) apply the unknown-value narrowing step
// without alt-tabbing. They reuse the certified first/next scan path; there is no
// separate scanner here. The user still confirms the final address (press
// "Add to Trainer"), so a false positive cannot silently become a cheat.

void autotrack_step(App& app, int step) {
    if (!app.target.attached()) { app.addlog("auto-track: attach a target first"); return; }
    if (app.scanning.load()) return;   // one scan at a time
    // Never narrow a truncated candidate set. When the first scan hit its cap the
    // set is incomplete, so a decreased/increased step can legitimately keep
    // nothing even though the real value exists: that is the "Ctrl+F5 drops to 0"
    // report. Fail safe and tell the operator to scan a typed value instead.
    if (app.target.scan_truncated()) {
        app.addlog("auto-track refused: the unknown first scan was capped and is incomplete; "
                   "do a typed First Scan (or scope Auto-Track to the main module) before narrowing");
        app.toast("auto-track: candidate set is capped - use a typed scan");
        return;
    }
    static const hx::ScanCompare kinds[kAutoTrackSteps] = {
        hx::ScanCompare::Decreased, hx::ScanCompare::Increased, hx::ScanCompare::Unchanged };
    if (step < 0 || step >= kAutoTrackSteps) return;
    const char* names[kAutoTrackSteps] = { "decreased", "increased", "unchanged" };
    if (!start_next_scan(app, (int)kinds[step], nullptr)) return;
    app.addlog(std::string("auto-track: ") + names[step]);
}

void autotrack_start(App& app) {
    if (!app.target.attached()) { app.toast("attach a target first"); return; }
    // Values live in heap memory, outside the game module. Scan the whole
    // process's writable memory by default. The scan cap is sized to physical
    // memory and heap regions are scanned first, so a large game still yields a
    // usable candidate set; the module-only option remains for static globals.
    uintptr_t lo = 0, hi = 0;
    if (app.autoTrackMainModule) {
        for (const auto& m : app.modules) {
            if (w2u(m.name) == app.attachedName) { lo = m.base; hi = m.base + m.size; break; }
        }
        if (!hi) for (const auto& m : app.modules)
            if (!m.name.empty() && m.base) { lo = m.base; hi = m.base + m.size; break; }
        if (!hi) {
            app.addlog("auto-track refused: could not identify the main module; "
                       "untick 'search inside the target module only' to scan the whole process");
            return;
        }
    }
    // forceWritable: game state is writable; scanning read-only pages only adds
    // noise and cost to an unknown scan.
    if (!start_first_scan(app, /*unknown=*/true, app.scanType, app.scanValue, lo, hi,
                          /*forceWritable=*/true)) return;
    if (g_hwnd) {
        const UINT keys[kAutoTrackSteps] = { VK_F5, VK_F6, VK_F7 };
        int bound = 0;
        for (int i = 0; i < kAutoTrackSteps; ++i)
            if (RegisterHotKey(g_hwnd, HK_AUTOTRACK_BASE + i, MOD_CONTROL, keys[i])) ++bound;
        app.autoTrackArmed = bound > 0;
        app.addlog(std::string("auto-track armed (") +
                   (app.autoTrackMainModule ? "main module only" : "whole process") +
                   "): Ctrl+F5 decreased, Ctrl+F6 increased, Ctrl+F7 unchanged" +
                   (bound == kAutoTrackSteps ? "" : " (some hotkeys were unavailable)"));
    }
}

void autotrack_stop(App& app) {
    if (g_hwnd)
        for (int i = 0; i < kAutoTrackSteps; ++i) UnregisterHotKey(g_hwnd, HK_AUTOTRACK_BASE + i);
    app.autoTrackArmed = false;
    app.addlog("auto-track disarmed");
}

void start_aob_scan(App& app) {
    if (app.scanning.load()) return;
    std::vector<uint8_t> pat;
    std::vector<bool> mask;
    if (!hx::parse_aob(app.aobText, pat, mask)) {
        app.scanStatus = "invalid AOB pattern (use hex bytes + ?? wildcards)";
        return;
    }
    if (app.scanThread.joinable()) app.scanThread.join();
    app.scanCancel = false;
    app.scanProgress = 0.0f;
    app.scanPage = 0;
    app.scanning = true;
    bool wo = app.writableOnly;
    app.scanThread = std::thread([&app, pat, mask, wo] {
        size_t n = app.target.aob_scan(pat, mask, wo, &app.scanCancel, &app.scanProgress);
        app.scanResultCount = n;
        app.scanResultCancelled = app.scanCancel.load();
        app.scanJustFinished = true;
        app.hasScanned = true;
        app.scanning = false;
    });
}

void start_string_scan(App& app) {
    if (app.scanning.load()) return;
    if (!app.strText[0]) { app.scanStatus = "enter text to search"; return; }
    if (app.scanThread.joinable()) app.scanThread.join();
    app.scanCancel = false;
    app.scanProgress = 0.0f;
    app.scanPage = 0;
    app.scanning = true;
    std::string needle = app.strText;
    bool utf16 = app.strUtf16;
    bool wo = app.writableOnly;
    app.scanThread = std::thread([&app, needle, utf16, wo] {
        size_t n = app.target.string_scan(needle, utf16, wo, &app.scanCancel, &app.scanProgress);
        app.scanResultCount = n;
        app.scanResultCancelled = app.scanCancel.load();
        app.scanJustFinished = true;
        app.hasScanned = true;
        app.scanning = false;
    });
}
