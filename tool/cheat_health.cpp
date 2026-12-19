// cheat_health.cpp — live validation, version records, and AOB suggestion.
#include "cheat_health.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <windows.h>

namespace hx {

namespace {

bool is_writable_protect(uint32_t protect) {
    if (protect & PAGE_GUARD) return false;
    const uint32_t b = protect & 0xFF;
    return b == PAGE_READWRITE || b == PAGE_WRITECOPY ||
           b == PAGE_EXECUTE_READWRITE || b == PAGE_EXECUTE_WRITECOPY;
}

bool ends_with_exe(const std::wstring& name) {
    if (name.size() < 4) return false;
    return _wcsicmp(name.c_str() + name.size() - 4, L".exe") == 0;
}

bool ends_with_exe_utf8(const std::string& name) {
    if (name.size() < 4) return false;
    return _stricmp(name.c_str() + name.size() - 4, ".exe") == 0;
}

const ModuleEntry* find_module_case(const std::vector<ModuleEntry>& modules, const std::string& name) {
    if (name.empty()) {
        for (const auto& m : modules) if (ends_with_exe(m.name)) return &m;
        return modules.empty() ? nullptr : &modules.front();
    }
    std::wstring want;
    for (char c : name) want.push_back((wchar_t)(unsigned char)c);
    for (auto& c : want) c = (wchar_t)towlower(c);
    for (const auto& m : modules) {
        std::wstring have = m.name;
        for (auto& c : have) c = (wchar_t)towlower(c);
        if (have == want) return &m;
    }
    return nullptr;
}

std::string utf8_from_wide(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

// A cheat's AOB is the recorded `aob` field for kind 1/4; for kind 2 scripts
// there is no direct pattern, so it stays Paused. Value/pointer cheats carry
// only build metadata (health by build match, otherwise Unknown).
bool aob_has_fixed_byte(const std::vector<bool>& mask) {
    for (bool m : mask) if (m) return true;
    return false;
}

const char* cheat_module_name(const Cheat& c) {
    return c.kind == 4 && c.module[0] ? c.module : "";
}

bool read_pe_build(const Target& target, const ModuleEntry& m, uint32_t& stamp,
                   uint32_t& imageSize, uint32_t& hash32) {
    uint8_t dos[64] = {};
    if (!target.read(m.base, dos, sizeof(dos))) return false;
    if (dos[0] != 'M' || dos[1] != 'Z') return false;
    uint32_t lfanew = 0;
    memcpy(&lfanew, dos + 0x3C, 4);
    if (lfanew < 0x40 || lfanew > 0x4000) return false;
    uint8_t nt[264] = {};
    if (!target.read(m.base + lfanew, nt, sizeof(nt))) return false;
    if (memcmp(nt, "PE\0\0", 4) != 0) return false;
    memcpy(&stamp, nt + 8, 4);
    memcpy(&imageSize, nt + 24 + 56, 4);
    // Hash a bounded prefix of the image headers + first pages (stable id).
    const size_t hashLen = std::min<size_t>(m.size, 64u * 1024u);
    std::vector<uint8_t> prefix(hashLen);
    if (hashLen && target.read(m.base, prefix.data(), hashLen)) hash32 = hash_bytes32(prefix.data(), prefix.size());
    else hash32 = 0;
    return true;
}

} // namespace

uint32_t hash_bytes32(const uint8_t* data, size_t size) noexcept {
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < size; ++i) {
        hash ^= data[i];
        hash *= 16777619u;
    }
    return hash;
}

const char* cheat_health_name(CheatHealth health) noexcept {
    switch (health) {
        case CheatHealth::Healthy: return "healthy";
        case CheatHealth::Changed: return "changed";
        case CheatHealth::Broken: return "broken";
        case CheatHealth::Paused: return "paused";
        case CheatHealth::Unknown: return "unknown";
    }
    return "unknown";
}

TargetBuildInfo read_target_build_info(const Target& target, const std::string& module) {
    TargetBuildInfo info;
    if (!target.attached()) return info;
    auto modules = target.modules();
    const ModuleEntry* m = find_module_case(modules, module);
    if (!m) return info;
    info.moduleName = utf8_from_wide(m->name);
    if (read_pe_build(target, *m, info.timeDateStamp, info.sizeOfImage, info.exeHash32)) info.known = true;
    return info;
}

std::vector<ModuleBuildStamp> read_all_module_builds(const Target& target) {
    std::vector<ModuleBuildStamp> out;
    if (!target.attached()) return out;
    auto modules = target.modules();
    if (modules.empty()) {
        Sleep(10);
        modules = target.modules();
    }
    if (modules.size() > 512) modules.resize(512);
    for (const auto& m : modules) {
        ModuleBuildStamp s;
        s.moduleName = utf8_from_wide(m.name);
        s.base = m.base;
        if (read_pe_build(target, m, s.timeDateStamp, s.sizeOfImage, s.exeHash32)) s.known = true;
        out.push_back(std::move(s));
    }
    return out;
}

static TargetBuildInfo build_from_stamps(const std::vector<ModuleBuildStamp>& builds,
                                         const std::string& module) {
    TargetBuildInfo info;
    const ModuleBuildStamp* chosen = nullptr;
    if (module.empty()) {
        for (const auto& b : builds) {
            if (b.known && ends_with_exe_utf8(b.moduleName)) { chosen = &b; break; }
        }
        if (!chosen) {
            for (const auto& b : builds) {
                if (b.known) { chosen = &b; break; }
            }
        }
        if (!chosen && !builds.empty()) chosen = &builds.front();
    } else {
        std::wstring want;
        for (char c : module) want.push_back((wchar_t)(unsigned char)c);
        for (auto& c : want) c = (wchar_t)towlower(c);
        for (const auto& b : builds) {
            std::wstring have;
            for (char c : b.moduleName) have.push_back((wchar_t)(unsigned char)c);
            for (auto& c : have) c = (wchar_t)towlower(c);
            if (have == want) { chosen = &b; break; }
        }
    }
    if (chosen && chosen->known) {
        info.known = true;
        info.timeDateStamp = chosen->timeDateStamp;
        info.sizeOfImage = chosen->sizeOfImage;
        info.exeHash32 = chosen->exeHash32;
        info.moduleName = chosen->moduleName;
    }
    return info;
}

bool capture_cheat_version(const Target& target, const Cheat& cheat, CheatVersion& out,
                           std::string* error, const std::vector<ModuleBuildStamp>* builds) {
    if (error) error->clear();
    if (!target.attached()) {
        if (error) *error = "attach to a target first";
        return false;
    }
    // Validate AOB patterns before reading target PE headers so invalid or
    // all-wildcard patterns always report the exact pattern refusal first.
    std::vector<uint8_t> pattern;
    std::vector<bool> mask;
    const bool hasAob = cheat.aob[0] != '\0';
    if (hasAob) {
        if (!parse_aob(cheat.aob, pattern, mask)) {
            if (error) *error = "AOB pattern is not valid hex with ?? wildcards";
            return false;
        }
        if (!aob_has_fixed_byte(mask)) {
            if (error) *error = "AOB pattern must contain at least one fixed byte";
            return false;
        }
    }
    TargetBuildInfo build = builds ? build_from_stamps(*builds, cheat_module_name(cheat))
                                   : read_target_build_info(target, cheat_module_name(cheat));
    if (!build.known) {
        if (error) *error = "could not read the target module PE build header";
        return false;
    }
    CheatVersion v;
    v.present = true;
    v.tag = "build-" + std::to_string((unsigned long)build.timeDateStamp);
    v.moduleTimeDateStamp = build.timeDateStamp;
    v.moduleSizeOfImage = build.sizeOfImage;
    v.exeHash32 = build.exeHash32;
    if (hasAob) {
        v.aob = pattern;
        v.aobMask.reserve(mask.size());
        for (bool m : mask) v.aobMask.push_back(m ? 1 : 0);
        uintptr_t site = 0;
        size_t count = 0;
        site = target.pattern_find(pattern, mask, 0, 0, 2, true, &count);
        if (site && count == 1) {
            v.bytesAtMatch.assign(pattern.size(), 0);
            if (!target.read(site, v.bytesAtMatch.data(), v.bytesAtMatch.size())) v.bytesAtMatch.clear();
        }
    }
    out = std::move(v);
    return true;
}

std::vector<uint8_t> suggest_replacement_aob(const Target& target,
                                             const std::vector<uint8_t>& oldBytes,
                                             uintptr_t oldSite, size_t window) {
    std::vector<uint8_t> suggestion;
    if (!target.attached() || oldBytes.size() < 2) return suggestion;
    // Look at a bounded window around the recorded site for a close match: keep
    // the recorded bytes as a template and find the best alignment where at
    // least half the bytes still agree (the game was rebuilt, not redesigned).
    if (!oldSite || window == 0) return suggestion;
    const size_t len = oldBytes.size();
    const uintptr_t start = oldSite > window ? oldSite - window : oldSite;
    std::vector<uint8_t> buffer(window * 2 + len);
    size_t got = 0;
    for (uintptr_t at = start; at < start + window * 2; at += 0x1000) {
        uint8_t page[0x1000];
        if (target.read(at, page, sizeof(page))) {
            const size_t copy = std::min<size_t>(sizeof(page), buffer.size() - got);
            memcpy(buffer.data() + got, page, copy);
            got += copy;
        } else {
            got += std::min<size_t>(0x1000, buffer.size() - got);
        }
        if (got >= buffer.size()) break;
    }
    buffer.resize(got);
    if (buffer.size() < len) return suggestion;
    size_t bestAt = SIZE_MAX, bestScore = 0;
    for (size_t i = 0; i + len <= buffer.size(); ++i) {
        size_t same = 0;
        for (size_t k = 0; k < len; ++k) if (buffer[i + k] == oldBytes[k]) ++same;
        if (same > bestScore) { bestScore = same; bestAt = i; }
    }
    if (bestAt != SIZE_MAX && bestScore >= (len + 1) / 2 && bestScore < len) {
        suggestion.assign(buffer.begin() + bestAt, buffer.begin() + bestAt + len);
    }
    return suggestion;
}

std::string format_aob_bytes(const std::vector<uint8_t>& bytes) {
    std::string out;
    char b[4];
    for (size_t i = 0; i < bytes.size(); ++i) {
        snprintf(b, sizeof(b), "%02X", bytes[i]);
        if (i) out.push_back(' ');
        out += b;
    }
    return out;
}

CheatHealthReport validate_cheat_health(const Target& target, const Cheat& cheat, size_t index,
                                         const std::vector<ModuleBuildStamp>* builds) {
    CheatHealthReport r;
    r.index = index;
    r.health = CheatHealth::Unknown;
    if (!target.attached()) {
        r.detail = "waiting for target attach";
        return r;
    }
    if (!cheat.version.present) {
        // Old documents without #VERSION load with health "unknown". If the
        // cheat has an AOB we can still tell whether the live pattern matches
        // without claiming it is healthy against a recorded build.
        if (cheat.aob[0] && (cheat.kind == 1 || cheat.kind == 4)) {
            std::vector<uint8_t> pattern;
            std::vector<bool> mask;
            if (!parse_aob(cheat.aob, pattern, mask)) {
                r.health = CheatHealth::Broken;
                r.detail = "AOB pattern is not valid hex with ?? wildcards";
                return r;
            }
            if (!aob_has_fixed_byte(mask)) {
                r.health = CheatHealth::Broken;
                r.detail = "AOB pattern must contain at least one fixed byte";
                return r;
            }
            size_t count = 0;
            uintptr_t site = target.pattern_find(pattern, mask, 0, 0, 2, true, &count);
            if (!site || count == 0) {
                r.health = CheatHealth::Broken;
                r.detail = "AOB has no match in executable memory";
                return r;
            }
            if (count > 1) {
                r.health = CheatHealth::Changed;
                r.detail = "AOB matches more than one place (" + std::to_string(count) + ")";
                r.hasLive = true;
                r.liveSite = site;
                r.oldAob = pattern;
                return r;
            }
            r.hasLive = true;
            r.liveSite = site;
            r.oldAob = pattern;
            r.newBytes.assign(pattern.size(), 0);
            if (target.read(site, r.newBytes.data(), r.newBytes.size())) {
                bool equal = true;
                for (size_t k = 0; k < pattern.size(); ++k)
                    if (mask[k] && r.newBytes[k] != pattern[k]) { equal = false; break; }
                r.health = equal ? CheatHealth::Unknown : CheatHealth::Changed;
                r.detail = equal ? "AOB matches; no recorded version to compare (unknown)"
                                 : "AOB matches with different bytes; no recorded version";
            } else {
                r.health = CheatHealth::Broken;
                r.detail = "could not read the matched site";
            }
            return r;
        }
        r.health = CheatHealth::Unknown;
        r.detail = cheat.kind == 2 ? "no recorded version; script cheats need a live apply to check"
                 : cheat.kind == 5 ? "no recorded version; Lua cheats run in the runtime sandbox"
                                   : "no recorded version in this document";
        return r;
    }

    // A version record exists: check the build and (for AOB cheats) bytes.
    TargetBuildInfo live = builds ? build_from_stamps(*builds, cheat_module_name(cheat))
                                  : read_target_build_info(target, cheat_module_name(cheat));
    if (!live.known) {
        r.health = CheatHealth::Paused;
        r.detail = "target build header is not readable";
        return r;
    }
    r.liveTimeDateStamp = live.timeDateStamp;
    r.liveSizeOfImage = live.sizeOfImage;
    r.liveExeHash32 = live.exeHash32;
    r.buildChanged = live.timeDateStamp != cheat.version.moduleTimeDateStamp;
    if (r.buildChanged) {
        r.health = CheatHealth::Changed;
        r.detail = "game build changed (module TimeDateStamp " +
                   std::to_string((unsigned long)cheat.version.moduleTimeDateStamp) + " -> " +
                   std::to_string((unsigned long)live.timeDateStamp) + ")";
    }

    if (cheat.aob[0] && (cheat.kind == 1 || cheat.kind == 4)) {
        std::vector<uint8_t> pattern;
        std::vector<bool> mask;
        if (!parse_aob(cheat.aob, pattern, mask)) {
            r.health = CheatHealth::Broken;
            r.detail = "AOB pattern is not valid hex with ?? wildcards";
            return r;
        }
        if (!aob_has_fixed_byte(mask)) {
            r.health = CheatHealth::Broken;
            r.detail = "AOB pattern must contain at least one fixed byte";
            return r;
        }
        r.oldAob = pattern;
        r.oldBytes = cheat.version.bytesAtMatch;
        size_t count = 0;
        uintptr_t site = target.pattern_find(pattern, mask, 0, 0, 2, true, &count);
        if (!site || count == 0) {
            r.health = CheatHealth::Broken;
            r.detail = "AOB no longer matches (signature missing)";
            return r;
        }
        r.hasLive = true;
        r.liveSite = site;
        r.newBytes.assign(pattern.size(), 0);
        if (!target.read(site, r.newBytes.data(), r.newBytes.size())) {
            r.health = CheatHealth::Broken;
            r.detail = "could not read the matched site";
            return r;
        }
        const bool ambiguous = count > 1;
        if (ambiguous) r.detail = "AOB is ambiguous: " + std::to_string(count) + " matches";
        if (!r.oldBytes.empty() && r.oldBytes.size() == r.newBytes.size()) {
            for (size_t k = 0; k < r.oldBytes.size(); ++k) {
                if (r.oldBytes[k] != r.newBytes[k]) { r.diffOffset = k; break; }
            }
        }
        bool bytesEqual = r.oldBytes.empty();
        if (!r.oldBytes.empty() && r.oldBytes.size() == r.newBytes.size())
            bytesEqual = std::equal(r.oldBytes.begin(), r.oldBytes.end(), r.newBytes.begin());
        if (!bytesEqual) {
            r.health = CheatHealth::Changed;
            r.detail = "bytes at the match changed";
        } else if (!r.buildChanged && !ambiguous) {
            r.health = CheatHealth::Healthy;
            r.detail = "pattern and bytes match";
        } else if (ambiguous) {
            r.health = CheatHealth::Changed;
        }
        if (r.health != CheatHealth::Healthy) {
            auto suggested = suggest_replacement_aob(target, r.oldBytes, r.liveSite);
            if (suggested.empty() && !r.newBytes.empty()) {
                // No near-match: offer the current live bytes as the new AOB.
                suggested = r.newBytes;
            }
            if (!suggested.empty() && suggested != r.oldAob) {
                r.suggestedAob = suggested;
                r.suggestedAobText = format_aob_bytes(suggested);
            }
        }
        return r;
    }

    if (cheat.kind == 2 || cheat.kind == 5) {
        r.health = r.buildChanged ? CheatHealth::Changed : CheatHealth::Paused;
        if (r.detail.empty()) {
            r.detail = cheat.kind == 5 ? "Lua cheat: build matches; live script not executed"
                                       : "script cheat: build matches; live apply not run";
        }
        return r;
    }
    // Value/pointer cheats: health is the build match.
    if (!r.buildChanged) {
        r.health = CheatHealth::Healthy;
        r.detail = "build metadata matches";
    } else if (r.detail.find("suggest") == std::string::npos) {
        r.detail = "game build changed";
        r.health = CheatHealth::Changed;
    }
    return r;
}

TrainerHealthSummary validate_trainer_health(const Target& target, const TrainerDoc& doc) {
    TrainerHealthSummary summary;
    summary.reports.reserve(doc.cheats.size());
    auto builds = read_all_module_builds(target);
    uint32_t recordedStamp = 0;
    bool haveRecorded = false;
    (void)recordedStamp;
    for (size_t i = 0; i < doc.cheats.size(); ++i) {
        const Cheat& c = doc.cheats[i];
        auto report = validate_cheat_health(target, c, i, &builds);
        if (c.version.present) {
            if (!haveRecorded) { recordedStamp = c.version.moduleTimeDateStamp; haveRecorded = true; }
            if (report.buildChanged && !summary.moduleBuildChanged) {
                summary.moduleBuildChanged = true;
                summary.recordedTimeDateStamp = c.version.moduleTimeDateStamp;
                summary.liveTimeDateStamp = report.liveTimeDateStamp;
                summary.moduleName = cheat_module_name(c);
            }
        }
        summary.reports.push_back(std::move(report));
    }
    return summary;
}

} // namespace hx
