// trainer.hpp — shared cheat model + .hexforge format used by both the main
// Hexforge tool and the exported standalone trainer runner.
//
// Keeping the Cheat layout, the typed read/write helpers, and the file format
// in one place guarantees the tool and the trainer it exports always agree.
#pragma once

#include "backend.hpp"
#include "trainer_layout.hpp"
#include "autoasm.hpp"
#include "theme_id.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <string>
#include <string_view>
#include <vector>

namespace hx {

inline constexpr size_t kMaxTrainerText = 32u << 20;
inline constexpr size_t kMaxTrainerEntries = 16384;
inline constexpr size_t kMaxTrainerImage = 32u << 20;
inline constexpr size_t kMaxTrainerMetadata = 4096;
inline constexpr size_t kMaxTrainerRow = 2 * kMaxAsmSource + 2 * kMaxTrainerMetadata + 2048;

// Complete, checked tokens; decimal unless the caller requests hexadecimal.
bool parse_uint64(std::string_view text, int base, uint64_t& out);
bool parse_int64(std::string_view text, int base, int64_t& out);
// Prepare one of the six shared scalar types without a double intermediary.
// `out` must have room for type_size(type) bytes; failure leaves it unchanged.
bool parse_typed_value(ScanType type, std::string_view text, void* out, std::string* error = nullptr);
// Preserve exact integers and the existing double-precision floating predicate.
// Failure leaves the previous query unchanged; F32 still validates its own range.
bool parse_scan_value(ScanType type, std::string_view text, ScanValue& out, std::string* error = nullptr);

// Reads publish only a complete bounded snapshot. Saves replace the destination
// only after writing/flushing/closing a sibling temporary file successfully.
bool read_file(const std::wstring& path, size_t limit, std::string& out, std::string* error = nullptr);
bool save_file(const std::wstring& path, std::string_view bytes, std::string* error = nullptr);

// A single cheat entry.
//   mode 0 = Toggle   : the hotkey flips Freeze on/off (god mode, infinite ammo).
//   mode 1 = Set once : the hotkey writes `value` a single time (give 999 ammo).
struct CheatVersion {
    std::string tag;
    uint32_t moduleTimeDateStamp = 0;
    uint32_t moduleSizeOfImage = 0;
    uint32_t exeHash32 = 0;
    std::vector<uint8_t> aob;           // recorded pattern bytes (masked bytes are 0)
    std::vector<uint8_t> aobMask;       // 1 = fixed byte, 0 = wildcard (?)
    std::vector<uint8_t> bytesAtMatch;  // bytes observed at the match
    bool present = false;
};

struct Cheat {
    uintptr_t addr = 0;
    int type = 2;            // ScanType index (int32)
    bool freeze = false;     // currently locking the value every frame (or patch ON)
    int hotkey = 0;          // VK code (0 = none)
    int mode = 0;            // 0 = toggle freeze, 1 = set once
    int freezeMode = 0;      // 0 = locked, 1 = no less than (floor), 2 = no more than (cap)
    int kind = 0;            // 0 = value, 1 = AOB NOP, 2 = script, 3 = pointer-chain value, 4 = raw detour, 5 = Lua script
    char label[48] = "value";
    char value[32] = "0";    // kind 0: value; kind 1: number of bytes to NOP
    char note[128] = "";     // optional "!" tip shown in the trainer (e.g. game caps)
    char aob[192] = "";      // kind 1: byte pattern to locate the instruction; kind 4: pattern for the site
    char module[64] = "";    // kind 4: module to scan for `aob` (empty = whole process, executable only)
    std::string script;      // kind 2: the [ENABLE] auto-assembler script; kind 4: raw assembly body;
                             // kind 5: the ENABLE Lua chunk
    std::string scriptOff;   // kind 5: the DISABLE Lua chunk (run when the cheat is switched off)
    bool advanced = false;   // kind 4: the author explicitly accepted unproven injection
    PtrChain pointer;        // kind 3: module-relative root and signed dereference offsets
    CheatVersion version;    // optional #VERSION block record (ADR-032); absent in old docs
    // Parameterized trainer UI control (ADR-054):
    // 0 = Toggle (default), 1 = Apply + Value box, 2 = Toggle + Stepper (< val >)
    int uiControl = 0;
    char paramName[32] = ""; // optional live Lua runtime param name for umf.param()
    float paramMin = 0.1f;
    float paramMax = 100.0f;
    float paramStep = 0.5f;

