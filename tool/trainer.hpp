// trainer.hpp — shared cheat model + .hexforge format used by both the main
// Hexforge tool and the exported standalone trainer runner.
//
// Keeping the Cheat layout, the typed read/write helpers, and the file format
// in one place guarantees the tool and the trainer it exports always agree.
#pragma once

#include "backend.hpp"
#include "autoasm.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace hx {

// A single cheat entry.
//   mode 0 = Toggle   : the hotkey flips Freeze on/off (god mode, infinite ammo).
//   mode 1 = Set once : the hotkey writes `value` a single time (give 999 ammo).
struct Cheat {
    uintptr_t addr = 0;
    int type = 2;            // ScanType index (int32)
    bool freeze = false;     // currently locking the value every frame (or patch ON)
    int hotkey = 0;          // VK code (0 = none)
    int mode = 0;            // 0 = toggle freeze, 1 = set once
    int freezeMode = 0;      // 0 = locked, 1 = no less than (floor), 2 = no more than (cap)
    int kind = 0;            // 0 = value, 1 = AOB NOP, 2 = script, 3 = pointer-chain value
    char label[48] = "value";
    char value[32] = "0";    // kind 0: value; kind 1: number of bytes to NOP
    char note[128] = "";     // optional "!" tip shown in the trainer (e.g. game caps)
    char aob[192] = "";      // kind 1: byte pattern to locate the instruction
    std::string script;      // kind 2: the [ENABLE] auto-assembler script
    PtrChain pointer;        // kind 3: module-relative root and signed dereference offsets

    // transient runtime state for code patches (never serialized)
    uintptr_t rtAddr = 0;
    bool rtApplied = false;
    uint8_t rtOrig[16] = {};
    int rtOrigLen = 0;
    ActiveScript rtScript;   // kind 2: what to undo
    std::string rtError;     // transient resolution/write failure, never serialized
};

inline bool is_code_cheat(const Cheat& c) { return c.kind == 1 || c.kind == 2; }
inline bool is_value_cheat(const Cheat& c) { return c.kind == 0 || c.kind == 3; }

std::string format_pointer_chain(const PtrChain& chain);
uintptr_t resolve_value_address(const Target& t, Cheat& c);
// Set once, or apply a locked/floor/cap freeze. Resolves pointer paths afresh
// before each write; a failed path never falls back to c.addr or a cached address.
bool apply_value_cheat(const Target& t, Cheat& c, bool freezing = false);

// A whole trainer: a titled list of cheats bound to one target process.
struct TrainerDoc {
    std::string title = "My Trainer";
    std::string target;              // process exe name, e.g. "re3.exe"
    std::string github;              // optional community link
    std::string discord;             // optional community link
    std::string author;              // optional author/credit
    std::string version;             // optional version string
    std::string imageName;           // original cover-image filename (info only)
    std::vector<uint8_t> image;      // optional cover image bytes (PNG/JPG), embedded
    std::vector<Cheat> cheats;
};

inline ScanType scan_type_of(int i) {
    switch (i) {
        case 0: return ScanType::I8;
        case 1: return ScanType::I16;
        case 2: return ScanType::I32;
        case 3: return ScanType::I64;
        case 4: return ScanType::F32;
        default: return ScanType::F64;
    }
}

inline const char* scan_type_name(int i) {
    static const char* names[] = { "int8", "int16", "int32", "int64", "float", "double" };
    return (i >= 0 && i < 6) ? names[i] : "int32";
}

// Read `addr` as type `ty` and format it for display. "??" if unreadable.
inline std::string fmt_value_at(const Target& t, uintptr_t addr, ScanType ty) {
    uint8_t b[8] = {};
    if (!t.read(addr, b, type_size(ty))) return "??";
    char out[64];
    switch (ty) {
        case ScanType::I8:  snprintf(out, 64, "%d", *(int8_t*)b); break;
        case ScanType::I16: snprintf(out, 64, "%d", *(int16_t*)b); break;
        case ScanType::I32: snprintf(out, 64, "%d", *(int32_t*)b); break;
        case ScanType::I64: snprintf(out, 64, "%lld", (long long)*(int64_t*)b); break;
        case ScanType::F32: snprintf(out, 64, "%.4f", *(float*)b); break;
        case ScanType::F64: snprintf(out, 64, "%.4f", *(double*)b); break;
    }
    return out;
}

