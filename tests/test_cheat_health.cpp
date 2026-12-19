// test_cheat_health.cpp — cheat health + versioning: healthy, changed bytes,
// missing AOB, suggestion, back-compat (ADR-032).
#include "test_trainer.hpp"
#include "../tool/cheat_health.hpp"

#include <cstring>
#include <memory>
#include <string>
#include <vector>
#include <windows.h>

namespace {

constexpr uintptr_t kHealthBase = 0x500000;
constexpr size_t kHealthPage = 0x1000;
constexpr DWORD kHealthPid = 888;

struct HealthFake {
    std::vector<uint8_t> bytes;
    std::vector<hx::ModuleEntry> modules;
    uint32_t stamp = 0x11223344;
    bool available = true;
};

struct HealthFakeState : std::enable_shared_from_this<HealthFakeState> {
    HealthFake fake;
    HANDLE handle = (HANDLE)(uintptr_t)0x6000;
    static HealthFakeState& self(void* c) { return *static_cast<HealthFakeState*>(c); }
    static HANDLE open_proc(void* c, DWORD, BOOL, DWORD pid) noexcept {
        auto& s = self(c);
        if (!s.fake.available || pid != kHealthPid) { SetLastError(ERROR_ACCESS_DENIED); return nullptr; }
        return s.handle;
    }
    static BOOL close_handle(void*, HANDLE) noexcept { return TRUE; }
    static DWORD wait_proc(void* c, HANDLE) noexcept { return self(c).fake.available ? WAIT_TIMEOUT : WAIT_OBJECT_0; }
    static DWORD last_error(void*) noexcept { return GetLastError(); }
    static void sys_info(void*, SYSTEM_INFO* si) noexcept {
        *si = {};
        si->dwPageSize = (DWORD)kHealthPage;
        si->dwAllocationGranularity = 0x10000;
        si->lpMinimumApplicationAddress = (LPVOID)kHealthBase;
        si->lpMaximumApplicationAddress = (LPVOID)(kHealthBase + 0x10000 - 1);
    }
    static void native_info(void* c, SYSTEM_INFO* si) noexcept {
        sys_info(c, si);
        si->wProcessorArchitecture = PROCESSOR_ARCHITECTURE_AMD64;
    }
    static SIZE_T query(void*, HANDLE, LPCVOID a, MEMORY_BASIC_INFORMATION* mbi, SIZE_T n) noexcept {
        if (!mbi || n < sizeof(*mbi)) return 0;
        *mbi = {};
        uintptr_t addr = (uintptr_t)a;
        if (addr < kHealthBase || addr >= kHealthBase + 0x10000) return 0;
        mbi->BaseAddress = (LPVOID)kHealthBase;
        mbi->RegionSize = 0x10000;
        mbi->State = MEM_COMMIT;
        mbi->Protect = PAGE_EXECUTE_READWRITE;
        mbi->Type = MEM_IMAGE;
        mbi->AllocationBase = (LPVOID)kHealthBase;
        mbi->AllocationProtect = PAGE_EXECUTE_READWRITE;
        return sizeof(*mbi);
    }
    static BOOL read_mem(void* c, HANDLE, LPCVOID a, LPVOID out, SIZE_T n, SIZE_T* got) noexcept {
        auto& b = self(c).fake.bytes;
        uintptr_t addr = (uintptr_t)a;
        if (addr < kHealthBase || addr - kHealthBase > b.size() || n > b.size() - (addr - kHealthBase)) return FALSE;
        memcpy(out, b.data() + (addr - kHealthBase), n);
        if (got) *got = n;
        return TRUE;
    }
    static BOOL prot_mem(void*, HANDLE, LPVOID, SIZE_T, DWORD, DWORD*) noexcept { return FALSE; }
    static BOOL write_mem(void*, HANDLE, LPVOID, LPCVOID, SIZE_T, SIZE_T*) noexcept { return FALSE; }
    static BOOL flush(void*, HANDLE, LPCVOID, SIZE_T) noexcept { return TRUE; }
    static LPVOID alloc(void*, HANDLE, LPVOID, SIZE_T, DWORD, DWORD) noexcept { return nullptr; }
    static BOOL free_mem(void*, HANDLE, LPVOID, SIZE_T, DWORD) noexcept { return TRUE; }
    static BOOL wow(void*, HANDLE, BOOL* out) noexcept { *out = FALSE; return TRUE; }
    static std::vector<hx::ModuleEntry> modules(void* c, HANDLE, DWORD) { return self(c).fake.modules; }
    hx::TargetOps ops() {
        hx::TargetOps o;
        o.context = shared_from_this();
        o.open_process = open_proc;
        o.close_handle = close_handle;
        o.wait_process = wait_proc;
        o.last_error = last_error;
        o.system_info = sys_info;
        o.native_system_info = native_info;
        o.query_memory = query;
        o.protect_memory = prot_mem;
        o.read_memory = read_mem;
        o.write_memory = write_mem;
        o.flush_cache = flush;
        o.alloc_memory = alloc;
        o.free_memory = free_mem;
        o.is_wow64 = wow;
        o.enumerate_modules = modules;
        o.enumerate_modules_checked = [](void* c, HANDLE h, DWORD pid, std::vector<hx::ModuleEntry>& out, size_t cap) {
            if (!cap) return false;
            out = modules(c, h, pid);
            return !out.empty();
        };
        return o;
    }
};

void write_u32(std::vector<uint8_t>& b, size_t off, uint32_t v) { memcpy(b.data() + off, &v, 4); }

// Build a minimal PE header at base+0 with TimeDateStamp / SizeOfImage.
void init_pe(std::vector<uint8_t>& b, uint32_t stamp, uint32_t imageSize) {
    b[0] = 'M';
    b[1] = 'Z';
    write_u32(b, 0x3C, 0x80);
    memcpy(b.data() + 0x80, "PE\0\0", 4);
    write_u32(b, 0x80 + 8, stamp);
    write_u32(b, 0x80 + 24 + 56, imageSize);
}

} // namespace