    // transient runtime state for code patches (never serialized)
    uintptr_t rtAddr = 0;
    bool rtApplied = false;
    bool rtRecoveryPending = false;
    uint32_t rtPid = 0;
    uint64_t rtSessionID = 0;
    uint8_t rtOrig[16] = {};
    int rtOrigLen = 0;
    ActiveScript rtScript;   // kind 2: what to undo
    ReplaceResult rtReplace; // kind 4: what to undo (thread-stopped detour)
    // kind 4 dynamic values: allocations declared with alloc(NAME, SIZE) in the
    // script that the trainer's Value/Apply can write. Transient; the script text is
    // the source of truth, so a re-apply re-allocates them.
    struct RtVar { char name[32]; uintptr_t addr; size_t size; };
    std::vector<RtVar> rtVars;
    std::string rtError;     // transient resolution/write failure, never serialized
    // kind 5 (Lua script): transient enable/disable execution state. `rtLuaOn`
    // reflects that the enable chunk ran and the disable chunk has not, so the
    // toggle can never re-run the enable chunk every frame.
    bool rtLuaOn = false;
    bool rtLuaPending = false;
};

inline bool is_code_cheat(const Cheat& c) { return c.kind == 1 || c.kind == 2 || c.kind == 4; }
inline bool is_value_cheat(const Cheat& c) { return c.kind == 0 || c.kind == 3; }
// A Lua cheat runs its enable/disable chunks through the injected runtime's
// sandbox (in Studio or an exported standalone trainer via the embedded
// runtime, ADR-035). It owns no external code-patch bytes directly.
inline bool is_lua_cheat(const Cheat& c) { return c.kind == 5; }
// A raw detour (kind 4) cannot be enabled until its author has ticked the
// acknowledgement. Both the Studio UI and the exported runner consult this so the
// toggle can never be left ON for an unacknowledged injection.
inline bool cheat_requires_acknowledgement(const Cheat& c) { return c.kind == 4 && !c.advanced; }
inline bool code_cheat_owns_memory(const Cheat& c) {
    return is_code_cheat(c) && (c.rtApplied || c.rtRecoveryPending ||
           (c.kind == 2 && (!c.rtScript.restore.empty() || !c.rtScript.allocs.empty())) ||
           (c.kind == 4 && c.rtReplace.ok));
}

std::string format_pointer_chain(const PtrChain& chain);
// Pointer Scanner 2 (ADR-056): compare two saved pointer-chain sets across restarts
// with an optional signed offset deviation tolerance (bytes) and module-only filter.
std::vector<PtrChain> compare_pointer_maps(const std::vector<PtrChain>& mapA,
                                           const std::vector<PtrChain>& mapB,
                                           int64_t maxDeviation = 0,
                                           const std::wstring& onlyModule = {});

// Category parsing & Pre-Flight Readiness Audit (ADR-060).
void split_cheat_category(std::string_view label,
                          std::string& categoryOut,
                          std::string& displayNameOut);

enum class AuditSeverity { Ok, Warning, Error };
struct AuditFinding {
    AuditSeverity severity = AuditSeverity::Ok;
    size_t        cheatIndex = 0;
    std::string   cheatLabel;
    std::string   message;
};
struct TrainerAuditReport {
    size_t okCount = 0;
    size_t warningCount = 0;
    size_t errorCount = 0;
    bool   checkedLive = false;
    std::vector<AuditFinding> findings;
};
struct TrainerDoc;
TrainerAuditReport audit_trainer_readiness(const TrainerDoc& doc, const Target* liveTarget);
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
    std::string updateUrl;           // optional HTTPS GitHub Releases URL for Trainer 'Check for update'
    std::string imageName;           // original cover-image filename (info only)
    std::vector<uint8_t> image;      // optional cover image bytes (PNG/JPG), embedded
    std::vector<Cheat> cheats;
    TrainerLayout layout;            // optional window layout (Phase F)
    // Palette embedded at export time so the standalone trainer starts themed.
    // Missing #THEME in an older document keeps this Obsidian default.
    ThemeId theme = ThemeId::Obsidian;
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
    if (ty < ScanType::I8 || ty > ScanType::F64) return "??";
    uint8_t b[8] = {};
    if (!t.read(addr, b, type_size(ty))) return "??";
    char out[64] = "";
    switch (ty) {
        case ScanType::I8: { int8_t v; memcpy(&v, b, sizeof(v)); snprintf(out, 64, "%d", v); break; }
        case ScanType::I16: { int16_t v; memcpy(&v, b, sizeof(v)); snprintf(out, 64, "%d", v); break; }
        case ScanType::I32: { int32_t v; memcpy(&v, b, sizeof(v)); snprintf(out, 64, "%d", v); break; }
        case ScanType::I64: { int64_t v; memcpy(&v, b, sizeof(v)); snprintf(out, 64, "%lld", (long long)v); break; }
        case ScanType::F32: { float v; memcpy(&v, b, sizeof(v)); snprintf(out, 64, "%.9g", (double)v); break; }
        case ScanType::F64: { double v; memcpy(&v, b, sizeof(v)); snprintf(out, 64, "%.17g", v); break; }
        default: return "??";
    }
    return out;
}