inline bool write_typed(const Target& t, uintptr_t addr, ScanType ty, double v) {
    uint8_t b[8] = {};
    switch (ty) {
        case ScanType::I8:  *(int8_t*)b  = (int8_t)v; break;
        case ScanType::I16: *(int16_t*)b = (int16_t)v; break;
        case ScanType::I32: *(int32_t*)b = (int32_t)v; break;
        case ScanType::I64: *(int64_t*)b = (int64_t)v; break;
        case ScanType::F32: *(float*)b   = (float)v; break;
        case ScanType::F64: *(double*)b  = v; break;
    }
    return t.write(addr, b, type_size(ty));
}

// Forget the transient state of every code cheat. Call this whenever the target
// process goes away or its pid changes: those patches died with the old process,
// so the cheats must re-arm from scratch instead of trying to undo addresses
// that belong to a process that no longer exists. `freeze` is deliberately left
// alone, so a ticked cheat re-applies itself when the game comes back.
inline void reset_code_cheat_state(std::vector<Cheat>& cheats) {
    for (auto& c : cheats) {
        if (!is_code_cheat(c) && c.kind != 3) continue;
        c.rtApplied = false;
        c.rtAddr = 0;
        c.rtOrigLen = 0;
        c.rtScript = ActiveScript{};
        c.rtError.clear();
    }
}

// Collect the game bytes currently owned by armed code cheats, so arming a new
// one can be refused rather than double-patching the same address (undoing them
// out of order would otherwise restore stale bytes or a dead jump).
inline std::vector<ActiveScript> armed_code_patches(const std::vector<Cheat>& cheats) {
    std::vector<ActiveScript> v;
    for (const auto& c : cheats)
        if (c.kind == 2 && c.rtApplied) v.push_back(c.rtScript);
    ActiveScript nops;
    nops.name = "an armed AOB patch cheat";
    for (const auto& c : cheats)
        if (c.kind == 1 && c.rtApplied && c.rtAddr && c.rtOrigLen > 0)
            nops.restore.push_back({c.rtAddr,
                                    std::vector<uint8_t>(c.rtOrig, c.rtOrig + c.rtOrigLen)});
    if (!nops.restore.empty()) v.push_back(std::move(nops));
    return v;
}

inline std::string patch_conflict(uintptr_t at, size_t size, const std::vector<ActiveScript>& busy) {
    if (!at || !size || size > UINTPTR_MAX - at) return "invalid patch range";
    for (const auto& owner : busy) for (const auto& r : owner.restore) {
        if (r.second.size() > UINTPTR_MAX - r.first) return "invalid active patch range";
        if (at < r.first + r.second.size() && r.first < at + size)
            return "address is already patched by '" + owner.name + "'; disable it first";
    }
    return {};
}

