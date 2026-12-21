// re_workflows.cpp — Read-only RE workbench compositions (ADR-044, ADR-045, ADR-046).
#include "re_workflows.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace hx {

namespace {

// Extract [{"val":N,"cnt":M}, ...] or [{"v":N,"c":M}, ...] array for `regKey`
// from a traceJson string. Bounded and non-throwing.
std::vector<TraceHistItem> parse_reg_hist(const std::string& json, const char* regKey) {
    std::vector<TraceHistItem> out;
    std::string pat = std::string("\"") + regKey + "\"";
    size_t p = json.find(pat);
    if (p == std::string::npos) return out;
    size_t arr = json.find('[', p + pat.size());
    if (arr == std::string::npos) return out;
    size_t end = json.find(']', arr);
    if (end == std::string::npos) return out;

    size_t cur = arr + 1;
    while (cur < end && out.size() < 64) {
        size_t objStart = json.find('{', cur);
        if (objStart == std::string::npos || objStart >= end) break;
        size_t objEnd = json.find('}', objStart);
        if (objEnd == std::string::npos || objEnd > end) break;
        std::string slice = json.substr(objStart, objEnd - objStart + 1);
        cur = objEnd + 1;

        auto read_u64_key = [&](const char* k1, const char* k2, uint64_t& val) -> bool {
            size_t kp = slice.find(std::string("\"") + k1 + "\"");
            if (kp == std::string::npos && k2) kp = slice.find(std::string("\"") + k2 + "\"");
            if (kp == std::string::npos) return false;
            size_t col = slice.find(':', kp);
            if (col == std::string::npos) return false;
            size_t s = col + 1;
            while (s < slice.size() && (slice[s] == ' ' || slice[s] == '\t' || slice[s] == '"')) ++s;
            if (s >= slice.size()) return false;
            char* ep = nullptr;
            if (s + 2 <= slice.size() && slice[s] == '0' && (slice[s + 1] == 'x' || slice[s + 1] == 'X'))
                val = strtoull(slice.c_str() + s + 2, &ep, 16);
            else
                val = strtoull(slice.c_str() + s, &ep, 10);
            return ep != slice.c_str() + s;
        };

        TraceHistItem item{};
        if (read_u64_key("val", "value", item.value) &&
            read_u64_key("cnt", "count", item.count) && item.count > 0) {
            out.push_back(item);
        }
    }
    return out;
}

} // namespace

std::vector<TraceDiffRow> diff_trace_json(const std::string& jsonA, const std::string& jsonB) {
    static const char* kRegs[] = { "rcx", "rdx", "r8", "r9", "ret" };
    std::vector<TraceDiffRow> rows;
    for (const char* reg : kRegs) {
        auto hA = parse_reg_hist(jsonA, reg);
        auto hB = parse_reg_hist(jsonB, reg);
        std::unordered_map<uint64_t, uint64_t> mapA;
        for (const auto& e : hA) mapA[e.value] += e.count;
        for (const auto& e : hB) {
            uint64_t cA = mapA.count(e.value) ? mapA[e.value] : 0;
            bool excl = (cA == 0);
            double ratio = excl ? (double)e.count : ((double)e.count / (double)cA);
            if (excl || ratio >= 1.5) {
                rows.push_back({reg, e.value, cA, e.count, ratio, excl});
            }
        }
    }
    std::sort(rows.begin(), rows.end(), [](const TraceDiffRow& a, const TraceDiffRow& b) {
        if (a.exclusiveB != b.exclusiveB) return a.exclusiveB > b.exclusiveB;
        if (a.ratio != b.ratio) return a.ratio > b.ratio;
        return a.countB > b.countB;
    });
    return rows;
}

bool struct_bytes_differ(const uint8_t* a, const uint8_t* b, size_t n) noexcept {
    if (!a || !b || n == 0) return false;
    return memcmp(a, b, n) != 0;
}