bool write_typed(const Target& t, uintptr_t addr, ScanType type, std::string_view text,
                 std::string* error = nullptr);

// Forget the transient state of every code cheat. Call this whenever the target
// process goes away or its pid changes: those patches died with the old process,
// so the cheats must re-arm from scratch instead of trying to undo addresses
// that belong to a process that no longer exists. `freeze` is deliberately left
// alone, so a ticked cheat re-applies itself when the game comes back.
// Clear a stuck (undo-pending) raw detour ONLY when this is provable: the site
// A dynamic value declared with `alloc(NAME, SIZE)` in a raw-detour script.
struct DynamicVarSpec {
    std::string name;
    size_t size = 0;
};

// Split `alloc(NAME, SIZE)` declarations out of a raw-detour script. Everything
// else is returned as code with the alloc lines removed. Refuses a malformed alloc
// (no size, empty name, absurd size) rather than silently ignoring it.
inline bool parse_dynamic_allocs(const std::string& script, std::vector<DynamicVarSpec>& vars,
                                 std::string& codeOut, std::string& error) {
    vars.clear();
    codeOut.clear();
    size_t pos = 0;
    while (pos < script.size()) {
        size_t eol = script.find('\n', pos);
        if (eol == std::string::npos) eol = script.size();
        std::string line = script.substr(pos, eol - pos);
        pos = eol + 1;
        const size_t open = line.find('(');
        std::string head = open == std::string::npos ? std::string() : line.substr(0, open);
        while (!head.empty() && (head.front() == ' ' || head.front() == '\t')) head.erase(head.begin());
        while (!head.empty() && (head.back() == ' ' || head.back() == '\t')) head.pop_back();
        for (auto& ch : head) ch = (char)tolower((unsigned char)ch);
        const bool isAlloc = head == "alloc" && open != std::string::npos && line.find(')') != std::string::npos;
        if (!isAlloc) { codeOut += line; codeOut += '\n'; continue; }

        std::string args = line.substr(open + 1, line.rfind(')') - open - 1);
        std::vector<std::string> parts;
        size_t a = 0;
        for (;;) {
            size_t comma = args.find(',', a);
            std::string piece = args.substr(a, comma == std::string::npos ? std::string::npos : comma - a);
            while (!piece.empty() && (piece.front() == ' ' || piece.front() == '\t')) piece.erase(piece.begin());
            while (!piece.empty() && (piece.back() == ' ' || piece.back() == '\t')) piece.pop_back();
            if (!piece.empty()) parts.push_back(piece);
            if (comma == std::string::npos) break;
            a = comma + 1;
        }
        if (parts.size() < 2 || parts[0].empty() || parts[0].size() >= 32) {
            error = "dynamic alloc needs alloc(NAME, SIZE)";
            return false;
        }
        const unsigned long long size = strtoull(parts[1].c_str(), nullptr, 0);
        if (size == 0 || size > (1u << 20)) { error = "dynamic variable size out of range"; return false; }
        if (head == "alloc" && parts.size() >= 3) {
            // alloc(NAME, SIZE, near) is a cave, not a variable: keep it as code so
            // the normal allocator handles it. Only two-arg allocs are variables.
            codeOut += line; codeOut += '\n'; continue;
        }
        vars.push_back({parts[0], (size_t)size});
    }
    return true;
}