// Apply or revert a code cheat.
//   kind 1 = AOB NOP patch: re-find the signature, save the original bytes, NOP them.
//   kind 2 = auto-assembler script: run the [ENABLE] block (code cave and all).
// Both re-locate their target each session; game-version compatibility still
// depends on the actual signature/script, not just ASLR handling.
//
// Safety: a kind-1 site must be a UNIQUE match inside EXECUTABLE memory. A wrong
// or too-generic signature (for example an address pasted into the pattern field)
// would otherwise resolve to unrelated memory and NOP it, which crashes the
// target the moment that code runs. Returns false with a reason in `err` instead.
inline bool apply_patch_cheat(Target& t, Cheat& c, bool enable, std::string* err = nullptr,
                              const std::vector<ActiveScript>* busy = nullptr) {
    auto fail = [&](const char* m) { if (err) *err = m; return false; };

    // ── kind 2: auto-assembler script (code caves) ──
    if (c.kind == 2) {
        if (enable) {
            if (c.rtApplied) return true;
            if (c.script.empty()) return fail("this cheat has no script");
            if (t.is_32bit()) return fail("script cheats emit x64 code; this target is 32-bit");
            AsmResult res;
            ActiveScript act;
            if (!asm_enable(t, c.script, c.label, act, res, false, busy)) {
                if (!act.restore.empty() || !act.allocs.empty()) {
                    c.rtScript = std::move(act);
                    c.rtApplied = true; // cleanup still owns memory even though Enable failed
                }
                if (err) {
                    *err = res.error;
                    if (res.line > 0) *err += " (line " + std::to_string(res.line) + ")";
                }
                return false;
            }
            c.rtScript = std::move(act);
            c.rtApplied = true;
            return true;
        }
        if (c.rtApplied) {
            if (!asm_disable(t, c.rtScript, err)) return false;
            c.rtScript = ActiveScript{};
            c.rtApplied = false;
        }
        return true;
    }

    if (c.kind != 1) return fail("not a code-patch cheat");
    if (enable) {
        if (c.rtApplied) return true;
        char* end = nullptr;
        long count = strtol(c.value, &end, 10);
        if (end) while (*end == ' ' || *end == '\t') ++end;
        if (end == c.value || !end || *end || count < 1 || count > 16)
            return fail("NOP length must be an integer from 1 to 16, not a value to freeze");
        int n = (int)count;
        std::vector<uint8_t> pat;
        std::vector<bool> mask;
        if (!parse_aob(c.aob, pat, mask))
            return fail("not a valid byte pattern (hex bytes, ?? for wildcards)");
        std::string why;
        uintptr_t a = t.aob_find_code_site(pat, mask, why);
        if (!a) { if (err) *err = why; return false; }
        if (busy) {
            std::string conflict = patch_conflict(a, (size_t)n, *busy);
            if (!conflict.empty()) { if (err) *err = conflict; return false; }
        }
        if ((size_t)n > pat.size())
            return fail("NOP length is longer than the signature - it would overwrite "
                        "past the matched instruction");
        if (!t.read(a, c.rtOrig, (size_t)n)) return fail("could not read the original bytes");
        uint8_t nops[16];
        memset(nops, 0x90, (size_t)n);
        c.rtAddr = a;
        c.rtOrigLen = n;
        c.rtApplied = true;
        if (!t.write(a, nops, (size_t)n)) {
            if (t.write(a, c.rtOrig, (size_t)n)) c.rtApplied = false;
            return fail("write failed; any incomplete restore retains its undo state");
        }
        return true;
    }
    if (c.rtApplied && c.rtAddr && c.rtOrigLen > 0) {
        if (!t.write(c.rtAddr, c.rtOrig, (size_t)c.rtOrigLen)) return fail("could not restore original NOP bytes");
        c.rtApplied = false;
    }
    return true;
}

// Hotkey mapping: combo index 0 = none, 1..12 = F1..F12.
inline int hk_index(int vk) {
    if (vk >= VK_F1 && vk <= VK_F12) return vk - VK_F1 + 1;
    return 0;
}
inline int hk_vk(int index) { return index == 0 ? 0 : VK_F1 + (index - 1); }
inline const char* hk_name(int vk) {
    static const char* names[] = { "none", "F1", "F2", "F3", "F4", "F5", "F6",
                                   "F7", "F8", "F9", "F10", "F11", "F12" };
    int i = hk_index(vk);
    return (i >= 0 && i <= 12) ? names[i] : "none";
}

// .hexforge text format (one source of truth):
//   HEXFORGE1
//   #TITLE=<title>
//   #TARGET=<exe name>
//   <label>|<addr hex>|<type>|<value>|<freeze 0/1>|<hotkey vk>|<mode 0/1>
std::string serialize_trainer(const TrainerDoc& doc);
bool parse_trainer(const std::string& text, TrainerDoc& out);

// Overlay embedding: an exported trainer .exe carries its TrainerDoc appended
// to the end of the file. v1 is text-only; v2 also carries the cover image:
//   v1: [text][u64 len]["HXFTRN1"]
//   v2: [text][image][u64 textLen][u64 imageLen]["HXFTRN2"]
// read_embedded_trainer understands both.
extern const char kTrainerMagic[8];    // "HXFTRN1"
extern const char kTrainerMagic2[8];   // "HXFTRN2"
bool read_embedded_trainer(TrainerDoc& out, const std::wstring& exe_path = {}); // own exe by default
bool append_trainer_overlay(const std::wstring& exe_path, const TrainerDoc& doc);

} // namespace hx
