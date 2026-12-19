// autoasm.cpp — auto assembler (see autoasm.hpp).
//
// Pipeline:
//   1. directives   : alloc(...) reserves code caves (so their addresses are
//                     known before anything is sized), label(...)/define(...).
//   2. layout       : walk the lines assigning an address to every instruction.
//                     Forward label references are unknown on the first walk, so
//                     the walk repeats until the symbol table stops changing
//                     (a fixpoint) — this keeps instruction lengths consistent
//                     with the addresses they were sized at.
//   3. emit + write : caves are written first, then the game-code patches, with
//                     the original bytes captured for an exact revert.
#include "autoasm.hpp"
#include "patch_admission.hpp"
#include "code_effects.hpp"
#include "umf/umf_asm.h"
#include "umf/umf_ptrmath.h"

#include <Zydis/Zydis.h>
#include <algorithm>
#include <cstring>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <new>
#include <unordered_map>
#include <unordered_set>

namespace hx {
namespace {

std::string trim_copy(const std::string& s) {
    size_t a = 0, b = s.size();
    auto ws = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (a < b && ws(s[a])) a++;
    while (b > a && ws(s[b - 1])) b--;
    return s.substr(a, b - a);
}

std::string lower_copy(std::string s) {
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

// Remove ';' / '//' trailing comments and the format's {...} inline comments.
std::string strip_comment(const std::string& in) {
    std::string s = in;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == ';') return s.substr(0, i);
        if (s[i] == '/' && i + 1 < s.size() && s[i + 1] == '/') return s.substr(0, i);
        if (s[i] == '{') {
            size_t e = s.find('}', i);
            if (e == std::string::npos) return s.substr(0, i);
            s = s.substr(0, i) + s.substr(e + 1);
            --i;
        }
    }
    return s;
}

bool ident_char(char c) { return isalnum((unsigned char)c) != 0 || c == '_'; }

bool numeric_head(const std::string& s) {
    return !s.empty() && (isdigit((unsigned char)s.front()) ||
           std::all_of(s.begin(), s.end(), [](char c) { return isxdigit((unsigned char)c) != 0; }));
}

// Keep negative constants distinct from addresses until encoding their bits.
struct Integer {
    uint64_t magnitude = 0;
    bool negative = false;
    uint64_t bits() const { return negative ? 0ull - magnitude : magnitude; }
    bool operator==(const Integer&) const = default;
};

// Parse an integer. default_hex picks the base when there is no 0x / h marker.
bool parse_integer(const std::string& in, bool default_hex, Integer& out) {
    std::string s = trim_copy(in);
    if (s.empty()) return false;
    bool neg = false;
    size_t i = 0;
    if (s[0] == '-') { neg = true; i = 1; } else if (s[0] == '+') i = 1;
    std::string body = s.substr(i);
    if (body.empty()) return false;
    int base = default_hex ? 16 : 10;
    if (body.size() > 2 && body[0] == '0' && (body[1] == 'x' || body[1] == 'X')) {
        base = 16; body = body.substr(2);
    } else if (body.size() > 1 && (body.back() == 'h' || body.back() == 'H')) {
        base = 16; body.pop_back();
    }
    if (body.empty()) return false;
    uint64_t v = 0;
    for (char c : body) {
        int d;
        if (isdigit((unsigned char)c)) d = c - '0';
        else if (isalpha((unsigned char)c)) d = tolower((unsigned char)c) - 'a' + 10;
        else return false;
        if (d >= base) return false;
        if (v > (UINT64_MAX - (uint64_t)d) / (uint64_t)base) return false;
        v = v * (uint64_t)base + (uint64_t)d;
    }
    if (neg && v > (uint64_t)INT64_MAX + 1) return false;
    out = {v, neg && v != 0};
    return true;
}

bool num_parse(const std::string& in, bool default_hex, uint64_t& out) {
    Integer v;
    if (!parse_integer(in, default_hex, v)) return false;
    out = v.bits();
    return true;
}

std::wstring widen_u8(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

std::string hexs(uint64_t v) {
    char b[32];
    snprintf(b, sizeof(b), "%llX", (unsigned long long)v);
    return b;
}

struct Env {
    Target* t = nullptr;
    std::unordered_map<std::string, Integer> sym;   // lowercase name -> value
    const std::vector<ModuleEntry>* modules = nullptr;
    std::unordered_set<std::string> fixedOrigins;
};

bool resolve_module(Env& env, const std::string& name, uint64_t& base, std::string& error) {
    if (!env.modules) { error = "module expressions require a complete held-session module snapshot"; return false; }
    const auto wide = widen_u8(name);
    if (wide.empty()) { error = "invalid module name"; return false; }
    const ModuleEntry* match = nullptr;
    for (const auto& module : *env.modules) {
        if (_wcsicmp(module.name.c_str(), wide.c_str()) != 0 && _wcsicmp(module.path.c_str(), wide.c_str()) != 0) continue;
        if (match) { error = "ambiguous loaded module name: " + name; return false; }
        match = &module;
    }
    if (!match || !match->base || !match->size || match->size > UINTPTR_MAX - match->base) {
        error = "module not loaded or invalid: " + name; return false;
    }
    base = match->base;
    return true;
}

bool resolve_token(Env& env, const std::string& tok0, Integer& out, std::string& err,
                   bool default_hex) {
    std::string tok = trim_copy(tok0);
    if (tok.empty()) { err = "empty term in address"; return false; }
    if (tok.front() == '"') {                       // "module.exe"
        size_t e = tok.find('"', 1);
        if (e != tok.size() - 1 || e == 1) { err = "invalid quoted module name"; return false; }
        std::string mod = tok.substr(1, e - 1);
        uint64_t b = 0;
        if (!resolve_module(env, mod, b, err)) return false;
        out = {b};
        return true;
    }
    auto it = env.sym.find(lower_copy(tok));
    if (it != env.sym.end()) { out = it->second; return true; }
    if (tok.find('.') != std::string::npos) {       // bare module name
        uint64_t b = 0;
        if (!resolve_module(env, tok, b, err)) return false;
        out = {b}; return true;
    }
    if (parse_integer(tok, default_hex, out)) return true;
    err = "unknown symbol or invalid/overflowing integer: " + tok;
    return false;
}

// Evaluate one term of an address expression: a left-to-right chain of * and /
// over resolvable tokens, so define(HALF, MAX/2) and BASE*4 work. There is no
// operator precedence beyond that - keep expressions simple and explicit.
bool eval_term(Env& env, const std::string& term, Integer& out, std::string& err,
               bool default_hex) {
    std::vector<std::pair<char, std::string>> parts;   // (operator, token); first op = 0
    char op = 0;
    std::string cur;
    bool inq = false;
    for (char c : term) {
        if (c == '"') { inq = !inq; cur += c; continue; }
        if (!inq && (c == '*' || c == '/')) {
            parts.push_back({op, cur});
            cur.clear();
            op = c;
            continue;
        }
        cur += c;
    }
    parts.push_back({op, cur});
    if (inq) { err = "unterminated quoted module name"; return false; }

    Integer acc;
    for (size_t i = 0; i < parts.size(); ++i) {
        Integer v;
        if (!resolve_token(env, parts[i].second, v, err, default_hex)) return false;
        if (i == 0) acc = v;
        else {
            bool negative = acc.negative != v.negative;
            if (parts[i].first == '*') {
                if (v.magnitude && acc.magnitude > UINT64_MAX / v.magnitude) {
                    err = "multiplication overflow in expression"; return false;
                }
                acc.magnitude *= v.magnitude;
            } else {
                if (!v.magnitude) { err = "division by zero in expression"; return false; }
                acc.magnitude /= v.magnitude;
            }
            acc.negative = negative && acc.magnitude != 0;
            if (acc.negative && acc.magnitude > (uint64_t)INT64_MAX + 1) {
                err = "negative integer overflow in expression"; return false;
            }
        }
    }
    out = acc;
    return true;
}

// Resolve "module"+offset-style expressions (top-level + / -, with * and /
// inside each term).
bool resolve_expr(Env& env, const std::string& expr, Integer& out, std::string& err,
                  bool default_hex = true, bool allow_negative = false) {
    Integer acc;
    int sign = 1;
    bool any = false, inq = false;
    std::string cur;
    auto flush = [&]() -> bool {
        std::string tk = trim_copy(cur);
        cur.clear();
        if (tk.empty()) { err = "empty term in expression"; return false; }
        Integer v;
        if (!eval_term(env, tk, v, err, default_hex)) return false;
        if (sign < 0 && v.magnitude) v.negative = !v.negative;
        if (acc.negative == v.negative) {
            if (acc.magnitude > UINT64_MAX - v.magnitude) {
                err = "addition overflow in expression"; return false;
            }
            acc.magnitude += v.magnitude;
        } else if (acc.magnitude >= v.magnitude) {
            acc.magnitude -= v.magnitude;
        } else {
            acc.magnitude = v.magnitude - acc.magnitude;
            acc.negative = v.negative;
        }
        if (!acc.magnitude) acc.negative = false;
        if (acc.negative && (!allow_negative || acc.magnitude > (uint64_t)INT64_MAX + 1)) {
            err = allow_negative ? "negative integer overflow in expression" : "address subtraction underflow";
            return false;
        }
        any = true;
        return true;
    };
    bool unary = true;
    for (char c : expr) {
        if (c == '"') { inq = !inq; cur += c; continue; }
        if (!inq && (c == '+' || c == '-')) {
            std::string term = trim_copy(cur);
            if (!term.empty() && (term.back() == '*' || term.back() == '/')) {
                cur += c; // unary sign on a multiplicative term, e.g. 2*-0x10
                unary = false;
                continue;
            }
            if (unary && trim_copy(cur).empty()) {
                sign = c == '+' ? 1 : -1;
                unary = false;
                continue;
            }
            if (!flush()) return false;
            sign = (c == '+') ? 1 : -1;
            continue;
        }
        if (!isspace((unsigned char)c)) unary = false;
        cur += c;
    }
    if (inq) { err = "unterminated quoted module name"; return false; }
    if (!flush()) return false;
    if (!any) { err = "empty address expression"; return false; }
    out = acc;
    return true;
}

// Replace whole-word symbol references (and "module" literals) with 0x<hex>.
// Declared-but-not-yet-known labels become `placeholder` so the line can still
// be sized during the layout passes.
bool substitute_syms(Env& env, const std::string& line,
                     const std::unordered_set<std::string>& labels,
                     uint64_t placeholder, std::string& out, std::string& err) {
    out.clear();
    size_t i = 0;
    while (i < line.size() && !isspace((unsigned char)line[i])) out += line[i++];   // mnemonic
    while (i < line.size()) {
        char c = line[i];
        if (c == '"') {
            size_t e = line.find('"', i + 1);
            if (e == std::string::npos) { err = "unterminated quoted module name"; return false; }
            std::string mod = line.substr(i + 1, e - i - 1);
            uint64_t b = 0;
            if (!resolve_module(env, mod, b, err)) return false;
            out += "0x" + hexs(b);
            i = (e == std::string::npos) ? line.size() : e + 1;
            continue;
        }
        if (ident_char(c) && (i == 0 || !ident_char(line[i - 1]))) {
            size_t j = i;
            while (j < line.size() && ident_char(line[j])) j++;
            std::string tok = line.substr(i, j - i);
            std::string key = lower_copy(tok);
            auto it = env.sym.find(key);
            if (it != env.sym.end()) {
                bool negative = it->second.negative;
                size_t prev = out.find_last_not_of(" \t");
                if (negative && prev != std::string::npos && (out[prev] == '+' || out[prev] == '-')) {
                    out[prev] = out[prev] == '+' ? '-' : '+';
                    negative = false;
                }
                out += std::string(negative ? "-0x" : "0x") + hexs(it->second.magnitude);
            }
            else if (labels.count(key)) out += "0x" + hexs(placeholder);
            else out += tok;
            i = j;
            continue;
        }
        out += c;
        i++;
    }
    return true;
}

std::vector<std::string> split_operands(const std::string& rest) {
    std::vector<std::string> ops;
    int depth = 0;
    std::string cur;
    for (char c : rest) {
        if (c == '[' || c == '(') depth++;
        else if (c == ']' || c == ')') { if (depth) depth--; }
        if (c == ',' && depth == 0) { ops.push_back(cur); cur.clear(); }
        else cur += c;
    }
    ops.push_back(cur);
    return ops;
}

// Fold "0x140001000+0x20" into a single number for non-memory operands (the
// memory-operand parser handles +/- itself).
bool fold_arith(const std::string& line, std::string& out, std::string& err) {
    size_t sp = 0;
    while (sp < line.size() && !isspace((unsigned char)line[sp])) sp++;
    std::string mn = line.substr(0, sp);
    const std::string key = lower_copy(mn);
    const bool data = key == "db" || key == "dw" || key == "dd" || key == "dq";
    std::string rest = trim_copy(line.substr(sp));
    if (rest.empty()) { out = line; return true; }
    std::vector<std::string> ops = split_operands(rest);
    for (auto& o : ops) {
        std::string t = trim_copy(o);
        if (t.find_first_of("[(") != std::string::npos || t.find_first_of("+-*/") == std::string::npos)
            continue;
        Env numeric;
        Integer v;
        if (!resolve_expr(numeric, t, v, err, false, true)) {
            // A space-separated data list ("db 1 2 3") is not one expression; the
            // encoder validates each token, so pass it through. But a genuine
            // arithmetic overflow/underflow in a data expression is a hard error:
            // the old code cleared every data error and silently handed the
            // overflowing text to the encoder.
            const bool arithmetic_overflow =
                err.find(" overflow in expression") != std::string::npos ||
                err.find("underflow") != std::string::npos;
            if (data && !arithmetic_overflow) { err.clear(); continue; }
            return false;
        }
        o = std::string(v.negative ? "-0x" : "0x") + hexs(v.magnitude);
    }
    std::string res = mn;
    for (size_t k = 0; k < ops.size(); ++k) {
        res += (k ? ", " : " ");
        res += trim_copy(ops[k]);
    }
    out = std::move(res);
    return true;
}

bool is_call_directive(const std::string& line, const char* fn, std::string& inner) {
    std::string t = trim_copy(line);
    std::string pre = std::string(fn) + "(";
    if (lower_copy(t).compare(0, pre.size(), pre) != 0) return false;
    size_t close = t.rfind(')');
    if (close == std::string::npos || close < pre.size() || close != t.size() - 1) return false;
    inner = t.substr(pre.size(), close - pre.size());
    return true;
}

std::vector<std::string> split_args(const std::string& s) {
    std::vector<std::string> out;
    int depth = 0;
    bool inq = false;
    std::string cur;
    for (char c : s) {
        if (c == '"') inq = !inq;
        if (!inq) { if (c == '(') depth++; else if (c == ')' && depth) depth--; }
        if (c == ',' && depth == 0 && !inq) { out.push_back(trim_copy(cur)); cur.clear(); }
        else cur += c;
    }
    out.push_back(trim_copy(cur));
    return out;
}

// Directives we accept and intentionally do nothing with (Disable is
// automatic here, and symbol registration is tool-local).
bool is_ignored_directive(const std::string& line) {
    static const char* kIgnore[] = {
        "registersymbol", "unregistersymbol", "dealloc",
    };
    std::string inner;
    for (const char* d : kIgnore)
        if (is_call_directive(line, d, inner)) return true;
    return false;
}

// pushad/popad are macros, not instructions: they expand to save/restore of
// everything a cave could clobber - the x64 volatile integer registers, the
// flags, and xmm0-5. This is the most common cave pattern; without it any
// non-trivial cave risks corrupting a register the game still needs.
// movups (not movaps) because rsp alignment at an arbitrary patch site is not
// guaranteed to be 16.
const char* const kPushAll[] = {
    "push rax", "push rcx", "push rdx", "push r8", "push r9", "push r10", "push r11",
    "pushfq",
    "sub rsp, 0x60",
    "movups [rsp], xmm0",        "movups [rsp+0x10], xmm1", "movups [rsp+0x20], xmm2",
    "movups [rsp+0x30], xmm3",   "movups [rsp+0x40], xmm4", "movups [rsp+0x50], xmm5",
};
const char* const kPopAll[] = {
    "movups xmm5, [rsp+0x50]", "movups xmm4, [rsp+0x40]", "movups xmm3, [rsp+0x30]",
    "movups xmm2, [rsp+0x20]", "movups xmm1, [rsp+0x10]", "movups xmm0, [rsp]",
    "add rsp, 0x60",
    "popfq",
    "pop r11", "pop r10", "pop r9", "pop r8", "pop rdx", "pop rcx", "pop rax",
};

bool validate_source(const std::string& src, AsmResult& res) {
    if (src.size() > kMaxAsmSource) {
        res.error = "script exceeds the 1 MiB source budget";
        return false;
    }
    if (src.find('\0') != std::string::npos) {
        res.error = "script contains an embedded NUL";
        return false;
    }
    size_t lines = (size_t)std::count(src.begin(), src.end(), '\n') +
                   (!src.empty() && src.back() != '\n' ? 1 : 0);
    if (lines > kMaxAsmLines) {
        res.error = "script exceeds the 65536-line budget";
        return false;
    }
    return true;
}

struct SrcLine { int no; std::string text; };

struct ScriptModuleStamp {
    ModuleEntry module;
    MEMORY_BASIC_INFORMATION mapping{};
    std::vector<uint8_t> headers;
};

struct ScriptAssertion {
    int line = 0;
    uintptr_t address = 0;
    std::vector<uint8_t> expected, observed;
    std::vector<bool> fixed;
    std::vector<MEMORY_BASIC_INFORMATION> mappings;
};

struct ScriptAobBinding {
    int line = 0;
    std::string symbol, moduleName;
    ModuleEntry module;
    std::vector<uint8_t> bytes, observed;
    std::vector<bool> fixed;
    uintptr_t address = 0;
    bool wholeProcess = false;   // aobscan: no module, scan all readable memory
    size_t unstable = 0;         // ranges skipped because they changed mid-scan
};

struct ScriptPrerequisites {
    std::vector<ModuleEntry> modules;
    std::vector<ScriptModuleStamp> stamps;
    std::vector<ScriptAssertion> assertions;
    std::vector<ScriptAobBinding> aobs;
    std::unordered_set<int> definitions;
};

bool script_identifier(const std::string& name) {
    return !name.empty() && (isalpha((unsigned char)name[0]) || name[0] == '_') &&
        std::all_of(name.begin(), name.end(), ident_char);
}

bool same_mapping(const MEMORY_BASIC_INFORMATION& a, const MEMORY_BASIC_INFORMATION& b) {
    return a.BaseAddress == b.BaseAddress && a.AllocationBase == b.AllocationBase &&
        a.AllocationProtect == b.AllocationProtect && a.RegionSize == b.RegionSize &&
        a.State == b.State && a.Protect == b.Protect && a.Type == b.Type;
}

bool readable_mapping(const MEMORY_BASIC_INFORMATION& mapping) {
    const DWORD access = mapping.Protect & 0xff;
    return mapping.State == MEM_COMMIT && !(mapping.Protect & (PAGE_GUARD | PAGE_NOACCESS)) &&
        (access == PAGE_READONLY || access == PAGE_READWRITE || access == PAGE_WRITECOPY ||
         access == PAGE_EXECUTE_READ || access == PAGE_EXECUTE_READWRITE || access == PAGE_EXECUTE_WRITECOPY);
}

bool script_pattern(const std::string& text, std::vector<uint8_t>& bytes, std::vector<bool>& fixed) {
    bytes.clear(); fixed.clear();
    for (size_t i = 0; i < text.size();) {
        while (i < text.size() && isspace((unsigned char)text[i])) ++i;
        if (i == text.size()) break;
        const size_t begin = i;
        while (i < text.size() && !isspace((unsigned char)text[i])) ++i;
        const auto token = text.substr(begin, i - begin);
        if (bytes.size() == 4096) return false;
        if (token == "??" || token == "?") { bytes.push_back(0); fixed.push_back(false); }
        else {
            uint64_t value = 0;
            if (token.size() != 2 || !std::all_of(token.begin(), token.end(), [](char c) { return isxdigit((unsigned char)c) != 0; }) ||
                !num_parse(token, true, value) || value > 255) return false;
            bytes.push_back((uint8_t)value); fixed.push_back(true);
        }
    }
    return !bytes.empty() && std::any_of(fixed.begin(), fixed.end(), [](bool bit) { return bit; });
}

bool capture_module_stamp(const TargetSessionPin& session, const ModuleEntry& module,
                          ScriptModuleStamp& stamp, std::string& error) {
    if (!module.base || module.size < sizeof(IMAGE_DOS_HEADER) || module.size > UINTPTR_MAX - module.base ||
        !session.query(module.base, stamp.mapping) || !readable_mapping(stamp.mapping) ||
        stamp.mapping.Type != MEM_IMAGE || (uintptr_t)stamp.mapping.AllocationBase != module.base) {
        error = "module image mapping is incomplete or changed"; return false;
    }
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    if (!session.read(module.base, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew < (LONG)sizeof(dos) || (uint32_t)dos.e_lfanew > (1u << 20) ||
        (uint32_t)dos.e_lfanew > module.size || sizeof(nt) > module.size - (uint32_t)dos.e_lfanew ||
        !session.read(module.base + (uint32_t)dos.e_lfanew, &nt, sizeof(nt)) || nt.Signature != IMAGE_NT_SIGNATURE ||
        nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt.FileHeader.SizeOfOptionalHeader != sizeof(IMAGE_OPTIONAL_HEADER64) ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC || nt.OptionalHeader.SizeOfImage != module.size ||
        !nt.FileHeader.NumberOfSections || nt.FileHeader.NumberOfSections > 96) {
        error = "module PE identity is not a complete supported AMD64 image"; return false;
    }
    const size_t extent = (size_t)dos.e_lfanew + sizeof(nt) + nt.FileHeader.NumberOfSections * sizeof(IMAGE_SECTION_HEADER);
    if (extent > module.size || extent > nt.OptionalHeader.SizeOfHeaders || extent > (1u << 20)) {
        error = "module header/section extent is invalid"; return false;
    }
    stamp.headers.resize(extent);
    if (!session.read(module.base, stamp.headers.data(), stamp.headers.size()) ||
        std::memcmp(stamp.headers.data(), &dos, sizeof(dos)) != 0 ||
        std::memcmp(stamp.headers.data() + dos.e_lfanew, &nt, sizeof(nt)) != 0) {
        error = "module headers changed or could not be read completely"; return false;
    }
    stamp.module = module;
    return true;
}

bool assertion_snapshot(const TargetSessionPin& session, ScriptAssertion& assertion, std::string& error) {
    if (!assertion.address || assertion.expected.size() > UINTPTR_MAX - assertion.address) {
        error = "assertion address range overflows"; return false;
    }
    uintptr_t cursor = assertion.address;
    const uintptr_t end = cursor + assertion.expected.size();
    while (cursor < end) {
        MEMORY_BASIC_INFORMATION mapping{};
        if (!session.query(cursor, mapping) || !readable_mapping(mapping) || !mapping.RegionSize ||
            (uintptr_t)mapping.BaseAddress > cursor || mapping.RegionSize > UINTPTR_MAX - (uintptr_t)mapping.BaseAddress ||
            (uintptr_t)mapping.BaseAddress + mapping.RegionSize <= cursor) {
            error = "assertion spans an unreadable or incomplete mapping"; return false;
        }
        assertion.mappings.push_back(mapping);
        cursor = std::min(end, (uintptr_t)mapping.BaseAddress + mapping.RegionSize);
    }
    assertion.observed.resize(assertion.expected.size());
    if (!session.read(assertion.address, assertion.observed.data(), assertion.observed.size())) {
        error = "assertion read was incomplete"; return false;
    }
    for (size_t i = 0; i < assertion.expected.size(); ++i)
        if (assertion.fixed[i] && assertion.expected[i] != assertion.observed[i]) {
            error = "assertion bytes do not match the held target"; return false;
        }
    return true;
}

// A snapshot of the ranges to scan. Built once, before any read, so a page that
// is committed or decommitted mid-scan cannot change the set we walk. The old code
// re-queried each mapping *after* scanning it and aborted the whole scan on any
// difference, which made aobscanmodule unusable on engines that churn pages (RE
// Engine). Instead a changed range is skipped and counted, and the final match is
// verified by re-reading it.
struct ScriptScanRange {
    uintptr_t begin = 0;
    uintptr_t end = 0;
};

// Reading every readable page of a modern game is a few GiB. Refuse beyond this
// rather than spend minutes silently; the caller gets an explicit message.
constexpr size_t kAobProcessBudget = 4ull << 30;

// Snapshot the ranges for this binding:
//   module binding : the committed readable parts of the module image
//   whole process  : every committed readable region in the address space
// A change *during* this walk is not tolerated (there is no trustworthy starting
// description otherwise), but a change *after* it is handled by the scan loop.
bool snapshot_scan_ranges(const TargetSessionPin& session, const ScriptAobBinding& binding,
                          std::vector<ScriptScanRange>& ranges, std::string& error) {
    ranges.clear();
    uintptr_t cursor = 0;
    uintptr_t limit = 0;
    if (binding.wholeProcess) {
        SYSTEM_INFO si{};
        GetSystemInfo(&si);
        cursor = (uintptr_t)si.lpMinimumApplicationAddress;
        limit = (uintptr_t)si.lpMaximumApplicationAddress;
    } else {
        if (!binding.module.base || !binding.module.size || binding.module.size > (512u << 20) ||
            binding.module.size > UINTPTR_MAX - binding.module.base) {
            error = "AOB module is invalid or exceeds the 512 MiB scan budget";
            return false;
        }
        cursor = binding.module.base;
        limit = binding.module.base + binding.module.size;
    }

    size_t total = 0;
    while (cursor < limit) {
        MEMORY_BASIC_INFORMATION mapping{};
        if (!session.query(cursor, mapping)) break;   // end of the address space
        if (!mapping.RegionSize || (uintptr_t)mapping.BaseAddress > cursor ||
            mapping.RegionSize > UINTPTR_MAX - (uintptr_t)mapping.BaseAddress) {
            error = "AOB region enumeration failed";
            return false;
        }
        const uintptr_t regionBase = (uintptr_t)mapping.BaseAddress;
        const uintptr_t regionEnd = regionBase + mapping.RegionSize;
        if (regionEnd <= cursor) {
            error = "AOB region enumeration made no progress";
            return false;
        }
        if (!binding.wholeProcess &&
            ((uintptr_t)mapping.AllocationBase != binding.module.base || mapping.Type != MEM_IMAGE)) {
            // Inside the module range but not part of its image: not ours to scan.
            cursor = std::min(regionEnd, limit);
            continue;
        }
        if (!readable_mapping(mapping)) { cursor = std::min(regionEnd, limit); continue; }

        const uintptr_t begin = std::max(cursor, regionBase);
        const uintptr_t end = std::min(regionEnd, limit);
        if (end > begin) {
            // Merge with the previous range when contiguous so a pattern spanning
            // a region boundary is still found.
            if (!ranges.empty() && ranges.back().end == begin) ranges.back().end = end;
            else ranges.push_back({begin, end});
            total += (size_t)(end - begin);
        }
        cursor = std::min(regionEnd, limit);
    }
    if (ranges.empty()) {
        error = binding.wholeProcess ? "no readable memory was found in the process"
                                     : "the module has no readable committed ranges";
        return false;
    }
    if (total > kAobProcessBudget) {
        error = "AOB scan would cover " + std::to_string(total >> 20) +
                " MiB, over the scan budget; use aobscanmodule with the module name";
        return false;
    }
    return true;
}

bool scan_script_module(const TargetSessionPin& session, ScriptAobBinding& binding, std::string& error,
                        std::atomic<bool>* cancel = nullptr, std::atomic<float>* progress = nullptr) {
    constexpr size_t chunk = 64u << 10;
    std::vector<ScriptScanRange> ranges;
    if (!snapshot_scan_ranges(session, binding, ranges, error)) return false;

    uint64_t totalBytes = 0;
    for (const auto& r : ranges) totalBytes += (uint64_t)(r.end - r.begin);
    uint64_t scannedBytes = 0;

    std::vector<uint8_t> block;
    block.reserve(chunk + binding.bytes.size());
    std::vector<uint8_t> carry;
    carry.reserve(binding.bytes.size());
    binding.address = 0;
    binding.observed.clear();
    binding.unstable = 0;

    auto pattern_at = [&](const std::vector<uint8_t>& buf, size_t at) {
        for (size_t j = 0; j < binding.bytes.size(); ++j)
            if (binding.fixed[j] && buf[at + j] != binding.bytes[j]) return false;
        return true;
    };
    // Anchor on the first fixed pattern byte with memchr. Without this, a
    // whole-process scan is O(bytes * patternLength) and unusable on a real game.
    const size_t plen = binding.bytes.size();
    size_t anchor = plen;
    for (size_t k = 0; k < plen; ++k) if (binding.fixed[k]) { anchor = k; break; }

    auto record_match = [&](uintptr_t found, const std::vector<uint8_t>& buf, size_t at) {
        if (binding.address && binding.address != found) {
            error = "AOB is ambiguous inside the requested " +
                    std::string(binding.wholeProcess ? "address space" : "module");
            return false;
        }
        binding.address = found;
        binding.observed.assign(buf.begin() + at, buf.begin() + at + plen);
        return true;
    };

    for (const auto& range : ranges) {
        if (cancel && cancel->load()) { error = "scan cancelled"; return false; }

        // The range was readable when the snapshot was taken. If it is not the
        // same mapping now, do not trust its bytes: skip it and remember that the
        // scan was not complete over the range (this is the RE Engine case).
        MEMORY_BASIC_INFORMATION now{};
        if (!session.query(range.begin, now) || !readable_mapping(now)) {
            ++binding.unstable;
            scannedBytes += (uint64_t)(range.end - range.begin);
            continue;
        }

        uintptr_t cursor = range.begin;
        carry.clear();
        while (cursor < range.end) {
            if (cancel && cancel->load()) { error = "scan cancelled"; return false; }
            if (progress && totalBytes)
                progress->store((float)((double)scannedBytes / (double)totalBytes));
            const size_t count = (size_t)std::min<uintptr_t>(chunk, range.end - cursor);
            block.assign(carry.begin(), carry.end());
            const size_t prefix = block.size();
            block.resize(prefix + count);
            if (!session.read(cursor, block.data() + prefix, count)) {
                // One inaccessible chunk does not invalidate the rest of the range.
                ++binding.unstable;
                carry.clear();
                cursor += count;
                scannedBytes += count;
                continue;
            }
            if (block.size() >= plen) {
                const size_t lastStart = block.size() - plen;
                if (anchor == plen) {
                    // All wildcards: every position matches.
                    for (size_t i = 0; i <= lastStart; ++i)
                        if (!record_match(cursor - prefix + i, block, i)) return false;
                } else {
                    const uint8_t needle = binding.bytes[anchor];
                    size_t scan = anchor;
                    while (scan < block.size()) {
                        const uint8_t* hit = (const uint8_t*)std::memchr(block.data() + scan, needle, block.size() - scan);
                        if (!hit) break;
                        const size_t hitIndex = (size_t)(hit - block.data());
                        if (hitIndex >= anchor) {
                            const size_t start = hitIndex - anchor;
                            if (start <= lastStart && pattern_at(block, start) &&
                                !record_match(cursor - prefix + start, block, start))
                                return false;
                        }
                        scan = hitIndex + 1;
                    }
                }
            }
            const size_t overlap = std::min(plen - 1, block.size());
            carry.assign(block.end() - overlap, block.end());
            cursor += count;
            scannedBytes += count;
        }
    }
    if (progress) progress->store(1.0f);

    if (!binding.address) {
        error = binding.unstable
                    ? "AOB was not found; " + std::to_string(binding.unstable) +
                          " region(s) changed while scanning - retry"
                    : "AOB was not found in the requested " +
                          std::string(binding.wholeProcess ? "address space" : "module");
        return false;
    }

    // Verify the match by reading it again *now*. This is the property that makes
    // the address trustworthy: whatever happened to other regions, the bytes at
    // the address we hand to the user must still be the pattern.
    std::vector<uint8_t> check(binding.bytes.size());
    if (!session.read(binding.address, check.data(), check.size()) || !pattern_at(check, 0)) {
        error = "AOB match changed while scanning; retry";
        binding.address = 0;
        binding.observed.clear();
        return false;
    }
    binding.observed = std::move(check);
    return true;
}

bool script_prerequisites(const TargetSessionPin& session, const std::vector<SrcLine>& lines,
                          Env& env, ScriptPrerequisites& prerequisites, AsmResult& result,
                          std::atomic<bool>* cancel = nullptr, std::atomic<float>* progress = nullptr) {
    if (!session.modules(prerequisites.modules)) {
        result.error = "could not capture a complete held-session module snapshot"; return false;
    }
    env.modules = &prerequisites.modules;
    std::unordered_map<std::string, std::string> declarations;
    auto declare = [&](const std::string& name, const char* role, int line) {
        const auto key = lower_copy(name);
        if (!script_identifier(name) || declarations.contains(key)) {
            result.error = "invalid or duplicate script symbol: " + name; result.line = line; return false;
        }
        declarations.emplace(key, role);
        return true;
    };
    for (const auto& line : lines) {
        std::string inner;
        for (const char* directive : {"assert", "aobscanmodule", "aobscan", "define", "alloc", "label"}) {
            const auto prefix = std::string(directive) + "(";
            if (lower_copy(line.text).starts_with(prefix) && !is_call_directive(line.text, directive, inner)) {
                result.error = "malformed directive: " + std::string(directive); result.line = line.no; return false;
            }
        }
        for (const char* directive : {"globalalloc", "fullaccess", "loadlibrary", "createthread"})
            if (is_call_directive(line.text, directive, inner)) {
                result.error = "unsupported directive: " + std::string(directive); result.line = line.no; return false;
            }
        for (const char* directive : {"alloc", "define", "aobscanmodule", "aobscan"})
            if (is_call_directive(line.text, directive, inner)) {
                auto args = split_args(inner);
                if (args.empty() || !declare(args[0], directive, line.no)) return false;
            }
        if (is_call_directive(line.text, "label", inner))
            for (const auto& name : split_args(inner)) if (!declare(name, "label", line.no)) return false;
    }
    for (const auto& line : lines) {
        if (line.text.rfind("#error", 0) == 0 &&
            (line.text.size() == 6 || std::isspace((unsigned char)line.text[6]))) {
            std::string msg = trim_copy(line.text.substr(6));
            result.error = msg.empty() ? "script blocked by #error directive" : msg;
            result.line = line.no;
            return false;
        }
    }
    for (const auto& line : lines) {
        for (size_t cursor = 0; cursor < line.text.size();) {
            const auto quote = line.text.find('"', cursor);
            if (quote == std::string::npos) break;
            const auto close = line.text.find('"', quote + 1);
            uint64_t base = 0;
            if (close == std::string::npos || !resolve_module(env, line.text.substr(quote + 1, close - quote - 1), base, result.error)) {
                if (result.error.empty()) result.error = "unterminated module literal";
                result.line = line.no; return false;
            }
            if (std::none_of(prerequisites.stamps.begin(), prerequisites.stamps.end(), [&](const auto& stamp) { return stamp.module.base == base; })) {
                const auto module = std::find_if(prerequisites.modules.begin(), prerequisites.modules.end(), [&](const auto& entry) { return entry.base == base; });
                ScriptModuleStamp stamp;
                if (!capture_module_stamp(session, *module, stamp, result.error)) { result.line = line.no; return false; }
                prerequisites.stamps.push_back(std::move(stamp));
            }
            cursor = close + 1;
        }
    }
    auto resolveDefinitions = [&]() {
    for (size_t pass = 0; pass < 8; ++pass) {
        bool progress = false;
        for (const auto& line : lines) {
            std::string inner;
            if (!is_call_directive(line.text, "define", inner) || prerequisites.definitions.contains(line.no)) continue;
            auto args = split_args(inner);
            if (args.size() != 2) { result.error = "usage: define(name, value)"; result.line = line.no; return false; }
            Integer value;
            std::string error;
            if (!resolve_expr(env, args[1], value, error, true, true)) continue;
            env.sym[lower_copy(args[0])] = value;
            env.fixedOrigins.insert(lower_copy(args[0]));
            prerequisites.definitions.insert(line.no);
            progress = true;
        }
        if (!progress) break;
    }
    return true;
    };
    if (!resolveDefinitions()) return false;
    for (const auto& line : lines) {
        std::string inner;
        if (!is_call_directive(line.text, "aobscanmodule", inner)) continue;
        const auto args = split_args(inner);
        if (args.size() != 3 || args[1].empty()) { result.error = "usage: aobscanmodule(symbol, module, bytes)"; result.line = line.no; return false; }
        ScriptAobBinding binding;
        binding.line = line.no; binding.symbol = lower_copy(args[0]); binding.moduleName = args[1];
        if (binding.moduleName.front() == '"') {
            if (binding.moduleName.size() < 3 || binding.moduleName.back() != '"') {
                result.error = "invalid AOB module name"; result.line = line.no; return false;
            }
            binding.moduleName = binding.moduleName.substr(1, binding.moduleName.size() - 2);
        }
        uint64_t base = 0;
        if (!resolve_module(env, binding.moduleName, base, result.error) || !script_pattern(args[2], binding.bytes, binding.fixed)) {
            if (result.error.empty()) result.error = "AOB must contain 1..4096 complete byte/wildcard tokens and a fixed byte";
            result.line = line.no; return false;
        }
        binding.module = *std::find_if(prerequisites.modules.begin(), prerequisites.modules.end(), [&](const auto& entry) { return entry.base == base; });
        if (std::none_of(prerequisites.stamps.begin(), prerequisites.stamps.end(), [&](const auto& stamp) { return stamp.module.base == base; })) {
            ScriptModuleStamp stamp;
            if (!capture_module_stamp(session, binding.module, stamp, result.error)) { result.line = line.no; return false; }
            prerequisites.stamps.push_back(std::move(stamp));
        }
        if (!scan_script_module(session, binding, result.error, cancel, progress)) {
            if (cancel && cancel->load() && result.error.empty()) result.error = "scan cancelled";
            result.line = line.no; return false;
        }
        env.sym[binding.symbol] = {binding.address};
        env.fixedOrigins.insert(binding.symbol);
        prerequisites.aobs.push_back(std::move(binding));
    }
    // aobscan(symbol, bytes): scan every readable region in the process. No module
    // is bound, so there is no module stamp; the address is verified by re-reading
    // it, and rechecked (by a fresh whole-process scan) before publication.
    for (const auto& line : lines) {
        std::string inner;
        if (!is_call_directive(line.text, "aobscan", inner)) continue;
        const auto args = split_args(inner);
        if (args.size() != 2) { result.error = "usage: aobscan(symbol, bytes)"; result.line = line.no; return false; }
        ScriptAobBinding binding;
        binding.line = line.no;
        binding.symbol = lower_copy(args[0]);
        binding.wholeProcess = true;
        if (!script_pattern(args[1], binding.bytes, binding.fixed)) {
            result.error = "AOB must contain 1..4096 complete byte/wildcard tokens and a fixed byte";
            result.line = line.no; return false;
        }
        if (!scan_script_module(session, binding, result.error, cancel, progress)) {
            if (cancel && cancel->load() && result.error.empty()) result.error = "scan cancelled";
            result.line = line.no; return false;
        }
        env.sym[binding.symbol] = {binding.address};
        env.fixedOrigins.insert(binding.symbol);
        prerequisites.aobs.push_back(std::move(binding));
    }
    if (!resolveDefinitions()) return false;
    // Assertions are evaluated only after every fixed module/AOB/define binding,
    // but before any runtime cave address can exist.
    for (const auto& line : lines) {
        std::string inner;
        if (!is_call_directive(line.text, "assert", inner)) continue;
        const auto args = split_args(inner);
        ScriptAssertion assertion;
        assertion.line = line.no;
        Integer address;
        if (args.size() != 2 || !resolve_expr(env, args[0], address, result.error) ||
            !script_pattern(args[1], assertion.expected, assertion.fixed)) {
            if (result.error.empty()) result.error = "usage: assert(fixedAddress, 1..4096 expected byte/wildcard tokens)";
            result.line = line.no; return false;
        }
        assertion.address = address.magnitude;
        if (!assertion_snapshot(session, assertion, result.error)) { result.line = line.no; return false; }
        prerequisites.assertions.push_back(std::move(assertion));
    }
    return true;
}

bool recheck_script_prerequisites(const TargetSessionPin& session, const ScriptPrerequisites& prerequisites,
                                 std::string& error, std::atomic<bool>* cancel = nullptr) {
    std::vector<ModuleEntry> modules;
    if (!session.modules(modules)) { error = "module snapshot is no longer complete"; return false; }
    for (const auto& stamp : prerequisites.stamps) {
        const auto found = std::find_if(modules.begin(), modules.end(), [&](const auto& module) {
            return module.base == stamp.module.base && module.size == stamp.module.size &&
                _wcsicmp(module.name.c_str(), stamp.module.name.c_str()) == 0 &&
                _wcsicmp(module.path.c_str(), stamp.module.path.c_str()) == 0;
        });
        MEMORY_BASIC_INFORMATION mapping{};
        std::vector<uint8_t> bytes(stamp.headers.size());
        if (found == modules.end() || !session.query(stamp.module.base, mapping) || !same_mapping(mapping, stamp.mapping) ||
            !session.read(stamp.module.base, bytes.data(), bytes.size()) || bytes != stamp.headers) {
            error = "bound module image, headers or mapping changed before publication"; return false;
        }
    }
    for (const auto& assertion : prerequisites.assertions) {
        for (const auto& expected : assertion.mappings) {
            MEMORY_BASIC_INFORMATION mapping{};
            if (!session.query((uintptr_t)expected.BaseAddress, mapping) || !same_mapping(mapping, expected)) {
                error = "assertion mapping changed before publication"; return false;
            }
        }
        std::vector<uint8_t> bytes(assertion.observed.size());
        if (!session.read(assertion.address, bytes.data(), bytes.size()) || bytes != assertion.observed) {
            error = "assertion snapshot changed before publication (line " + std::to_string(assertion.line) + ")"; return false;
        }
    }
    for (const auto& expected : prerequisites.aobs) {
        auto current = expected;
        if (!scan_script_module(session, current, error, cancel) ||
            current.address != expected.address || current.observed != expected.observed) {
            if (error.empty()) error = "module AOB identity changed before publication";
            return false;
        }
    }
    return true;
}

PatchAdmissionMapping admission_mapping(const MEMORY_BASIC_INFORMATION& mapping) {
    return {(uintptr_t)mapping.BaseAddress, mapping.RegionSize, (uintptr_t)mapping.AllocationBase,
            mapping.AllocationProtect, mapping.Protect, mapping.State, mapping.Type};
}

struct ScriptAdmissionContext {
    TargetSessionPin session;
    TargetArchitecture architecture = TargetArchitecture::Unknown;
    std::vector<ScriptAllocation> caves;
};

PatchAdmissionSource script_admission_source(const std::shared_ptr<ScriptAdmissionContext>& context) {
    PatchAdmissionSource source;
    source.owner = context;
    source.session = [](void* opaque, PatchAdmissionSession& output) noexcept {
        try {
            const auto& context = *static_cast<ScriptAdmissionContext*>(opaque);
            output = {context.session.pid(), context.session.identity(), context.session.liveness() == TargetLife::Running,
                context.architecture == TargetArchitecture::X64 ? PatchAdmissionArchitecture::X64 : PatchAdmissionArchitecture::Unknown};
            return output.running;
        } catch (...) { return false; }
    };
    source.modules = [](void* opaque, size_t cap, std::vector<PatchAdmissionModule>& output) {
        const auto& context = *static_cast<ScriptAdmissionContext*>(opaque);
        std::vector<ModuleEntry> modules;
        if (!context.session.modules(modules, nullptr, cap)) return false;
        std::vector<PatchAdmissionModule> staged;
        staged.reserve(modules.size());
        for (const auto& module : modules) staged.push_back({module.base, module.size});
        output = std::move(staged);
        return true;
    };
    source.query = [](void* opaque, uintptr_t address, PatchAdmissionMapping& output) noexcept {
        try {
            MEMORY_BASIC_INFORMATION mapping{};
            if (!static_cast<ScriptAdmissionContext*>(opaque)->session.query(address, mapping)) return false;
            output = admission_mapping(mapping);
            return true;
        } catch (...) { return false; }
    };
    source.read = [](void* opaque, uintptr_t address, void* output, size_t size, size_t& actual) noexcept {
        actual = 0;
        try {
            if (!static_cast<ScriptAdmissionContext*>(opaque)->session.read(address, output, size)) return false;
            actual = size; return true;
        } catch (...) { return false; }
    };
    source.validate_cave = [](void* opaque, const PatchAdmissionSession& identity, const PatchAdmissionCave& cave,
                              PatchAdmissionCaveRequirement requirement) noexcept {
        try {
            const auto& context = *static_cast<ScriptAdmissionContext*>(opaque);
            if (identity.pid != context.session.pid() || identity.id != context.session.identity() ||
                context.session.liveness() != TargetLife::Running) return false;
            const auto declared = std::find_if(context.caves.begin(), context.caves.end(), [&](const auto& allocation) {
                return allocation.addr == cave.address && allocation.span == cave.span;
            });
            if (declared == context.caves.end() || !declared->size) return false;
            for (const auto& allocation : context.session.exec_allocations()) {
                if (allocation.addr != cave.address || allocation.span != cave.span || allocation.size != declared->size ||
                    allocation.sessionID != identity.id) continue;
                return requirement == PatchAdmissionCaveRequirement::OwnedUnpublished
                    ? allocation.life == ExecAllocationLife::Unpublished
                    : allocation.life != ExecAllocationLife::Unpublished;
            }
            return false;
        } catch (...) { return false; }
    };
    return source;
}

struct ScriptPreparedPatch {
    int line = 0;
    uintptr_t address = 0;
    std::vector<uint8_t> original, replacement;
    std::shared_ptr<const PatchAdmissionCertificate> certificate;
    bool attempted = false;
};

struct ScriptPreparedCave {
    ScriptAllocation allocation;
    std::vector<uint8_t> bytes;
    size_t codeSize = 0;
};

bool relative_target(uintptr_t instruction, size_t length, const uint8_t* displacement, uintptr_t& target) {
    int32_t offset = 0;
    std::memcpy(&offset, displacement, sizeof(offset));
    if (instruction > UINTPTR_MAX - length) return false;
    return add_signed(instruction + length, (int64_t)offset, target);
}

bool verify_cave_body(const ScriptPreparedCave& cave, uintptr_t returnAddress,
                      bool expert, std::string& error) {
    if (!cave.codeSize || cave.codeSize > cave.allocation.size) {
        error = "cave body size is outside its owned allocation";
        return false;
    }
    const CaveBodyEffects effects = analyze_cave_body(
        cave.bytes.data(), cave.codeSize, cave.allocation.addr, returnAddress);
    if (!effects.decoded) {
        error = "cave body refused: " + effects.reason;
        return false;
    }
    if (effects.hasRipRelative) {
        error = "cave body refused: " + effects.reason;
        return false;
    }
    if (!effects.stackBalanced) {
        error = "cave body refused: " + effects.reason;
        return false;
    }
    if (!effects.endsAtContinuation) {
        error = "cave body refused: " + effects.reason;
        return false;
    }
    if (!effects.branchesStayInside) {
        error = "cave body refused: " + effects.reason;
        return false;
    }
    if (!expert) {
        if (effects.hasCall) {
            error = "cave body calls another function; enable the Expert cave acknowledgement to admit it";
            return false;
        }
        if (effects.hasBranch) {
            error = "cave body has an internal branch; enable the Expert cave acknowledgement to admit it";
            return false;
        }
        if (effects.writesFlags) {
            char detail[96];
            std::snprintf(detail, sizeof(detail),
                          " (decoded=%d stack=%d ends=%d call=%d branch=%d rip=%d)",
                          effects.decoded ? 1 : 0, effects.stackBalanced ? 1 : 0,
                          effects.endsAtContinuation ? 1 : 0, effects.hasCall ? 1 : 0,
                          effects.hasBranch ? 1 : 0, effects.hasRipRelative ? 1 : 0);
            error = "cave body changes CPU flags; enable the Expert cave acknowledgement to admit it";
            error += detail;
            return false;
        }
    }
    return true;
}

} // namespace

struct ScriptPatchState {
    TargetSessionPin session;
    PatchAdmissionSource source;
    ScriptPrerequisites prerequisites;
    std::vector<ScriptPreparedPatch> patches;
    std::vector<ScriptPreparedCave> caves;
    std::vector<uint8_t> scratch;
    std::string identitySource;
    uint64_t scriptID = 0;
    std::weak_ptr<DebugController> controller;
    std::mutex operation;
    bool applied = false;
    bool memoryAttempted = false;
};

namespace {
std::atomic<uint64_t> nextScriptID{1};

PatchAdmissionStoppedView script_stopped_view(const ScriptPatchState& state, const std::vector<DebugThreadView>& threads) {
    PatchAdmissionStoppedView stopped;
    stopped.sessionOwner = state.source.owner;
    stopped.pid = state.session.pid();
    stopped.sessionID = state.session.identity();
    stopped.complete = !threads.empty() && threads.size() <= patch_admission_limits::max_threads &&
        std::all_of(threads.begin(), threads.end(), [](const auto& thread) {
            return thread.tid && (thread.context.ContextFlags & CONTEXT_CONTROL) == CONTEXT_CONTROL &&
                thread.context.Rip && thread.context.Rip < (uintptr_t(1) << 47);
        });
    if (!stopped.complete) return stopped;
    stopped.threads.reserve(threads.size());
    for (const auto& thread : threads) stopped.threads.push_back({thread.tid, (uintptr_t)thread.context.Rip,
        (thread.context.ContextFlags & CONTEXT_CONTROL) == CONTEXT_CONTROL && thread.context.Rip != 0});
    return stopped;
}

bool patch_metadata_unchanged(ScriptPatchState& state, const ScriptPreparedPatch& patch, std::string& error) {
    const auto& evidence = patch.certificate->data();
    for (const auto& expected : evidence.imageMappings) {
        MEMORY_BASIC_INFORMATION mapping{};
        if (!state.session.query(expected.base, mapping) || admission_mapping(mapping) != expected) {
            error = "owned patch image mapping changed; byte undo refused"; return false;
        }
    }
    auto unchanged = [&](uintptr_t address, std::span<const uint8_t> expected) {
        state.scratch.resize(expected.size());
        return state.session.read(address, state.scratch.data(), state.scratch.size()) &&
            std::equal(expected.begin(), expected.end(), state.scratch.begin());
    };
    if (!unchanged(evidence.pe.module.base, evidence.headers) ||
        !unchanged(evidence.pe.module.base + evidence.pdataEntryRva, evidence.pdata) ||
        !unchanged(evidence.pe.module.base + evidence.functionIdentity.unwindRva, evidence.leafUnwind)) {
        error = "owned patch PE identity or function provenance changed; byte undo refused"; return false;
    }
    if (!evidence.vendorTolerant) {
        uint8_t continuation = 0;
        if (!state.session.read(patch.address + 5, &continuation, 1) || continuation != 0xc3) {
            error = "owned patch continuation changed; byte undo refused"; return false;
        }
    }
    return true;
}

DebugWorkResult restore_script_state(const std::shared_ptr<ScriptPatchState>& state,
                                    const std::vector<DebugThreadView>& threads, std::string& error) {
    if (!script_stopped_view(*state, threads).complete) { error = "complete stopped thread evidence is unavailable"; return DebugWorkResult::RecoveryPending; }
    std::string cleanup;
    bool complete = state->session.retry_write_cleanup(&cleanup);
    if (!complete && error.empty()) error = cleanup;
    for (auto iterator = state->patches.rbegin(); iterator != state->patches.rend(); ++iterator) {
        auto& patch = *iterator;
        if (!patch.attempted) continue;
        std::string failure;
        if (std::any_of(threads.begin(), threads.end(), [&](const auto& thread) {
            return thread.context.Rip > patch.address && thread.context.Rip < patch.address + patch.original.size();
        })) {
            complete = false; if (error.empty()) error = "stopped RIP is inside an owned patch instruction; byte undo retained"; continue;
        }
        if (!patch_metadata_unchanged(*state, patch, failure)) {
            complete = false; if (error.empty()) error = std::move(failure); continue;
        }
        state->scratch.resize(patch.original.size());
        if (!state->session.read(patch.address, state->scratch.data(), state->scratch.size())) {
            complete = false; if (error.empty()) error = "owned patch readback failed; byte undo retained"; continue;
        }
        bool ownedBytes = true;
        for (size_t i = 0; i < state->scratch.size(); ++i)
            if (state->scratch[i] != patch.original[i] && state->scratch[i] != patch.replacement[i]) ownedBytes = false;
        if (!ownedBytes) {
            complete = false; if (error.empty()) error = "patch contains another writer's bytes; stale undo refused"; continue;
        }
        if (state->scratch != patch.original) state->session.write(patch.address, patch.original.data(), patch.original.size());
        const bool clean = state->session.retry_write_cleanup(&failure);
        state->scratch.resize(patch.original.size());
        const bool restored = state->session.read(patch.address, state->scratch.data(), state->scratch.size()) && state->scratch == patch.original;
        if (clean && restored) patch.attempted = false;
        else { complete = false; if (error.empty()) error = failure.empty() ? "original patch bytes are not verified; stop retained" : std::move(failure); }
    }
    if (!state->session.retry_write_cleanup(&cleanup)) { complete = false; if (error.empty()) error = cleanup; }
    if (std::any_of(state->patches.begin(), state->patches.end(), [](const auto& patch) { return patch.attempted; })) complete = false;
    if (complete) state->applied = false;
    return complete ? DebugWorkResult::Complete : DebugWorkResult::RecoveryPending;
}
} // namespace

std::string patch_conflict(uintptr_t at, size_t size, const std::vector<ActiveScript>& busy) {
    if (!at || !size || size > UINTPTR_MAX - at) return "invalid patch range";
    for (const auto& owner : busy) {
        for (const auto& r : owner.restore) {
            if (!r.first || r.second.empty() || r.second.size() > UINTPTR_MAX - r.first)
                return "invalid active patch range";
            if (at < r.first + r.second.size() && r.first < at + size)
                return "address is already patched by '" + owner.name + "'; disable it first";
        }
        for (const auto& a : owner.allocs) {
            if (!a.addr || !a.size || a.span < a.size || a.span > UINTPTR_MAX - a.addr)
                return "invalid active allocation range";
            if (at < a.addr + a.span && a.addr < at + size)
                return "address is already patched/allocated by '" + owner.name + "'; disable it first";
        }
    }
    return {};
}

bool asm_block(const std::string& src, uintptr_t at, std::vector<uint8_t>& out, AsmResult& res) {
    res = AsmResult{};
    out.clear();
    if (!validate_source(src, res)) return false;
    std::vector<uint8_t> encoded;
    std::string cur;
    std::vector<std::string> raw;
    for (char c : src) { if (c == '\n') { raw.push_back(cur); cur.clear(); } else cur += c; }
    raw.push_back(cur);
    uint64_t rip = at;
    for (size_t i = 0; i < raw.size(); ++i) {
        std::string s = trim_copy(strip_comment(raw[i]));
        if (s.empty()) continue;
        if (s.rfind("#error", 0) == 0 && (s.size() == 6 || std::isspace((unsigned char)s[6]))) {
            std::string msg = trim_copy(s.substr(6));
            res.error = msg.empty() ? "script blocked by #error directive" : msg;
            res.line = (int)i + 1;
            return false;
        }
        uint8_t buf[32];
        char err[192];
        size_t n = umf_asm_encode(s.c_str(), rip, buf, sizeof(buf), err, sizeof(err));
        if (!n) {
            res.error = err[0] ? err : "could not assemble";
            res.line = (int)i + 1;
            return false;
        }
        if (n > UINTPTR_MAX - rip) {
            res.error = "instruction address overflow";
            res.line = (int)i + 1;
            return false;
        }
        encoded.insert(encoded.end(), buf, buf + n);
        rip += n;
    }
    if (encoded.empty()) { res.error = "nothing to assemble"; return false; }
    out = std::move(encoded);
    res.ok = true;
    return true;
}

bool asm_enable(Target& t, const std::string& src, const std::string& name,
                ActiveScript& out, AsmResult& res, bool dry,
                const std::vector<ActiveScript>* active,
                std::atomic<bool>* cancel, std::atomic<float>* progress,
                bool expert) {
    struct AsmDiag {
        const AsmResult& result;
        ~AsmDiag() {
            if (result.ok || GetEnvironmentVariableW(L"HX_ASM_DIAG", nullptr, 0) == 0) return;
            fprintf(stderr, "[asm-diag] %s (line %d)\n", result.error.c_str(), result.line);
        }
    } asmDiag{res};
    res = AsmResult{};
    if (!out.restore.empty() || !out.allocs.empty()) {
        res.error = "output still owns patches or caves; Disable it before reusing it";
        return false;
    }
    out = ActiveScript{};
    auto session = t.pin_session();
    if (!session) { res.error = "attach to a target process first"; return false; }
    std::string architectureError;
    if (t.architecture(&architectureError) != TargetArchitecture::X64) {
        res.error = architectureError.empty() ? "script patches require a confirmed x64 target" : architectureError;
        return false;
    }
    if (!validate_source(src, res)) return false;

    ActiveScript act;
    act.pid = session.pid();
    act.sessionID = session.identity();
    auto fail_cleanup = [&]() -> bool {
        std::string error;
        if (asm_disable(t, act, &error)) return true;
        res.error += (res.error.empty() ? "" : "; ") + std::string("cleanup incomplete: ") + error;
        out = std::move(act);
        return false;
    };

    try {

    ActiveScript lifetimeOwner;
    lifetimeOwner.name = "target executable lifetime ownership";
    for (const auto& cave : t.exec_allocations())
        lifetimeOwner.allocs.push_back({cave.addr, cave.size, cave.span});
    std::vector<ActiveScript> lifetimeBusy;
    if (!lifetimeOwner.allocs.empty()) lifetimeBusy.push_back(std::move(lifetimeOwner));

    // ── collect the [ENABLE] lines (default to the whole text) ──
    std::vector<SrcLine> lines;
    {
        std::vector<std::string> raw;
        std::string cur;
        for (char c : src) { if (c == '\n') { raw.push_back(cur); cur.clear(); } else cur += c; }
        raw.push_back(cur);
        int sect = 1;
        bool saw = false;
        for (size_t i = 0; i < raw.size(); ++i) {
            std::string s = trim_copy(strip_comment(raw[i]));
            if (s.empty()) continue;
            std::string ls = lower_copy(s);
            if (ls == "[enable]") { sect = 1; saw = true; continue; }
            if (ls == "[disable]") { sect = 2; saw = true; continue; }
            if (saw && sect != 1) continue;
            // expand the pushad/popad macros in place, keeping the source line
            // number so any error still points at the macro the user wrote
            if (ls == "pushad" || ls == "pushaq") {
                if (lines.size() > kMaxAsmLines - std::size(kPushAll)) {
                    res.error = "expanded script exceeds the 65536-line budget";
                    res.line = (int)i + 1; return false;
                }
                for (const char* e : kPushAll) lines.push_back({(int)i + 1, e});
                continue;
            }
            if (ls == "popad" || ls == "popaq") {
                if (lines.size() > kMaxAsmLines - std::size(kPopAll)) {
                    res.error = "expanded script exceeds the 65536-line budget";
                    res.line = (int)i + 1; return false;
                }
                for (const char* e : kPopAll) lines.push_back({(int)i + 1, e});
                continue;
            }
            if (lines.size() == kMaxAsmLines) {
                res.error = "expanded script exceeds the 65536-line budget";
                res.line = (int)i + 1; return false;
            }
            lines.push_back({(int)i + 1, s});
        }
    }
    if (lines.empty()) { res.error = "nothing to assemble (the [ENABLE] section is empty)"; return false; }

    Env env{&t, {}};
    ScriptPrerequisites prerequisites;
    if (!script_prerequisites(session, lines, env, prerequisites, res, cancel, progress)) return false;
    act.name = name;
    act.source = src;
    act.allocs.reserve(lines.size()); // ownership insertion cannot throw after allocation
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    const size_t page = si.dwPageSize;

    // ── parse/resolve, then allocate, then write ──
    // Layout never touches the target's address space. During the first pass a
    // cave symbol resolves to a plausible placeholder, so every patch span is
    // known before any cave is reserved; ownership is checked on that layout, and
    // only then are caves allocated and the layout rebuilt with real addresses.
    // All admitted instruction forms are fixed-size, so the rebuilt spans must be
    // identical — a difference is refused rather than patched.
    struct Item { int no; uint64_t addr; std::vector<uint8_t> bytes; int cave; };
    struct Seg { int no; uint64_t addr; std::vector<uint8_t> bytes; int cave; std::vector<uint8_t> orig; };
    struct PendingCave { std::string key; uint64_t size; size_t span; uint64_t nearHint; int line; };
    const Env resolvedEnv = env;
    std::vector<PendingCave> pendingCaves;
    struct ResolvedSpan { uint64_t addr; size_t size; int cave; };
    std::vector<ResolvedSpan> resolvedSpans;
    // Placeholder base: the first resolvable numeric/module origin, so rel32
    // distances stay in range while laying out. Pure-cave scripts fall back to a
    // small page-aligned address because all of their references are relative.
    uint64_t placeholderBase = 0;
    for (const auto& L : lines) {
        if (L.text.size() < 2 || L.text.back() != ':') continue;
        std::string head = trim_copy(L.text.substr(0, L.text.size() - 1));
        if (head.empty()) continue;
        bool ident_only = true;
        for (char c : head) if (!ident_char(c)) { ident_only = false; break; }
        if (ident_only && !numeric_head(head)) continue;
        Integer value;
        std::string error;
        if (resolve_expr(env, head, value, error) && !value.negative) { placeholderBase = value.magnitude; break; }
    }
    if (!placeholderBase) placeholderBase = 0x10000;

    std::vector<Item> items;
    std::vector<Seg> segs;
    for (int phase = 0; phase < 2; ++phase) {
    env = resolvedEnv;
    act.notes.clear();
    items.clear();
    segs.clear();

    // ── 1. directives ──
    std::unordered_set<std::string> labels;
    size_t reserved = 0;
    size_t nextCave = 0;
    for (auto& L : lines) {
        std::string inner;
        for (const char* directive : { "globalalloc", "fullaccess", "loadlibrary", "createthread" }) {
            if (is_call_directive(L.text, directive, inner)) {
                res.error = std::string("unsupported directive: ") + directive;
                res.line = L.no;
                fail_cleanup();
                return false;
            }
        }
        if (is_call_directive(L.text, "alloc", inner)) {
            auto a = split_args(inner);
            if (a.size() < 2 || a.size() > 3 || a[0].empty()) {
                res.error = "usage: alloc(name, size[, nearAddress])";
                res.line = L.no; fail_cleanup(); return false;
            }
            uint64_t size = 0;
            if (!num_parse(a[1], false, size) || size == 0 || size > (16u << 20)) {
                res.error = "alloc size must be between 1 and 16777216";
                res.line = L.no; fail_cleanup(); return false;
            }
            size_t span = ((size_t)size + page - 1) / page * page;
            if (span > kMaxAsmAllocBytes - reserved) {
                res.error = "caves exceed the 64 MiB aggregate reservation budget";
                res.line = L.no; fail_cleanup(); return false;
            }
            std::string key = lower_copy(a[0]);
            if (env.sym.count(key)) {
                res.error = "symbol is already defined: " + a[0];
                res.line = L.no; fail_cleanup(); return false;
            }
            Integer nearAddr;
            if (a.size() >= 3 && !a[2].empty()) {
                std::string e;
                if (!resolve_expr(env, a[2], nearAddr, e)) {
                    res.error = e; res.line = L.no; fail_cleanup(); return false;
                }
            }
            if (phase == 0) {
                // Resolve only: no target memory is touched until ownership passes.
                // Placeholder addresses only order the layout pass (replaced with
                // real allocations in phase 1). Guard the addition so a hostile or
                // huge origin cannot wrap the layout cursor.
                const uint64_t caveSpan =
                    static_cast<uint64_t>(pendingCaves.size()) * static_cast<uint64_t>(page);
                const uint64_t head = 0x10000000ull + caveSpan;   /* small; cannot overflow */
                if (placeholderBase > UINT64_MAX - head) {
                    res.error = "cave placeholder address overflows";
                    res.line = L.no; fail_cleanup(); return false;
                }
                uint64_t placeholder = placeholderBase + head;
                pendingCaves.push_back({key, size, span, nearAddr.magnitude, L.no});
                env.sym[key] = {placeholder};
                act.notes.push_back("alloc " + a[0] + " (" + std::to_string(size) + " bytes)");
            } else {
                if (nextCave >= pendingCaves.size() || act.allocs.size() != pendingCaves.size()) {
                    res.error = "cave allocation order changed between passes";
                    res.line = L.no; fail_cleanup(); return false;
                }
                env.sym[key] = {act.allocs[nextCave].addr};
                act.notes.push_back("alloc " + a[0] + " = " + hexs(act.allocs[nextCave].addr) + " (" +
                                    std::to_string(size) + " bytes)");
                ++nextCave;
            }
            reserved += span;
            continue;
        }
        if (is_call_directive(L.text, "label", inner)) {
            for (auto& nm : split_args(inner))
                if (!nm.empty()) labels.insert(lower_copy(nm));
            continue;
        }
        if (is_call_directive(L.text, "define", inner)) {
            if (prerequisites.definitions.contains(L.no)) continue;
            auto a = split_args(inner);
            if (a.size() != 2 || a[0].empty()) {
                res.error = "usage: define(name, value)";
                res.line = L.no; fail_cleanup(); return false;
            }
            std::string key = lower_copy(a[0]);
            if (env.sym.count(key)) {
                res.error = "symbol is already defined: " + a[0];
                res.line = L.no; fail_cleanup(); return false;
            }
            Integer v;
            std::string e;
            if (!resolve_expr(env, a[1], v, e, true, true)) {
                res.error = e; res.line = L.no; fail_cleanup(); return false;
            }
            env.sym[key] = v;
            env.fixedOrigins.insert(key);
            continue;
        }
    }

    // Any `name:` line with a plain identifier head is also a label.
    for (auto& L : lines) {
        if (L.text.back() != ':') continue;
        std::string head = trim_copy(L.text.substr(0, L.text.size() - 1));
        if (head.empty()) continue;
        bool ident_only = true;
        for (char c : head) if (!ident_char(c)) { ident_only = false; break; }
        uint64_t dummy;
        if (ident_only && !numeric_head(head) && !num_parse(head, true, dummy))
            labels.insert(lower_copy(head));
    }

    // ── 2. layout (repeat until the symbol table stabilizes) ──
    bool hadAssert = false;
    for (const auto& L : lines) {
        std::string inner;
        if (is_call_directive(L.text, "assert", inner)) { hadAssert = true; break; }
    }
    bool converged = false;
    for (int iter = 0; iter < 8 && !converged; ++iter) {
        auto before = env.sym;
        items.clear();
        uint64_t cur = 0;
        int curCave = -1;
        bool haveCur = false;
        for (auto& L : lines) {
            std::string inner;
            if (is_call_directive(L.text, "alloc", inner) ||
                is_call_directive(L.text, "label", inner) ||
                is_call_directive(L.text, "define", inner) ||
                is_call_directive(L.text, "assert", inner) ||
                is_call_directive(L.text, "aobscanmodule", inner) ||
                is_call_directive(L.text, "aobscan", inner) ||
                is_ignored_directive(L.text))
                continue;

            if (L.text.back() == ':') {
                std::string head = trim_copy(L.text.substr(0, L.text.size() - 1));
                if (head.empty()) {
                    res.error = "empty label"; res.line = L.no; fail_cleanup(); return false;
                }
                bool ident_only = true;
                for (char c : head) if (!ident_char(c)) { ident_only = false; break; }
                uint64_t numv;
                bool isnum = num_parse(head, true, numv);
                if (ident_only && !isnum && !numeric_head(head)) {
                    std::string key = lower_copy(head);
                    auto it = env.sym.find(key);
                    int cave = -1;
                    if (it != env.sym.end())
                        for (size_t i = 0; i < act.allocs.size(); ++i)
                            if (!it->second.negative && it->second.magnitude == act.allocs[i].addr) {
                                cave = (int)i; break;
                            }
                    // Before allocation a cave symbol still names a cave, by key.
                    if (cave < 0)
                        for (size_t i = 0; i < pendingCaves.size(); ++i)
                            if (pendingCaves[i].key == key) { cave = (int)i; break; }
                    if (cave >= 0 || env.fixedOrigins.contains(key)) {
                        if (it == env.sym.end() || it->second.negative || !it->second.magnitude) {
                            res.error = "fixed origin is not a valid address: " + head;
                            res.line = L.no; fail_cleanup(); return false;
                        }
                        cur = it->second.magnitude; // entering a code cave
                        curCave = cave;
                        haveCur = true;
                    } else {
                        if (!haveCur) {
                            res.error = "label '" + head + "' has no address yet — put an origin line "
                                        "(like \"game.exe\"+1A2B3C: or newmem:) before it";
                            res.line = L.no; fail_cleanup(); return false;
                        }
                        env.sym[key] = {cur};       // label marks the current address
                    }
                } else {
                    Integer a;
                    std::string e;
                    if (!resolve_expr(env, head, a, e)) {
                        res.error = e; res.line = L.no; fail_cleanup(); return false;
                    }
                    cur = a.magnitude;
                    curCave = -1;
                    for (size_t i = 0; i < act.allocs.size(); ++i) {
                        const auto& cr = act.allocs[i];
                        if (cur >= cr.addr && cur < cr.addr + cr.span) { curCave = (int)i; break; }
                    }
                    haveCur = true;
                }
                continue;
            }

            if (!haveCur) {
                res.error = "no address set — add an origin line like \"game.exe\"+1A2B3C: or newmem:";
                res.line = L.no; fail_cleanup(); return false;
            }

            std::string sub, substituted, error;
            if (!substitute_syms(env, L.text, labels, cur, substituted, error) ||
                !fold_arith(substituted, sub, error)) {
                res.error = error;
                res.line = L.no; fail_cleanup(); return false;
            }
            uint8_t buf[32];
            char err[192];
            size_t n = umf_asm_encode(sub.c_str(), cur, buf, sizeof(buf), err, sizeof(err));
            if (!n) {
                // Give a clear diagnostic when a branch targets an undefined label.
                std::string missingLabel;
                {
                    size_t sp = L.text.find_first_of(" \t");
                    if (sp != std::string::npos) {
                        std::string mn = lower_copy(trim_copy(L.text.substr(0, sp)));
                        std::string op = trim_copy(L.text.substr(sp + 1));
                        std::string opl = lower_copy(op);
                        bool isIdent = !opl.empty();
                        for (char c : opl) if (!ident_char(c)) { isIdent = false; break; }
                        if (isIdent && !numeric_head(opl) && !env.sym.count(opl)) {
                            if (labels.count(opl)) {
                                missingLabel = "label '" + op + "' is declared but never defined (add a '" + op + ":' line)";
                            } else if (mn == "jmp" || mn == "call" || (!mn.empty() && mn[0] == 'j')) {
                                missingLabel = "undefined label '" + op + "' (declare/define '" + op + ":')  ->  " + L.text;
                            }
                        }
                    }
                }
                if (!missingLabel.empty()) {
                    res.error = missingLabel;
                } else {
                    res.error = (err[0] ? std::string(err) : std::string("could not assemble")) +
                                "  ->  " + L.text;
                }
                res.line = L.no; fail_cleanup(); return false;
            }
            // rel32 reach is checked by the encoder. Check all other address
            // advances too, before a wrapped cursor can become an origin/label.
            if (!cur || n > UINTPTR_MAX - cur) {
                res.error = "invalid or overflowing instruction range";
                res.line = L.no; fail_cleanup(); return false;
            }
            items.push_back({L.no, cur, std::vector<uint8_t>(buf, buf + n), curCave});
            cur += n;
        }
        if (env.sym == before) converged = true;
    }
    if (!converged) {
        res.error = "script layout did not stabilize (check for labels defined more than once)";
        fail_cleanup();
        return false;
    }
    for (const auto& l : labels) {
        if (!env.sym.count(l)) {
            res.error = "label '" + l + "' is declared but never defined (add a '" + l + ":' line)";
            fail_cleanup();
            return false;
        }
    }
    if (items.empty()) {
        res.error = hadAssert
            ? "assertion passed, but script has no instructions - add at least one instruction"
            : "no instructions to write";
        fail_cleanup();
        return false;
    }

    // Validate individual intervals before merging, including page-rounded slack.
    // A cursor that entered a cave keeps that owner even at its logical end.
    std::vector<const Item*> sorted;
    sorted.reserve(items.size());
    for (const auto& it : items) sorted.push_back(&it);
    std::sort(sorted.begin(), sorted.end(), [](const Item* a, const Item* b) { return a->addr < b->addr; });
    for (size_t i = 1; i < sorted.size(); ++i) {
        if (sorted[i - 1]->addr + sorted[i - 1]->bytes.size() > sorted[i]->addr) {
            res.error = "overlapping writes within this script at " + hexs(sorted[i]->addr);
            res.line = sorted[i]->no; fail_cleanup(); return false;
        }
    }
    for (auto& it : items) {
        uint64_t end = it.addr + it.bytes.size(); // checked during layout
        for (size_t i = 0; i < act.allocs.size(); ++i) {
            const auto& cr = act.allocs[i];
            if (it.cave != (int)i && !(it.addr < cr.addr + cr.span && cr.addr < end)) continue;
            if (it.addr < cr.addr || end > cr.addr + cr.size) {
                res.error = "write exceeds the declared cave bounds at " + hexs(it.addr);
                res.line = it.no; fail_cleanup(); return false;
            }
            it.cave = (int)i;
        }
    }

    // Merge only adjacent writes with the same owner, preserving source order.
    for (auto& it : items) {
        if (!segs.empty() && segs.back().cave == it.cave &&
            segs.back().addr + segs.back().bytes.size() == it.addr)
            segs.back().bytes.insert(segs.back().bytes.end(), it.bytes.begin(), it.bytes.end());
        else
            segs.push_back({it.no, it.addr, std::move(it.bytes), it.cave, {}});
    }

    // Ownership first: a rejected patch must not reserve a cave. Cave-internal
    // segments are excluded because their placeholder/cave addresses are ours by
    // construction (VirtualAllocEx never hands back live or retained memory).
    if (phase == 0) {
        if (active) {
            for (const auto& s : segs) {
                if (s.cave >= 0) continue;
                std::string conflict = patch_conflict((uintptr_t)s.addr, s.bytes.size(), *active);
                if (!conflict.empty()) {
                    res.error = conflict;
                    res.line = s.no; fail_cleanup(); return false;
                }
            }
        }
        for (const auto& s : segs) {
            if (s.cave >= 0) continue;
            std::string conflict = patch_conflict((uintptr_t)s.addr, s.bytes.size(), lifetimeBusy);
            if (!conflict.empty()) {
                res.error = conflict;
                res.line = s.no; fail_cleanup(); return false;
            }
        }
        // Record the exact shape, then reserve every cave in source order.
        resolvedSpans.clear();
        for (const auto& s : segs) resolvedSpans.push_back({s.addr, s.bytes.size(), s.cave});
        for (const auto& cave : pendingCaves) {
            uintptr_t at = t.alloc_exec((uintptr_t)cave.nearHint, (size_t)cave.size);
            if (!at) {
                res.error = "could not allocate a code cave in the target (VirtualAllocEx failed)";
                res.line = cave.line; fail_cleanup(); return false;
            }
            act.allocs.push_back({at, (size_t)cave.size, cave.span});
        }
    } else {
        // The real addresses must not change any span: every admitted form is
        // fixed-size, so a difference means the layout is not trustworthy.
        if (segs.size() != resolvedSpans.size()) {
            res.error = "instruction layout changed after cave allocation";
            fail_cleanup(); return false;
        }
        for (size_t i = 0; i < segs.size(); ++i) {
            if (segs[i].bytes.size() != resolvedSpans[i].size || segs[i].cave != resolvedSpans[i].cave ||
                (segs[i].cave < 0 && segs[i].addr != resolvedSpans[i].addr)) {
                res.error = "instruction layout changed after cave allocation";
                fail_cleanup(); return false;
            }
        }
    }
    } // end parse/allocate phases

    // Prepare all originals and host bookkeeping before publishing any code.
    act.restore.reserve(segs.size());
    for (auto& s : segs) {
        if (s.cave < 0) {
            s.orig.resize(s.bytes.size());
            if (!t.read((uintptr_t)s.addr, s.orig.data(), s.orig.size())) {
                res.error = "could not read the original bytes at " + hexs(s.addr);
                res.line = s.no; fail_cleanup(); return false;
            }
        }
        act.notes.push_back(std::string(dry ? "would " : "") + (s.cave >= 0 ? "fill cave " : "patch ") +
                            hexs(s.addr) + "  " + std::to_string(s.bytes.size()) + " bytes");
    }
    res.notes = act.notes;

    auto state = std::make_shared<ScriptPatchState>();
    state->session = session;
    state->identitySource = src;
    state->scriptID = nextScriptID.fetch_add(1, std::memory_order_relaxed);
    act.scriptID = state->scriptID;
    auto context = std::make_shared<ScriptAdmissionContext>();
    context->session = session;
    context->architecture = TargetArchitecture::X64; // Confirmed for this pinned immutable process above.
    context->caves = act.allocs;
    state->source = script_admission_source(context);
    state->caves.reserve(act.allocs.size());
    for (const auto& a : act.allocs) state->caves.push_back({a, std::vector<uint8_t>(a.size, 0x90), 0});
    for (const auto& s : segs) {
        if (s.cave >= 0) {
            size_t off = (size_t)(s.addr - act.allocs[s.cave].addr);
            auto& cave = state->caves[s.cave];
            std::copy(s.bytes.begin(), s.bytes.end(), cave.bytes.begin() + off);
            cave.codeSize = std::max(cave.codeSize, off + s.bytes.size());
        }
    }
    size_t evidenceBytes = 0, scratchSize = 8;
    std::vector<bool> usedCaves(act.allocs.size());
    for (const auto& s : segs) {
        if (s.cave >= 0) continue;
        PatchAdmissionRequest request{(uintptr_t)s.addr, s.bytes, {}};
        if (s.bytes.size() == 5 && s.bytes[0] == 0xe9) {
            uintptr_t target = 0;
            if (relative_target((uintptr_t)s.addr, 5, s.bytes.data() + 1, target)) {
                for (size_t i = 0; i < act.allocs.size(); ++i) if (act.allocs[i].addr == target) {
                    request.cave = {target, act.allocs[i].span};
                    if (!verify_cave_body(state->caves[i], (uintptr_t)s.addr + 5, expert, res.error)) {
                        res.line = s.no; fail_cleanup(); return false;
                    }
                    usedCaves[i] = true;
                }
            }
        }
        const auto admitted = admit_patch(state->source, request, expert);
        if (!admitted) {
            std::string reason = admitted.status.reason_text();
            // Name the offending address, and add guidance only for the refusal
            // that actually means "this is not a module address". A section-table
            // refusal can happen on a valid in-module origin (vendor PE layout),
            // so it must not claim the address is outside a loaded module.
            char tail[160];
            std::snprintf(tail, sizeof(tail), "  [origin 0x%llX]",
                          (unsigned long long)(uintptr_t)s.addr);
            reason += tail;
            if (reason.find("not in an enumerated") != std::string::npos ||
                reason.find("overlapping module") != std::string::npos)
                reason += "  - the origin is not a patchable address in a loaded module; use the game's main "
                          "executable and \"module.exe\"+offset (Find Writes -> Disasm addresses are image RVAs)";
            res.error = reason;
            res.line = s.no; fail_cleanup(); return false;
        }
        const auto& evidence = admitted.certificate->data();
        // An Expert mid-function origin is certified by containment, not by being
        // the function entry. Report the covering RUNTIME_FUNCTION range so the
        // log answers "what .pdata entry did this patch bind?" without a debugger.
        const uint32_t originRva = static_cast<uint32_t>(s.addr - evidence.pe.module.base);
        if (evidence.vendorTolerant && evidence.functionIdentity.beginRva != originRva)
            res.notes.push_back("mid-function origin " + hexs(s.addr) + " certified inside RUNTIME_FUNCTION " +
                                hexs(evidence.pe.module.base + evidence.functionIdentity.beginRva) + ".." +
                                hexs(evidence.pe.module.base + evidence.functionIdentity.endRva));
        // s.orig is the exact original bytes of the patch prefix. It must match the
        // certified function's prefix (the body may be longer: a 14-byte absolute
        // entry only needs the first fourteen bytes certified, the tail stays
        // original).
        if (s.orig.size() != s.bytes.size() || s.orig.size() > evidence.originalBody.size() ||
            !std::equal(s.orig.begin(), s.orig.end(), evidence.originalBody.begin())) {
            res.error = "original code changed while preparing admission"; res.line = s.no; fail_cleanup(); return false;
        }
        const size_t bytes = evidence.headers.size() + evidence.pdata.size() +
            (evidence.imageMappings.size() + evidence.caveMappings.size()) * sizeof(PatchAdmissionMapping);
        if (bytes > kMaxAsmAllocBytes - evidenceBytes) {
            res.error = "script admission evidence exceeds the 64 MiB budget"; res.line = s.no; fail_cleanup(); return false;
        }
        evidenceBytes += bytes;
        scratchSize = std::max({scratchSize, evidence.headers.size(), evidence.pdata.size()});
        state->patches.push_back({s.no, (uintptr_t)s.addr, s.orig, s.bytes, admitted.certificate, false});
    }
    if (state->patches.empty() || std::any_of(usedCaves.begin(), usedCaves.end(), [](bool used) { return !used; })) {
        res.error = "script must publish verified image entries, and every cave must have an admitted entry/continuation";
        fail_cleanup(); return false;
    }
    for (const auto& cave : state->caves) scratchSize = std::max(scratchSize, cave.bytes.size());
    state->scratch.reserve(scratchSize);
    state->prerequisites = std::move(prerequisites);
    if (dry) {
        // A preview must still prove admission, which needs real cave addresses,
        // so it allocates exactly like an apply and then releases everything. It
        // never writes bytes and never publishes. Ownership was already checked
        // before the allocation, so a conflicting preview reserves nothing.
        if (!fail_cleanup()) return false;
        res.notes.push_back("Admission preview only; apply rechecks the exact bytes, module/AOB/assertions and stopped RIPs.");
        res.ok = true;
        return true;
    }
    act.patchState = state;
    for (const auto& patch : state->patches) act.restore.push_back({patch.address, patch.original});
    auto controller = t.reserve_debugger(res.error);
    if (!controller) { fail_cleanup(); return false; }
    state->controller = controller;
    const bool applied = controller->run_stopped([state, cancel](const auto& threads, std::string& error) {
        const auto stopped = script_stopped_view(*state, threads);
        if (!stopped.complete || !recheck_script_prerequisites(state->session, state->prerequisites, error, cancel)) return DebugWorkResult::Refused;
        for (const auto& patch : state->patches) {
            const auto checked = recheck_patch_admission(*patch.certificate, stopped, PatchAdmissionByteState::Original);
            if (!checked) { error = checked.reason_text(); return DebugWorkResult::Refused; }
        }
        for (const auto& cave : state->caves) {
            state->memoryAttempted = true;
            const bool written = state->session.write(cave.allocation.addr, cave.bytes.data(), cave.bytes.size());
            state->scratch.resize(cave.bytes.size());
            if (!written || !state->session.read(cave.allocation.addr, state->scratch.data(), state->scratch.size()) || state->scratch != cave.bytes) {
                error = "cave initialization/readback failed before publication";
                return restore_script_state(state, threads, error) == DebugWorkResult::Complete ? DebugWorkResult::Refused : DebugWorkResult::RecoveryPending;
            }
        }
        for (auto& patch : state->patches) {
            patch.attempted = true; // Before every false/short/zero-reported publication.
            state->memoryAttempted = true;
            const bool written = state->session.write(patch.address, patch.replacement.data(), patch.replacement.size());
            state->scratch.resize(patch.replacement.size());
            const bool verified = state->session.read(patch.address, state->scratch.data(), state->scratch.size()) && state->scratch == patch.replacement;
            if (!written || !verified) {
                error = "verified entry publication/readback failed; original-byte rollback required";
                return restore_script_state(state, threads, error) == DebugWorkResult::Complete ? DebugWorkResult::Refused : DebugWorkResult::RecoveryPending;
            }
        }
        state->applied = true;
        return DebugWorkResult::Complete;
    }, [state](const auto& threads, std::string& error) { return restore_script_state(state, threads, error); }, res.error);
    if (!applied) { fail_cleanup(); return false; }

    res.ok = true;
    out = std::move(act);
    return true;
    } catch (const std::bad_alloc&) {
        // Do not allocate another diagnostic while handling allocation failure.
        res.ok = false;
        res.error = "out of memory";
        res.notes.clear();
        if (!asm_disable(t, act)) out = std::move(act);
        return false;
    }
}

bool asm_disable(Target& t, ActiveScript& s, std::string* error) {
    if (error) error->clear();
    auto session = t.pin_session();
    if ((!s.restore.empty() || !s.allocs.empty()) &&
        (!session || !s.sessionID || s.sessionID != session.identity() || s.pid != session.pid())) {
        if (error) *error = "script belongs to a different, reopened or detached process session";
        return false;
    }
    if (session && session.liveness() == TargetLife::Exited) {
        s.restore.clear(); // only this exact held process's exit discharges inaccessible undo
        s.allocs.clear();
        s.patchState.reset();
        return true;
    }
    if (s.patchState) {
        const auto state = s.patchState;
        std::lock_guard lock(state->operation);
        if (s.scriptID != state->scriptID || s.source != state->identitySource ||
            state->session.identity() != session.identity() || state->session.pid() != session.pid()) {
            if (error) *error = "script owner identity changed; captured undo must not be reused";
            return false;
        }
        if (auto previous = state->controller.lock(); previous && previous->status().pending()) {
            if (!previous->retry(error)) return false;
        }
        const bool needsUndo = std::any_of(state->patches.begin(), state->patches.end(), [](const auto& patch) { return patch.attempted; });
        if (needsUndo) {
            std::string failure;
            auto controller = t.reserve_debugger(failure);
            if (!controller) { if (error) *error = std::move(failure); return false; }
            state->controller = controller;
            if (!controller->run_stopped([state](const auto& threads, std::string& failure) {
                const auto stopped = script_stopped_view(*state, threads);
                if (!stopped.complete) { failure = "complete stopped thread evidence is unavailable"; return DebugWorkResult::Refused; }
                for (auto& patch : state->patches) {
                    if (!patch.attempted) continue;
                    if (!patch_metadata_unchanged(*state, patch, failure)) return DebugWorkResult::Refused;
                    std::vector<uint8_t> bytes(patch.certificate->data().originalBody.size());
                    if (state->session.read(patch.address, bytes.data(), bytes.size()) && bytes == patch.certificate->data().originalBody) {
                        patch.attempted = false; // Verified original state needs no byte replay.
                        continue;
                    }
                    const auto checked = recheck_patch_admission(*patch.certificate, stopped, PatchAdmissionByteState::Installed);
                    if (!checked) { failure = checked.reason_text(); return DebugWorkResult::Refused; }
                }
                return restore_script_state(state, threads, failure);
            }, [state](const auto& threads, std::string& failure) { return restore_script_state(state, threads, failure); }, failure)) {
                if (error) *error = std::move(failure);
                return false;
            }
        }
        if (state->memoryAttempted) {
            if (!session.retry_write_cleanup(error)) return false;
        } else if (t.write_cleanup_status().pending()) {
            if (error) *error = "existing memory cleanup belongs to another operation; retry it separately";
            return false;
        }
        s.restore.clear();
    } else if (!s.restore.empty()) {
        if (error) *error = "uncertified byte undo cannot be replayed; original/installed instruction ownership is missing";
        return false;
    } else if (!s.allocs.empty() && t.write_cleanup_status().pending()) {
        if (error) *error = "existing memory cleanup must finish before releasing staged caves";
        return false;
    }
    while (!s.allocs.empty()) {
        if (!t.release_exec(s.allocs.back().addr)) {
            if (error) *error = "could not release/retire cave at " + hexs(s.allocs.back().addr);
            return false;
        }
        s.allocs.pop_back();
    }
    s.patchState.reset();
    return true;
}

std::string asm_cave_template(uintptr_t addr, int len, const std::string& origLines,
                              const std::string& site) {
    std::string siteStr = site.empty() ? ("0x" + hexs(addr)) : site;

    // Do NOT pad the site with nop lines. Admission certifies the jump as an
    // exactly-5-byte replacement and leaves any untouched tail as original bytes
    // (the jump never returns there, and thread-stopped writes refuse a RIP
    // inside the replaced prefix). Emitting `jmp` + `nop` made the replacement
    // six bytes and was refused with "rel32 jmp must be exactly five bytes" —
    // the template and the gate were out of sync.
    std::string warn;
    if (len < 5)
        warn = "// WARNING: only " + std::to_string(len) + " bytes here, but a jmp needs 5.\n"
               "// Include the following instruction(s) in the patch region first.\n";

    std::string s;
    s += "[ENABLE]\n";
    s += warn;
    if (len < 5 || origLines.empty()) s += "patch_region_requires_review\n";
    s += "// code cave for the instruction at " + hexs(addr) + " (" + std::to_string(len) + " bytes)\n";
    s += "alloc(newmem, 256, " + siteStr + ")\n";
    s += "label(returnhere)\n";
    s += "\n";
    s += "newmem:\n";
    s += "  // your code goes here, e.g.:  mov [rcx+14], 999\n";
    s += origLines.empty() ? "  // (could not read the original instructions)\n" : origLines;
    s += "  jmp returnhere\n";
    s += "\n";
    s += siteStr + ":\n";
    s += "  jmp newmem\n";
    s += "\n";
    s += "returnhere:\n";
    s += "[DISABLE]\n";
    s += "// Disable restores the original bytes and frees the cave automatically.\n";
    return s;
}
// ── verified auto-detour ─────────────────────────────────────────────────────
static bool code_write(Target& t, uintptr_t addr, const uint8_t* data, size_t n,
                       const std::vector<uint32_t>& boundaries, std::string& error) {
    // Real targets stop threads (Target::write_code). Instrumented models have no
    // thread control, so fall back to the plain journaled write; the thread-stop
    // behaviour itself is proven by the native code-write probe.
    if (t.can_write_code()) return t.write_code(addr, data, n, boundaries, &error);
    error.clear();
    return t.write(addr, data, n);
}

namespace {

} // namespace

std::vector<uint8_t> encode_jump(uintptr_t at, uintptr_t to) {
    // Prefer the 5-byte rel32 form; use the 14-byte absolute form only when the
    // target is out of range. A far cave (fragmented address space, RE Engine) is
    // the case that made rel32 fail.
    const int64_t rel = (int64_t)to - (int64_t)(at + 5);
    if (rel >= INT32_MIN && rel <= INT32_MAX) {
        std::vector<uint8_t> out(5);
        out[0] = 0xE9;
        const int32_t r = (int32_t)rel;
        std::memcpy(out.data() + 1, &r, 4);
        return out;
    }
    std::vector<uint8_t> out(14, 0);
    out[0] = 0xFF;   // jmp qword ptr [rip+disp32]
    out[1] = 0x25;
    // disp32 stays zero: the pointer sits immediately after the instruction, so
    // RIP+0 at `at+6` addresses those 8 bytes.
    const uint64_t absolute = (uint64_t)to;
    std::memcpy(out.data() + 6, &absolute, 8);
    return out;
}

DetourResult install_detour(Target& t, uintptr_t site, size_t maxBytes) {
    DetourResult result;
    result.site = site;
    if (!site) { result.error = "no site address"; return result; }
    if (maxBytes < 14) maxBytes = 14;   // a far entry jump needs 14 bytes
    if (maxBytes > 64) maxBytes = 64;

    std::vector<uint8_t> code(maxBytes);
    if (!t.read(site, code.data(), code.size())) {
        result.error = "could not read the code at the site";
        return result;
    }

    // Allocate first: the entry jump's length (5 or 14) depends on where the cave
    // landed, and how many whole instructions must be stolen depends on that length.
    const size_t caveReserve = maxBytes + 14;
    uintptr_t cave = t.alloc_exec(site, caveReserve);
    if (!cave) {
        // A near allocation may be impossible in a fragmented/heavily-ASLR'd image;
        // allocate anywhere and let encode_jump choose rel32 or the 14-byte FF25
        // absolute stub. This is the requested fallback, not a silent relocation.
        cave = t.alloc_exec(0, caveReserve);
    }
    if (!cave) {
        result.error = "could not allocate a code cave (VirtualAllocEx failed: the target may block "
                       "RWX allocation, or a Find Writes debugger watch is still active)";
        return result;
    }

    const std::vector<uint8_t> entryProbe = encode_jump(site, cave);
    const size_t needStolen = entryProbe.size();

    ZydisDecoder decoder;
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    size_t off = 0;
    std::vector<uint32_t> boundaries;
    while (off < code.size()) {
        ZydisDecodedInstruction ins;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, code.data() + off, code.size() - off, &ins, ops))) {
            result.error = "an instruction at the site could not be decoded";
            t.release_exec(cave);
            return result;
        }
        for (int k = 0; k < ins.operand_count_visible; ++k) {
            if (ops[k].type == ZYDIS_OPERAND_TYPE_IMMEDIATE && ops[k].imm.is_relative) {
                result.error = "the site contains a branch or call; moving it would change its target";
                t.release_exec(cave);
                return result;
            }
            if (ops[k].type == ZYDIS_OPERAND_TYPE_MEMORY && ops[k].mem.base == ZYDIS_REGISTER_RIP) {
                result.error = "the site reads data by RIP-relative address; moving it would change its data";
                t.release_exec(cave);
                return result;
            }
        }
        boundaries.push_back((uint32_t)off);
        off += ins.length;
        if (off >= needStolen) break;
    }
    if (off < needStolen) {
        result.error = "fewer than " + std::to_string(needStolen) + " bytes of whole instructions at the site";
        t.release_exec(cave);
        return result;
    }

    result.total = off;
    result.boundaries = boundaries;
    result.original.assign(code.begin(), code.begin() + off);

    std::vector<uint8_t> entryBytes = entryProbe;
    entryBytes.resize(off, 0x90);   // pad the rest of the stolen region with nops

    const std::vector<uint8_t> back = encode_jump(cave + off, site + off);
    std::vector<uint8_t> caveBytes(result.original);
    caveBytes.insert(caveBytes.end(), back.begin(), back.end());
    caveBytes.resize(caveReserve, 0x90);

    if (!t.write(cave, caveBytes.data(), caveBytes.size())) {
        result.error = "could not write the cave";
        t.release_exec(cave);
        return result;
    }
    std::string error;
    if (!code_write(t, site, entryBytes.data(), entryBytes.size(), {0}, error)) {
        result.error = "entry patch refused: " + error;
        t.release_exec(cave);
        return result;
    }
    result.ok = true;
    result.cave = cave;
    return result;
}