// Replace every whole-word occurrence of a variable name with its address as 0xHEX.
inline std::string substitute_dynamic_vars(std::string code,
                                           const std::vector<std::pair<std::string, uintptr_t>>& map) {
    for (const auto& [name, addr] : map) {
        if (name.empty()) continue;
        size_t at = 0;
        while ((at = code.find(name, at)) != std::string::npos) {
            const bool leftOk = at == 0 || !(isalnum((unsigned char)code[at - 1]) || code[at - 1] == '_');
            const size_t end = at + name.size();
            const bool rightOk = end >= code.size() ||
                                 !(isalnum((unsigned char)code[end]) || code[end] == '_');
            if (!leftOk || !rightOk) { at = end; continue; }
            char hex[32];
            std::snprintf(hex, sizeof(hex), "0x%llX", (unsigned long long)addr);
            code.replace(at, name.size(), hex);
            at += std::strlen(hex);
        }
    }
    return code;
}

// still holds the exact original bytes and no permission/cache debt remains. It
// retires the inert cave and clears the record so the row can be deleted and the
// target detached. Returns false with a reason when it cannot prove that, so a
// real outstanding obligation is never dropped silently.
inline bool force_clear_raw_detour(Target& t, Cheat& c, std::string* error) {
    if (c.kind != 4 || !c.rtReplace.ok) {
        if (error) *error = "not a raw detour with retained undo";
        return false;
    }
    std::vector<uint8_t> current(c.rtReplace.original.size());
    const bool restored = !c.rtReplace.original.empty() &&
        t.read(c.rtReplace.site, current.data(), current.size()) && current == c.rtReplace.original;
    if (!restored) {
        if (error) *error = "the site does not hold the original bytes; the patch is still live";
        return false;
    }
    if (t.write_cleanup_status().pending()) {
        std::string ignored;
        t.retry_write_cleanup(&ignored);
    }
    if (t.write_cleanup_status().pending()) {
        if (error) *error = "permission/cache cleanup is still pending; retry it first";
        return false;
    }
    if (c.rtReplace.cave) t.release_exec(c.rtReplace.cave);   // retire the inert cave
    for (const auto& v : c.rtVars) t.release_exec(v.addr);   // free dynamic variables
    c.rtReplace = ReplaceResult{};
    c.rtVars.clear();
    c.rtApplied = false;
    c.rtRecoveryPending = false;
    c.freeze = false;
    if (error) error->clear();
    return true;
}

inline void reset_code_cheat_state(std::vector<Cheat>& cheats) {
    for (auto& c : cheats) {
        if (!is_code_cheat(c) && c.kind != 3) continue;
        c.rtApplied = false;
        c.rtRecoveryPending = false;
        c.rtPid = 0;
        c.rtSessionID = 0;
        c.rtAddr = 0;
        c.rtOrigLen = 0;
        c.rtScript = ActiveScript{};
        // kind 4 keeps its undo in rtReplace. It must be cleared too: otherwise a
        // re-attached session inherits rtReplace.ok from the dead process, so
        // apply_patch_cheat believes the detour is "already applied" and silently
        // does nothing, and code_cheat_owns_memory stays true for a patch that no
        // longer exists.
        c.rtReplace = ReplaceResult{};
        c.rtVars.clear();
        c.rtError.clear();
    }
}