void test_cheat_health(const std::function<void(bool, const std::string&)>& check) {
    auto state = std::make_shared<HealthFakeState>();
    state->fake.bytes.assign(0x10000, 0x90);
    state->fake.modules = {{L"game.exe", kHealthBase, 0x10000, L"game.exe"}};
    init_pe(state->fake.bytes, state->fake.stamp, 0x10000);
    // A known code sequence at base+0x1000.
    const uint8_t sig[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20};
    memcpy(state->fake.bytes.data() + 0x1000, sig, sizeof(sig));

    hx::Target target(state->ops());
    std::string error;
    check(target.attach(kHealthPid, error), "health: fake target attaches: " + error);

    // capture_cheat_version fills build metadata + matched bytes.
    {
        hx::Cheat c;
        c.kind = 1;
        snprintf(c.label, sizeof(c.label), "nop sig");
        snprintf(c.aob, sizeof(c.aob), "48 89 5C 24 08 57 48 83 EC ??");
        hx::CheatVersion v;
        bool capOk = hx::capture_cheat_version(target, c, v, &error);
        size_t pfCount = 0;
        std::vector<uint8_t> pat;
        std::vector<bool> msk;
        hx::parse_aob(c.aob, pat, msk);
        uintptr_t pf = target.pattern_find(pat, msk, 0, 0, 2, true, &pfCount);
        std::string dbg = std::string("capOk=") + (capOk ? "1" : "0") + " err=" + error +
                          " present=" + (v.present ? "1" : "0") + " stamp=" + std::to_string((unsigned long)v.moduleTimeDateStamp) +
                          " aob=" + std::to_string(v.aob.size()) + " bytes=" + std::to_string(v.bytesAtMatch.size()) +
                          " pf=" + std::to_string((unsigned long long)pf) + " pfc=" + std::to_string(pfCount) +
                          " mods=" + std::to_string(target.modules().size());
        check(capOk && v.present &&
              v.moduleTimeDateStamp == state->fake.stamp && v.moduleSizeOfImage == 0x10000 &&
              v.aob.size() == sizeof(sig) && v.bytesAtMatch.size() == sizeof(sig) &&
              memcmp(v.bytesAtMatch.data(), sig, sizeof(sig)) == 0,
              "health: capture records build stamp, AOB mask and matched bytes " + dbg);
        c.version = v;

        // Healthy: unchanged target.
        auto report = hx::validate_cheat_health(target, c, 0);
        check(report.health == hx::CheatHealth::Healthy && report.hasLive &&
              report.liveSite == kHealthBase + 0x1000 && report.diffOffset == SIZE_MAX &&
              !report.buildChanged,
              "health: unchanged build and bytes report healthy");

        // Changed bytes at the same AOB match.
        const uint8_t sig2[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x24};
        memcpy(state->fake.bytes.data() + 0x1000, sig2, sizeof(sig2));
        report = hx::validate_cheat_health(target, c, 0);
        check(report.health == hx::CheatHealth::Changed && report.diffOffset == 9 &&
              report.newBytes.size() == sizeof(sig) && report.newBytes[9] == 0x24,
              "health: changed bytes at the match report changed with diff offset and new bytes");
        check(!report.suggestedAob.empty() && report.suggestedAob == report.newBytes &&
              report.suggestedAobText.find("24") != std::string::npos,
              "health: a replacement AOB is suggested (current live bytes)");

        // Missing AOB: pattern no longer present.
        state->fake.bytes[0x1001] = 0xCC;
        state->fake.bytes[0x1000] = 0xCC;
        report = hx::validate_cheat_health(target, c, 0);
        check(report.health == hx::CheatHealth::Broken &&
              report.detail.find("no longer matches") != std::string::npos && !report.hasLive,
              "health: a missing AOB reports broken (signature missing)");

        // Restore for build-change tests.
        memcpy(state->fake.bytes.data() + 0x1000, sig, sizeof(sig));
    }

    // Build change banner: stamp differs from recorded.
    {
        hx::Cheat c;
        c.kind = 1;
        snprintf(c.label, sizeof(c.label), "nop sig");
        snprintf(c.aob, sizeof(c.aob), "48 89 5C 24 08 57 48 83 EC ??");
        hx::CheatVersion v;
        hx::capture_cheat_version(target, c, v, &error);
        c.version = v;
        init_pe(state->fake.bytes, 0x55667788u, 0x10000);
        auto report = hx::validate_cheat_health(target, c, 0);
        check(report.buildChanged && report.liveTimeDateStamp == 0x55667788u &&
              report.health == hx::CheatHealth::Changed &&
              report.detail.find("build changed") != std::string::npos,
              "health: differing module TimeDateStamp reports a game build change");
        hx::TrainerDoc doc;
        doc.cheats.push_back(c);
        auto summary = hx::validate_trainer_health(target, doc);
        check(summary.moduleBuildChanged && summary.recordedTimeDateStamp == state->fake.stamp &&
              summary.liveTimeDateStamp == 0x55667788u && summary.reports.size() == 1,
              "health: trainer summary flags the game version change banner");
        init_pe(state->fake.bytes, state->fake.stamp, 0x10000);
    }

    // Suggestion near-match: bytes moved/shifted slightly in the window.
    {
        std::vector<uint8_t> oldBytes = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
        // Place a near-match at base+0x2004 inside a 4KB window.
        auto& image = state->fake.bytes;
        std::vector<uint8_t> nearBytes = oldBytes;
        nearBytes[3] = 0x99;  // one byte differs (7/8 same)
        memcpy(image.data() + 0x2004, nearBytes.data(), nearBytes.size());
        auto suggestion = hx::suggest_replacement_aob(target, oldBytes, kHealthBase + 0x2000, 0x400);
        bool matchesNear = suggestion.size() == oldBytes.size();
        if (matchesNear) {
            size_t same = 0;
            for (size_t k = 0; k < suggestion.size(); ++k) if (suggestion[k] == nearBytes[k]) ++same;
            matchesNear = same == nearBytes.size();
        }
        check(matchesNear, "health: suggestion finds the near-match bytes in the bounded window");
    }

    // Back-compat: old document without #VERSION loads with health unknown.
    {
        hx::TrainerDoc old;
        old.title = "legacy";
        hx::Cheat c;
        c.kind = 1;
        snprintf(c.label, sizeof(c.label), "legacy nop");
        snprintf(c.aob, sizeof(c.aob), "48 89 5C 24 08 57 48 83 EC 20");
        snprintf(c.value, sizeof(c.value), "3");
        old.cheats.push_back(c);
        std::string text = hx::serialize_trainer(old);
        check(text.find("#VERSION=") == std::string::npos,
              "health: a cheat without a version record emits no #VERSION block");
        hx::TrainerDoc loaded;
        check(hx::parse_trainer(text, loaded) && loaded.cheats.size() == 1 &&
              !loaded.cheats[0].version.present,
              "health: old document loads without a version record");
        auto report = hx::validate_cheat_health(target, loaded.cheats[0], 0);
        check(report.health == hx::CheatHealth::Unknown &&
              report.detail.find("no recorded version") != std::string::npos,
              "health: old document without #VERSION loads with health unknown");

        // Round-trip with a version record.
        hx::CheatVersion v;
        check(hx::capture_cheat_version(target, loaded.cheats[0], v, &error), "health: capture for round trip");
        v.tag = "v-gold";
        loaded.cheats[0].version = v;
        std::string withVersion = hx::serialize_trainer(loaded);
        check(withVersion.find("#VERSION=") != std::string::npos,
              "health: a cheat with a version record serializes #VERSION");
        hx::TrainerDoc parsed;
        check(hx::parse_trainer(withVersion, parsed) && parsed.cheats.size() == 1 &&
              parsed.cheats[0].version.present && parsed.cheats[0].version.tag == "v-gold" &&
              parsed.cheats[0].version.moduleTimeDateStamp == v.moduleTimeDateStamp &&
              parsed.cheats[0].version.bytesAtMatch == v.bytesAtMatch &&
              parsed.cheats[0].version.aob == v.aob && parsed.cheats[0].version.aobMask == v.aobMask,
              "health: #VERSION round-trips tag, stamps, AOB mask and matched bytes");

        // Truncated garbage row does not change old back-compat for non-version docs.
        hx::TrainerDoc legacy;
        check(hx::parse_trainer("HEXFORGE1\nplain|1000|2|7|0|0|0||0|0|\n", legacy) &&
              legacy.cheats.size() == 1 && !legacy.cheats[0].version.present,
              "health: minimal legacy row still parses with no version record");
    }

    // Script cheat pauses; value cheat health is build match.
    {
        hx::Cheat script;
        script.kind = 2;
        snprintf(script.label, sizeof(script.label), "script");
        script.script = "nop";
        auto r1 = hx::validate_cheat_health(target, script, 0);
        check(r1.health == hx::CheatHealth::Unknown, "health: script without version is unknown");
        hx::CheatVersion v;
        hx::capture_cheat_version(target, script, v, &error);
        script.version = v;
        r1 = hx::validate_cheat_health(target, script, 0);
        check(r1.health == hx::CheatHealth::Paused, "health: script with matching build is paused (not falsely healthy)");
        hx::Cheat value;
        value.kind = 0;
        value.addr = kHealthBase + 0x3000;
        snprintf(value.label, sizeof(value.label), "value");
        hx::capture_cheat_version(target, value, v, &error);
        value.version = v;
        auto r2 = hx::validate_cheat_health(target, value, 0);
        check(r2.health == hx::CheatHealth::Healthy, "health: value cheat metadata matches -> healthy");

        // Kind 5 Lua cheat: unknown without version, paused (never falsely healthy) with matching build.
        hx::Cheat lua;
        lua.kind = 5;
        snprintf(lua.label, sizeof(lua.label), "lua cheat");
        lua.script = "umf.log('hi')";
        auto rl0 = hx::validate_cheat_health(target, lua, 0);
        check(rl0.health == hx::CheatHealth::Unknown, "health: Lua cheat without version is unknown");
        hx::capture_cheat_version(target, lua, v, &error);
        lua.version = v;
        auto rl1 = hx::validate_cheat_health(target, lua, 0);
        check(rl1.health == hx::CheatHealth::Paused, "health: Lua cheat with matching build is paused");

        // All-wildcard AOB must be refused explicitly both at validation and in #VERSION parsing.
        hx::Cheat wild;
        wild.kind = 1;
        snprintf(wild.label, sizeof(wild.label), "wild");
        snprintf(wild.aob, sizeof(wild.aob), "?? ?? ?? ??");
        auto rw = hx::validate_cheat_health(target, wild, 0);
        check(rw.health == hx::CheatHealth::Broken && rw.detail.find("fixed byte") != std::string::npos,
              "health: all-wildcard AOB is refused with an explicit fixed-byte error");
        hx::TrainerDoc badVerDoc;
        std::string parseErr;
        check(!hx::parse_trainer("HEXFORGE1\n#VERSION=0|tag|1|2|3|?? ?? ?? ??|90 90 90 90\n"
                                 "wild|0|2|3|0|0|0||0|1|?? ?? ?? ??|\n", badVerDoc, &parseErr) &&
              parseErr.find("fixed byte") != std::string::npos,
              "health: #VERSION with an all-wildcard AOB is refused by parse_trainer");
        check(!hx::parse_trainer("HEXFORGE1\n#LAYOUT=1|1|160|30|6|FF7D5CFF|-1:0:0\n"
                                 "plain|1000|2|7|0|0|0||0|0|\n", badVerDoc, &parseErr),
              "trainer: negative cheat index in #LAYOUT is refused instead of wrapping to SIZE_MAX");

        // capture_cheat_version must reject an all-wildcard AOB before reading PE headers,
        // even when the target module list is empty / unreadable.
        {
            auto savedMods = state->fake.modules;
            state->fake.modules.clear();
            hx::CheatVersion wv;
            std::string werr;
            check(!hx::capture_cheat_version(target, wild, wv, &werr) &&
                  werr.find("fixed byte") != std::string::npos,
                  "health: capture_cheat_version rejects all-wildcard AOB before PE header read");
            state->fake.modules = savedMods;
        }

        // When a non-.exe module precedes the main .exe (even with an unreadable base),
        // capture_cheat_version must prefer the main .exe PE header.
        {
            auto savedMods = state->fake.modules;
            state->fake.modules = {
                {L"hexforge-runtime-deadbeef.dll", kHealthBase + 0x90000, 0x1000, L"hexforge-runtime-deadbeef.dll"},
                {L"game.exe", kHealthBase, 0x10000, L"game.exe"}
            };
            hx::Cheat c;
            c.kind = 1;
            snprintf(c.label, sizeof(c.label), "exe pref");
            snprintf(c.aob, sizeof(c.aob), "48 89 5C 24 08 57 48 83 EC ??");
            hx::CheatVersion ev;
            std::string eerr;
            check(hx::capture_cheat_version(target, c, ev, &eerr) && ev.present &&
                  ev.moduleTimeDateStamp == state->fake.stamp && ev.moduleSizeOfImage == 0x10000,
                  "health: capture_cheat_version prefers the main .exe module over leading DLLs");
            state->fake.modules = savedMods;
        }
    }

    target.detach();
}