bool revert_detour(Target& t, const DetourResult& detour, std::string* error) {
    if (!detour.ok || !detour.total) { if (error) *error = "not an installed detour"; return false; }
    std::string why;
    if (!code_write(t, detour.site, detour.original.data(), detour.original.size(),
                    detour.boundaries, why)) {
        if (error) *error = why.empty() ? "the entry could not be restored" : why;
        return false;
    }
    if (detour.cave) t.release_exec(detour.cave);
    if (error) error->clear();
    return true;
}

// ── replace instruction(s) with user code ────────────────────────────────────

namespace {

// Decode whole instructions at `site` until at least `minLen` bytes are covered.
// Unlike the detour, these are NOT relocated (they are skipped), so
// position-independence does not matter here.
bool plan_replaced_region(const uint8_t* code, size_t have, size_t minLen, size_t& total,
                          std::vector<uint32_t>& boundaries, std::string& detail) {
    ZydisDecoder decoder;
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    size_t off = 0;
    boundaries.clear();
    while (off < have && off < 64) {
        ZydisDecodedInstruction ins;
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeInstruction(&decoder, nullptr, code + off, have - off, &ins))) {
            detail = "an instruction at the site could not be decoded";
            return false;
        }
        boundaries.push_back((uint32_t)off);
        off += ins.length;
        if (off >= minLen) break;
    }
    if (off < minLen) {
        detail = "fewer than " + std::to_string(minLen) + " bytes of whole instructions at the site";
        return false;
    }
    total = off;
    return true;
}

} // namespace