// Collect the game bytes currently owned by armed code cheats, so arming a new
// one can be refused rather than double-patching the same address (undoing them
// out of order would otherwise restore stale bytes or a dead jump).
inline std::vector<ActiveScript> armed_code_patches(const Target& target, const std::vector<Cheat>& cheats) {
    std::vector<ActiveScript> v;
    for (const auto& c : cheats)
        if (c.kind == 2 && code_cheat_owns_memory(c))
            v.push_back(c.rtScript);
    // An armed raw detour (kind 4) owns the instructions it replaced, so its range
    // must be visible to conflict detection too. Without this, a script or another
    // detour could be armed over the same bytes and undo them out of order.
    for (const auto& c : cheats)
        if (c.kind == 4 && c.rtReplace.ok && !c.rtReplace.original.empty()) {
            ActiveScript raw;
            raw.name = std::string("an armed raw detour (") + c.label + ")";
            raw.restore.push_back({c.rtReplace.site, c.rtReplace.original});
            v.push_back(std::move(raw));
        }
    ActiveScript nops;
    nops.name = "an armed AOB patch cheat";
    for (const auto& c : cheats)
        if (c.kind == 1 && code_cheat_owns_memory(c) && c.rtAddr && c.rtOrigLen > 0)
            nops.restore.push_back({c.rtAddr,
                                    std::vector<uint8_t>(c.rtOrig, c.rtOrig + c.rtOrigLen)});
    if (!nops.restore.empty()) v.push_back(std::move(nops));
    ActiveScript lifetimes;
    lifetimes.name = "target executable lifetime ownership";
    for (const auto& cave : target.exec_allocations())
        lifetimes.allocs.push_back({cave.addr, cave.size, cave.span});
    if (!lifetimes.allocs.empty()) v.push_back(std::move(lifetimes));
    return v;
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
    if (!c.rtRecoveryPending && t.attached() && debugger_process_reserved(t.pid()))
        return fail("debugger or injection ownership is reserved; code intent is paused");

    // ── kind 2: auto-assembler script (code caves) ──
    if (c.kind == 2) {
        if (enable) {
            if (c.rtRecoveryPending) return fail("script undo is pending; retry Disable before enabling again");
            if (c.rtApplied) {
                if (c.script != c.rtScript.source)
                    return fail("active script source changed; Disable the captured original before applying edited source");
                auto session = t.pin_session();
                if (!session || c.rtScript.pid != session.pid() || c.rtScript.sessionID != session.identity() ||
                    session.liveness() != TargetLife::Running) {
                    c.rtApplied = false;
                    c.rtRecoveryPending = true;
                    return fail("applied script belongs to a different, exited or unknown process session");
                }
                return true;
            }
            if (!c.rtScript.restore.empty() || !c.rtScript.allocs.empty())
                return fail("script cleanup still owns memory; Disable it before enabling again");
            if (c.script.empty()) return fail("this cheat has no script");
            AsmResult res;
            ActiveScript act;
            if (!asm_enable(t, c.script, c.label, act, res, false, busy, nullptr, nullptr, c.advanced)) {
                if (!act.restore.empty() || !act.allocs.empty()) {
                    c.rtScript = std::move(act);
                    c.rtRecoveryPending = true;
                    c.rtApplied = false;
                }
                if (err) {
                    *err = res.error;
                    if (res.line > 0) *err += " (line " + std::to_string(res.line) + ")";
                }
                return false;
            }
            c.rtScript = std::move(act);
            c.rtApplied = true;
            c.rtRecoveryPending = false;
            return true;
        }
        if (code_cheat_owns_memory(c)) {
            if (!asm_disable(t, c.rtScript, err)) {
                c.rtRecoveryPending = true;
                c.rtApplied = false;
                return false;
            }
            c.rtScript = ActiveScript{};
            c.rtApplied = false;
            c.rtRecoveryPending = false;
        }
        return true;
    }

    // ── kind 4: raw detour (unproven injection, author's responsibility) ──
    // Resolves the AOB to a unique site, then replaces the whole instructions at
    // that site with the user's assembly through the thread-stopped replace_engine
    // (Zydis boundaries, read-back, exact byte undo). The leaf-function admission
    // does NOT apply here by definition: the author accepted that the injected
    // logic cannot be proven safe. `advanced` must be set to enable.
    if (c.kind == 4) {
        if (enable) {
            if (!c.advanced) return fail("raw detour requires the explicit advanced/unproven acknowledgement");
            if (c.rtRecoveryPending) return fail("raw detour undo is pending; Disable it before enabling again");
            if (c.rtReplace.ok) return true;   // already applied
            if (!t.attached()) return fail("attach to the target before enabling a raw detour");
            if (c.script.empty()) return fail("this raw detour has no code");
            if (c.aob[0] == '\0') return fail("this raw detour has no location pattern");

            std::vector<uint8_t> pattern;
            std::vector<bool> mask;
            if (!parse_aob(c.aob, pattern, mask))
                return fail("the location pattern is not valid hex with optional ?? wildcards");

            uintptr_t lo = 0, hi = 0;
            if (c.module[0] != '\0') {
                std::wstring want;
                for (const char* p = c.module; *p; ++p) want.push_back((wchar_t)(unsigned char)*p);
                for (wchar_t& ch : want) ch = (wchar_t)towlower(ch);
                const auto modules = t.modules();
                for (const auto& m : modules) {
                    std::wstring name = m.name;
                    for (wchar_t& ch : name) ch = (wchar_t)towlower(ch);
                    if (name == want) { lo = m.base; hi = m.base + m.size; break; }
                }
                if (!hi) return fail("the module named for this detour is not loaded");
            }
            size_t matches = 0;
            uintptr_t site = 0;
            // Cache: the runner re-evaluates a not-yet-applied cheat every tick, and
            // a full AOB scan each time is what made the trainer window hitch. If we
            // already resolved this site in THIS session and the bytes are still
            // there, reuse it and skip the scan. A mismatch falls through to a fresh
            // scan (the game may have reloaded), so this never uses a stale address.
            const uint64_t liveSession = t.pin_session().identity();
            if (c.rtAddr && c.rtSessionID == liveSession) {
                std::vector<uint8_t> have(pattern.size());
                if (t.read(c.rtAddr, have.data(), have.size())) {
                    bool same = true;
                    for (size_t k = 0; k < pattern.size(); ++k)
                        if (mask[k] && have[k] != pattern[k]) { same = false; break; }
                    if (same) site = c.rtAddr;
                }
            }
            if (!site) {
                site = t.pattern_find(pattern, mask, lo, hi, 2, true, &matches);
                if (matches == 0) return fail("the location pattern was not found (retry after the game is fully loaded)");
                if (matches > 1 || !site) return fail("the location pattern is not unique; add more bytes to it");
            }

            // Dynamic values: `alloc(NAME, SIZE)` declares a variable the trainer's
            // Value/Apply writes. Allocate each in the target, substitute its address
            // into the code so the author can `mov reg, NAME` and read it, then apply.
            std::vector<DynamicVarSpec> specs;
            std::string baseCode;
            if (!parse_dynamic_allocs(c.script, specs, baseCode, c.rtError)) {
                if (err) *err = c.rtError;
                return fail("invalid dynamic alloc");
            }
            std::vector<Cheat::RtVar> vars;
            std::vector<std::pair<std::string, uintptr_t>> subst;
            for (const auto& spec : specs) {
                const uintptr_t va = t.alloc_exec(site, spec.size);
                if (!va) return fail("could not allocate the dynamic variable in the target");
                Cheat::RtVar v;
                std::snprintf(v.name, sizeof(v.name), "%s", spec.name.c_str());
                v.addr = va;
                v.size = spec.size;
                vars.push_back(v);
                subst.emplace_back(spec.name, va);
            }
            const std::string codeText = substitute_dynamic_vars(baseCode, subst);

            ReplaceResult rep = replace_instructions(t, site, codeText, /*advanced=*/true);
            if (!rep.ok) { if (err) *err = rep.error; return false; }
            c.rtReplace = std::move(rep);
            c.rtVars = std::move(vars);
            // Seed each variable from the cheat's Value before the detour can run,
            // so enabling never briefly forces the value to 0. A non-numeric Value
            // falls back to 999; a value that does not fit the variable is clamped by
            // parse_typed_value's own range check and replaced by 999.
            for (auto& v : c.rtVars) {
                if (v.size < 4) continue;
                int32_t seed = 999;
                int32_t parsed = 0;
                if (parse_typed_value(ScanType::I32, c.value, &parsed, nullptr)) seed = parsed;
                t.write(v.addr, &seed, sizeof(seed));
            }
            c.rtAddr = site;
            c.rtSessionID = liveSession;   // cache key for skipping the rescan
            c.rtPid = t.pin_session().pid();
            c.rtApplied = true;
            c.rtRecoveryPending = false;
            return true;
        }
        if (c.rtReplace.ok) {
            std::string why;
            if (!revert_replacement(t, c.rtReplace, &why)) {
                // Fail-closed, but do not strand the row. The write can report a
                // failure after the original bytes are already back (the journaled
                // write rolls back). If the site provably holds the original bytes
                // and no permission/cache debt remains, the cave is inert: retire it,
                // clear the record, and report the cheat as off. This is a proof, not
                // a guess: we re-read the exact original byte range.
                std::vector<uint8_t> current(c.rtReplace.original.size());
                const bool restored = !c.rtReplace.original.empty() &&
                    t.read(c.rtReplace.site, current.data(), current.size()) &&
                    current == c.rtReplace.original;
                if (restored && t.write_cleanup_status().pending()) {
                    std::string ignored;
                    t.retry_write_cleanup(&ignored);
                }
                const bool clean = !t.write_cleanup_status().pending();
                if (restored && clean) {
                    if (c.rtReplace.cave) t.release_exec(c.rtReplace.cave);   // retire
                    for (const auto& v : c.rtVars) t.release_exec(v.addr);  // free variables
                    c.rtReplace = ReplaceResult{};
                    c.rtVars.clear();
                    c.rtApplied = false;
                    c.rtRecoveryPending = false;
                    c.freeze = false;
                    if (err) *err = "revert reported a failure but the original bytes are restored; "
                                    "ownership cleared";
                    return true;
                }
                c.rtRecoveryPending = true;
                c.rtApplied = false;
                if (err) *err = why.empty() ? "the entry could not be restored" : why;
                return false;
            }
            c.rtReplace = ReplaceResult{};
            for (const auto& v : c.rtVars) t.release_exec(v.addr);   // free variables
            c.rtVars.clear();
            c.rtApplied = false;
            c.rtRecoveryPending = false;
        }
        return true;
    }

    if (c.kind != 1) return fail("not a code-patch cheat");
    if (enable) {
        return fail("NOP patches change instruction boundaries and are not admitted by the restricted verified publisher");
    }
    if (code_cheat_owns_memory(c)) {
        const auto session = t.pin_session();
        if (session && c.rtSessionID == session.identity() && c.rtPid == session.pid() && session.liveness() == TargetLife::Exited) {
            c.rtApplied = c.rtRecoveryPending = false;
            return true;
        }
        return fail("uncertified NOP undo is retained; live bytes cannot be blindly restored");
    }
    return true;
}