bool build_unique_hook_aob(const Target& target, uintptr_t addr,
                           std::string& outAob, size_t* outMatchCount) {
    outAob.clear();
    if (outMatchCount) *outMatchCount = 0;
    if (!addr || !target.attached()) return false;
    uint8_t buf[32] = {};
    size_t maxRead = 32;
    while (maxRead >= 8 && !target.read(addr, buf, maxRead)) maxRead -= 4;
    if (maxRead < 8) return false;
    size_t lastMatches = 0;
    for (size_t len = 8; len <= maxRead; len += 4) {
        std::vector<uint8_t> pat(buf, buf + len);
        std::vector<bool> mask(len, true);
        size_t matches = target.pattern_match_count(pat, mask, 2, true);
        lastMatches = matches;
        if (matches == 1) {
            std::string hex;
            char hb[4];
            for (size_t k = 0; k < len; ++k) {
                if (k) hex += ' ';
                snprintf(hb, sizeof(hb), "%02X", pat[k]);
                hex += hb;
            }
            outAob = std::move(hex);
            if (outMatchCount) *outMatchCount = 1;
            return true;
        }
    }
    if (outMatchCount) *outMatchCount = lastMatches;
    return false;
}

std::string generate_lua_hook_script(const std::string& label,
                                     uintptr_t addr,
                                     const std::string& modOffset,
                                     const std::string& aobHex,
                                     bool mutateMode,
                                     uint64_t filterRcx,
                                     bool aobAmbiguous) {
    std::string out;
    char buf[256];
    snprintf(buf, sizeof(buf), "-- Generated by HexForge Hook Codegen (ADR-046): %s\n",
             label.empty() ? "hook" : label.c_str());
    out += buf;

    std::string modName;
    std::string rvaHex;
    size_t plus = modOffset.find('+');
    if (plus != std::string::npos) {
        modName = modOffset.substr(0, plus);
        rvaHex = modOffset.substr(plus + 1);
    }

    if (!aobHex.empty()) {
        if (!modName.empty()) {
            out += "local target = umf.aob(\"" + aobHex + "\", \"" + modName + "\")\n";
        } else {
            out += "local target = umf.aob(\"" + aobHex + "\")\n";
        }
        out += "if not target or target == 0 then umf.log(\"AOB not found\") return end\n";
    } else if (!modName.empty() && !rvaHex.empty()) {
        if (aobAmbiguous)
            out += "-- AOB ambiguous (>1 matches in module) - using exact module+RVA instead\n";
        out += "local base = umf.module_base(\"" + modName + "\")\n";
        out += "if not base or base == 0 then umf.log(\"module not loaded: " + modName + "\") return end\n";
        out += "local target = base + 0x" + rvaHex + "\n";
    } else {
        if (aobAmbiguous)
            out += "-- AOB ambiguous (>1 matches) - using exact address instead\n";
        snprintf(buf, sizeof(buf), "local target = 0x%llX -- %s\n",
                 (unsigned long long)addr, modOffset.c_str());
        out += buf;
    }

    if (mutateMode) {
        out += "local hid = umf.hook(target, function(rcx, rdx, r8, r9, ctx)\n";
        if (filterRcx) {
            snprintf(buf, sizeof(buf), "  if rcx ~= 0x%llX then return end -- filter to captured instance\n",
                     (unsigned long long)filterRcx);
            out += buf;
        }
        out += "  -- Opt-in mutation: edit ctx.rax/rcx/rdx/r8/r9/xmm0..xmm3 before original runs\n";
        out += "  -- ctx.rdx = 999\n";
        out += "  -- ctx.skip = false\n";
        out += "  umf.log(string.format(\"[mutate] rcx=0x%X rdx=%d\", rcx, rdx))\n";
        out += "end, { mutate = true, allow_any = true })\n";
    } else {
        out += "local hid = umf.hook(target, function(rcx, rdx, r8, r9)\n";
        if (filterRcx) {
            snprintf(buf, sizeof(buf), "  if rcx ~= 0x%llX then return end -- filter to captured instance\n",
                     (unsigned long long)filterRcx);
            out += buf;
        }
        out += "  umf.log(string.format(\"[obs] rcx=0x%X rdx=0x%X r8=0x%X r9=0x%X\", rcx, rdx, r8, r9))\n";
        out += "end)\n";
    }
    out += "umf.log(\"hook installed id=\" .. tostring(hid))\n";
    out += "-- To remove: umf.unhook(hid)\n";
    return out;
}

} // namespace hx