ReplaceResult replace_instructions(Target& t, uintptr_t site, const std::string& asmText,
                                   bool advanced, size_t maxBytes) {
    ReplaceResult result;
    result.site = site;
    if (!site || asmText.empty()) { result.error = "no site or no code"; return result; }
    if (maxBytes < 14) maxBytes = 14;   // a far entry jump needs 14 bytes
    if (maxBytes > 64) maxBytes = 64;

    std::vector<uint8_t> window(maxBytes);
    if (!t.read(site, window.data(), window.size())) {
        result.error = "could not read the code at the site";
        return result;
    }

    // Assemble the user's code. asm_block takes newline-separated instructions.
    std::vector<uint8_t> userCode;
    AsmResult asmResult;
    if (!asm_block(asmText, 0, userCode, asmResult) || userCode.empty()) {
        result.error = asmResult.error.empty() ? "the replacement code did not assemble" : asmResult.error;
        return result;
    }

    // Build the cave body first: optional flag save/restore around the user code,
    // plus room for the jump back (5 or 14 bytes; decided once the cave address is
    // known).
    std::vector<uint8_t> body;

    // Allocate the cave before deciding the entry length (which depends on range).
    const size_t caveReserve = userCode.size() + 2 /*pushfq/popfq*/ + 14 + 16;
    const uintptr_t cave = t.alloc_exec(site, caveReserve);
    if (!cave) { result.error = "could not allocate a code cave"; return result; }

    const std::vector<uint8_t> entryProbe = encode_jump(site, cave);
    const size_t needStolen = entryProbe.size();

    std::string why;
    if (!plan_replaced_region(window.data(), window.size(), needStolen, result.total,
                              result.boundaries, why)) {
        result.error = why;
        t.release_exec(cave);
        return result;
    }
    result.original.assign(window.begin(), window.begin() + result.total);

    // Safety analysis over the actually-replaced bytes and the user's code.
    const CodeEffects original = analyze_code(window.data(), result.total);
    const CodeEffects user = analyze_code(userCode.data(), userCode.size());
    if (!advanced) {
        if (!original.decoded) { result.error = "the replaced instructions could not be analysed"; t.release_exec(cave); return result; }
        if (original.writesFlags) {
            result.error = "the replaced instruction changes CPU flags, so a replacement cannot reproduce "
                           "them; enable Advanced (unsafe) if you accept that";
            t.release_exec(cave);
            return result;
        }
        if (!user.decoded) { result.error = "the replacement code could not be analysed"; t.release_exec(cave); return result; }
        if (!user.stackBalanced) {
            result.error = "the replacement code unbalances the stack (" + user.detail +
                           "); enable Advanced (unsafe) if you accept that";
            t.release_exec(cave);
            return result;
        }
    }

    result.wrappedFlags = !advanced && user.writesFlags;
    if (result.wrappedFlags) body.push_back(0x9C);           // pushfq
    body.insert(body.end(), userCode.begin(), userCode.end());
    if (result.wrappedFlags) body.push_back(0x9D);           // popfq

    const std::vector<uint8_t> back = encode_jump(cave + body.size(), site + result.total);
    std::vector<uint8_t> caveBytes(body);
    caveBytes.insert(caveBytes.end(), back.begin(), back.end());
    caveBytes.resize(caveReserve, 0x90);

    std::vector<uint8_t> entryBytes = entryProbe;
    entryBytes.resize(result.total, 0x90);   // pad the stolen region with nops

    if (!t.write(cave, caveBytes.data(), caveBytes.size())) {
        result.error = "could not write the cave";
        t.release_exec(cave);
        return result;
    }
    std::string werr;
    if (!code_write(t, site, entryBytes.data(), entryBytes.size(), {0}, werr)) {
        result.error = "entry patch refused: " + werr;
        t.release_exec(cave);
        return result;
    }
    result.ok = true;
    result.cave = cave;
    return result;
}

bool revert_replacement(Target& t, const ReplaceResult& result, std::string* error) {
    if (!result.ok || result.total == 0) { if (error) *error = "not an installed replacement"; return false; }
    std::string why;
    if (!code_write(t, result.site, result.original.data(), result.original.size(),
                    result.boundaries, why)) {
        if (error) *error = why.empty() ? "the entry could not be restored" : why;
        return false;
    }
    if (result.cave) t.release_exec(result.cave);
    if (error) error->clear();
    return true;
}

} // namespace hx