// Closing an owner disables freezes and attempts every independent byte undo.
// Failed records remain in their cheats; published cave lifetime stays in Target.
inline bool disable_code_cheats(Target& target, std::vector<Cheat>& cheats, std::string* error = nullptr) {
    if (error) error->clear();
    auto session = target.pin_session();
    for (auto& c : cheats) c.freeze = false;
    bool complete = true;
    for (auto& c : cheats) {
        if (!code_cheat_owns_memory(c)) continue;
        std::string why;
        if (!apply_patch_cheat(target, c, false, &why)) {
            complete = false;
            c.rtError = why;
            if (error && error->empty()) *error = std::string(c.label) + ": " + why;
        }
    }
    return complete;
}

// Hotkeys. `Cheat::hotkey` packs a VK code in the low byte and Win32 modifier
// bits (MOD_ALT=1, MOD_CONTROL=2, MOD_SHIFT=4) in the next nibble. Packing keeps
// one serialized field, so older rows (bare VK, no modifiers) still load.
inline int hk_pack(int mods, int vk) { return (vk & 0xFF) | ((mods & 0x0F) << 8); }
inline int hk_vk_of(int hotkey) { return hotkey & 0xFF; }
inline int hk_mods_of(int hotkey) { return (hotkey >> 8) & 0x0F; }

// Key choices offered by the UI (index -> VK). Index 0 = none.
inline int hk_key_vk(int index) {
    if (index <= 0) return 0;
    if (index <= 12) return VK_F1 + (index - 1);          // F1..F12
    if (index <= 21) return VK_NUMPAD1 + (index - 13);    // Numpad 1..9
    return 0;
}
inline int hk_key_index(int vk) {
    if (vk >= VK_F1 && vk <= VK_F12) return vk - VK_F1 + 1;
    if (vk >= VK_NUMPAD1 && vk <= VK_NUMPAD9) return 13 + (vk - VK_NUMPAD1);
    return 0;
}
// Modifier choices (index -> Win32 MOD_*). Index 0 = none.
inline int hk_mods_value(int index) {
    static const int mods[] = {0, MOD_CONTROL, MOD_ALT, MOD_SHIFT,
                               MOD_CONTROL | MOD_ALT, MOD_CONTROL | MOD_SHIFT,
                               MOD_ALT | MOD_SHIFT, MOD_CONTROL | MOD_ALT | MOD_SHIFT};
    return (index >= 0 && index < 8) ? mods[index] : 0;
}
inline int hk_mods_index(int mods) {
    for (int i = 0; i < 8; ++i) if (hk_mods_value(i) == (mods & 0x0F)) return i;
    return 0;
}

// Returns the index of an earlier cheat that already uses the same non-zero
// hotkey, or -1 when this key is free. RegisterHotKey silently fails on a
// duplicate, so the UI must be able to name the owner instead of dropping the
// binding.
inline int hotkey_owner(const std::vector<int>& keys, size_t index) {
    if (index >= keys.size() || keys[index] == 0) return -1;
    for (size_t i = 0; i < index; ++i)
        if (keys[i] == keys[index]) return static_cast<int>(i);
    return -1;
}

// Every index whose hotkey duplicates an earlier one. Used for a one-line
// conflict summary after a binding changes.
inline std::vector<int> hotkey_conflicts(const std::vector<int>& keys) {
    std::vector<int> conflicts;
    for (size_t i = 0; i < keys.size(); ++i)
        if (hotkey_owner(keys, i) >= 0) conflicts.push_back(static_cast<int>(i));
    return conflicts;
}

// Human-readable packed hotkey, e.g. "Ctrl+F1", "Alt+Numpad3", or "none".
inline std::string hk_name(int hotkey) {
    if (!hotkey) return "none";
    const int vk = hk_vk_of(hotkey);
    std::string text;
    const int mods = hk_mods_of(hotkey);
    if (mods & MOD_CONTROL) text += "Ctrl+";
    if (mods & MOD_ALT) text += "Alt+";
    if (mods & MOD_SHIFT) text += "Shift+";
    char key[16] = "?";
    if (vk >= VK_F1 && vk <= VK_F12) std::snprintf(key, sizeof(key), "F%d", vk - VK_F1 + 1);
    else if (vk >= VK_NUMPAD1 && vk <= VK_NUMPAD9) std::snprintf(key, sizeof(key), "Numpad%d", vk - VK_NUMPAD1 + 1);
    text += key;
    return text;
}

// .hexforge text format (one source of truth):
//   HEXFORGE1
//   #TITLE=<title>
//   #TARGET=<exe name>
//   <label>|<addr hex>|<type>|<value>|<freeze 0/1>|<hotkey vk>|<mode 0/1>
std::string serialize_trainer(const TrainerDoc& doc);
// Failure leaves `out` unchanged, including metadata, image and runtime state.
bool parse_trainer(const std::string& text, TrainerDoc& out, std::string* error = nullptr);

// Overlay embedding: an exported trainer .exe carries its TrainerDoc appended
// to the end of the file. v1 is text-only; v2 also carries the cover image:
//   v1: [text][u64 len]["HXFTRN1"]
//   v2: [text][image][u64 textLen][u64 imageLen]["HXFTRN2"]
// read_embedded_trainer understands both.
extern const char kTrainerMagic[8];    // "HXFTRN1"
extern const char kTrainerMagic2[8];   // "HXFTRN2"
bool read_embedded_trainer(TrainerDoc& out, const std::wstring& exe_path = {}, std::string* error = nullptr);
bool append_trainer_overlay(const std::wstring& exe_path, const TrainerDoc& doc, std::string* error = nullptr);
bool export_trainer(const std::wstring& output, const std::wstring& runner, const TrainerDoc& doc,
                    std::string* error = nullptr);

} // namespace hx
