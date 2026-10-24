// autoasm.cpp — Cheat-Engine-style auto assembler (see autoasm.hpp).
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
#include "umf/umf_asm.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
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

// Remove ';' / '//' trailing comments and CE's {...} inline comments.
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

// Parse an integer. default_hex picks the base when there is no 0x / h marker.
bool num_parse(const std::string& in, bool default_hex, uint64_t& out) {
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
        v = v * (uint64_t)base + (uint64_t)d;
    }
    out = neg ? (uint64_t)(0ull - v) : v;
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
    std::unordered_map<std::string, uint64_t> sym;   // lowercase name -> value
};

bool resolve_token(Env& env, const std::string& tok0, uint64_t& out, std::string& err) {
    std::string tok = trim_copy(tok0);
    if (tok.empty()) { err = "empty term in address"; return false; }
    if (tok.front() == '"') {                       // "module.exe"
        size_t e = tok.find('"', 1);
        std::string mod = (e == std::string::npos) ? tok.substr(1) : tok.substr(1, e - 1);
        uint64_t b = env.t ? (uint64_t)env.t->module_base(widen_u8(mod)) : 0;
        if (!b) { err = "module not loaded: " + mod; return false; }
        out = b;
        return true;
    }
    auto it = env.sym.find(lower_copy(tok));
    if (it != env.sym.end()) { out = it->second; return true; }
    if (tok.find('.') != std::string::npos) {       // bare module name
        uint64_t b = env.t ? (uint64_t)env.t->module_base(widen_u8(tok)) : 0;
        if (b) { out = b; return true; }
        err = "module not loaded: " + tok;
        return false;
    }
    if (num_parse(tok, true, out)) return true;     // addresses are hex by default
    err = "unknown symbol: " + tok;
    return false;
}

// Evaluate one term of an address expression: a left-to-right chain of * and /
// over resolvable tokens, so define(HALF, MAX/2) and BASE*4 work. There is no
// operator precedence beyond that - keep expressions simple and explicit.
bool eval_term(Env& env, const std::string& term, uint64_t& out, std::string& err) {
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

    uint64_t acc = 0;
    for (size_t i = 0; i < parts.size(); ++i) {
        uint64_t v;
        if (!resolve_token(env, parts[i].second, v, err)) return false;
        if (i == 0) acc = v;
        else if (parts[i].first == '*') acc *= v;
        else {
            if (!v) { err = "division by zero in an address expression"; return false; }
            acc /= v;
        }
    }
    out = acc;
    return true;
}

// Resolve "module"+offset-style expressions (top-level + / -, with * and /
// inside each term).
bool resolve_expr(Env& env, const std::string& expr, uint64_t& out, std::string& err) {
    uint64_t acc = 0;
    int sign = 1;
    bool any = false, inq = false;
    std::string cur;
    auto flush = [&]() -> bool {
        std::string tk = trim_copy(cur);
        cur.clear();
        if (tk.empty()) return true;
        uint64_t v;
        if (!eval_term(env, tk, v, err)) return false;
        acc += (sign > 0) ? v : (uint64_t)(0ull - v);
        any = true;
        return true;
    };
    for (char c : expr) {
        if (c == '"') { inq = !inq; cur += c; continue; }
        if (!inq && (c == '+' || c == '-')) {
            if (!flush()) return false;
            sign = (c == '+') ? 1 : -1;
            continue;
        }
        cur += c;
    }
    if (!flush()) return false;
    if (!any) { err = "empty address expression"; return false; }
    out = acc;
    return true;
}

// Replace whole-word symbol references (and "module" literals) with 0x<hex>.
// Declared-but-not-yet-known labels become `placeholder` so the line can still
// be sized during the layout passes.
std::string substitute_syms(Env& env, const std::string& line,
                            const std::unordered_set<std::string>& labels,
                            uint64_t placeholder) {
    std::string out;
    size_t i = 0;
    while (i < line.size() && !isspace((unsigned char)line[i])) out += line[i++];   // mnemonic
    while (i < line.size()) {
        char c = line[i];
        if (c == '"') {
            size_t e = line.find('"', i + 1);
            std::string mod = (e == std::string::npos) ? line.substr(i + 1) : line.substr(i + 1, e - i - 1);
            uint64_t b = env.t ? (uint64_t)env.t->module_base(widen_u8(mod)) : 0;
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
            if (it != env.sym.end()) out += "0x" + hexs(it->second);
            else if (labels.count(key)) out += "0x" + hexs(placeholder);
            else out += tok;
            i = j;
            continue;
        }
        out += c;
        i++;
    }
    return out;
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
std::string fold_arith(const std::string& line) {
    size_t sp = 0;
    while (sp < line.size() && !isspace((unsigned char)line[sp])) sp++;
    std::string mn = line.substr(0, sp);
    std::string rest = trim_copy(line.substr(sp));
    if (rest.empty()) return line;
    std::vector<std::string> ops = split_operands(rest);
    for (auto& o : ops) {
        std::string t = trim_copy(o);
        if (t.find('[') != std::string::npos) continue;
        if (t.find('+') == std::string::npos && t.find('-') == std::string::npos) continue;
        uint64_t acc = 0;
        int sign = 1;
        bool ok = true, any = false;
        std::string tok;
        auto flush = [&]() {
            std::string s = trim_copy(tok);
            tok.clear();
            if (s.empty()) return;
            uint64_t v;
            if (!num_parse(s, false, v)) { ok = false; return; }
            acc += (sign > 0) ? v : (uint64_t)(0ull - v);
            any = true;
        };
        for (char c : t) {
            if (c == '+' || c == '-') { flush(); if (!ok) break; sign = (c == '+') ? 1 : -1; }
            else tok += c;
        }
        if (ok) flush();
        if (ok && any) o = "0x" + hexs(acc);
    }
    std::string res = mn;
    for (size_t k = 0; k < ops.size(); ++k) {
        res += (k ? ", " : " ");
        res += trim_copy(ops[k]);
    }
    return res;
}

bool is_call_directive(const std::string& line, const char* fn, std::string& inner) {
    std::string t = trim_copy(line);
    std::string pre = std::string(fn) + "(";
    if (lower_copy(t).compare(0, pre.size(), pre) != 0) return false;
    size_t close = t.rfind(')');
    if (close == std::string::npos || close < pre.size()) return false;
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

// CE directives we accept and intentionally do nothing with (Disable is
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

// Branch mnemonics whose operand is encoded relative to the instruction.
bool is_rel_branch(const std::string& mn) {
    static const char* kB[] = {
        "jmp","call","jo","jno","jb","jnae","jc","jae","jnb","jnc","je","jz","jne","jnz",
        "jbe","jna","ja","jnbe","js","jns","jp","jpe","jnp","jpo","jl","jnge","jge","jnl",
        "jle","jng","jg","jnle",
    };
    std::string l = lower_copy(mn);
    for (const char* b : kB) if (l == b) return true;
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

} // namespace

bool asm_block(const std::string& src, uintptr_t at, std::vector<uint8_t>& out, AsmResult& res) {
    res = AsmResult{};
    out.clear();
    std::string cur;
    std::vector<std::string> raw;
    for (char c : src) { if (c == '\n') { raw.push_back(cur); cur.clear(); } else cur += c; }
    raw.push_back(cur);
    uint64_t rip = at;
    for (size_t i = 0; i < raw.size(); ++i) {
        std::string s = trim_copy(strip_comment(raw[i]));
        if (s.empty()) continue;
        uint8_t buf[32];
        char err[192];
        size_t n = umf_asm_encode(s.c_str(), rip, buf, sizeof(buf), err, sizeof(err));
        if (!n) {
            res.error = err[0] ? err : "could not assemble";
            res.line = (int)i + 1;
            return false;
        }
        out.insert(out.end(), buf, buf + n);
        rip += n;
    }
    if (out.empty()) { res.error = "nothing to assemble"; return false; }
    res.ok = true;
    return true;
}

bool asm_enable(Target& t, const std::string& src, const std::string& name,
                ActiveScript& out, AsmResult& res, bool dry,
                const std::vector<ActiveScript>* active) {
    res = AsmResult{};
    if (!t.attached()) { res.error = "attach to a target process first"; return false; }

    // ── collect the [ENABLE] lines (default to the whole text) ──
    struct SrcLine { int no; std::string text; };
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
                for (const char* e : kPushAll) lines.push_back({(int)i + 1, e});
                continue;
            }
            if (ls == "popad" || ls == "popaq") {
                for (const char* e : kPopAll) lines.push_back({(int)i + 1, e});
                continue;
            }
            lines.push_back({(int)i + 1, s});
        }
    }
    if (lines.empty()) { res.error = "nothing to assemble (the [ENABLE] section is empty)"; return false; }

    Env env{&t, {}};
    ActiveScript act;
    act.pid = t.pid();
    act.name = name;
    act.source = src;
    std::vector<std::pair<uintptr_t, size_t>> caves;

    auto fail_cleanup = [&]() {
        for (uintptr_t a : act.allocs) t.free_exec(a);
        act.allocs.clear();
    };

    // ── 1. directives ──
    std::unordered_set<std::string> labels;
    for (auto& L : lines) {
        std::string inner;
        for (const char* directive : { "assert", "globalalloc", "fullaccess", "aobscanmodule", "loadlibrary", "createthread" }) {
            if (is_call_directive(L.text, directive, inner)) {
                res.error = std::string("unsupported directive: ") + directive;
                res.line = L.no;
                fail_cleanup();
                return false;
            }
        }
        if (is_call_directive(L.text, "alloc", inner)) {
            auto a = split_args(inner);
            if (a.size() < 2 || a[0].empty()) {
                res.error = "usage: alloc(name, size[, nearAddress])";
                res.line = L.no; fail_cleanup(); return false;
            }
            uint64_t size = 0;
            if (!num_parse(a[1], false, size) || size == 0 || size > (16u << 20)) {
                res.error = "alloc size must be between 1 and 16777216";
                res.line = L.no; fail_cleanup(); return false;
            }
            uint64_t nearAddr = 0;
            if (a.size() >= 3 && !a[2].empty()) {
                std::string e;
                if (!resolve_expr(env, a[2], nearAddr, e)) {
                    res.error = e; res.line = L.no; fail_cleanup(); return false;
                }
            }
            uintptr_t p = t.alloc_exec((uintptr_t)nearAddr, (size_t)size);
            if (!p) {
                res.error = "could not allocate a code cave in the target (VirtualAllocEx failed)";
                res.line = L.no; fail_cleanup(); return false;
            }
            std::vector<uint8_t> pad((size_t)size, 0x90);        // NOP-fill, never random
            t.write(p, pad.data(), pad.size());
            env.sym[lower_copy(a[0])] = (uint64_t)p;
            act.allocs.push_back(p);
            caves.push_back({p, (size_t)size});
            act.notes.push_back("alloc " + a[0] + " = " + hexs(p) + " (" + std::to_string(size) + " bytes)");
            continue;
        }
        if (is_call_directive(L.text, "label", inner)) {
            for (auto& nm : split_args(inner))
                if (!nm.empty()) labels.insert(lower_copy(nm));
            continue;
        }
        if (is_call_directive(L.text, "define", inner)) {
            auto a = split_args(inner);
            if (a.size() < 2) {
                res.error = "usage: define(name, value)";
                res.line = L.no; fail_cleanup(); return false;
            }
            uint64_t v;
            std::string e;
            if (!resolve_expr(env, a[1], v, e)) {
                res.error = e; res.line = L.no; fail_cleanup(); return false;
            }
            env.sym[lower_copy(a[0])] = v;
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
        if (ident_only && !num_parse(head, true, dummy)) labels.insert(lower_copy(head));
    }

    // ── 2. layout (repeat until the symbol table stabilizes) ──
    struct Item { int no; uint64_t addr; std::vector<uint8_t> bytes; };
    std::vector<Item> items;
    bool converged = false;
    for (int iter = 0; iter < 8 && !converged; ++iter) {
        auto before = env.sym;
        items.clear();
        uint64_t cur = 0;
        bool haveCur = false;
        for (auto& L : lines) {
            std::string inner;
            if (is_call_directive(L.text, "alloc", inner) ||
                is_call_directive(L.text, "label", inner) ||
                is_call_directive(L.text, "define", inner) ||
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
                if (ident_only && !isnum) {
                    std::string key = lower_copy(head);
                    auto it = env.sym.find(key);
                    bool is_cave = false;
                    if (it != env.sym.end())
                        for (auto& cr : caves)
                            if (it->second == (uint64_t)cr.first) { is_cave = true; break; }
                    if (is_cave) {
                        cur = it->second;           // entering a code cave
                        haveCur = true;
                    } else {
                        if (!haveCur) {
                            res.error = "label '" + head + "' has no address yet — put an origin line "
                                        "(like \"game.exe\"+1A2B3C: or newmem:) before it";
                            res.line = L.no; fail_cleanup(); return false;
                        }
                        env.sym[key] = cur;         // label marks the current address
                    }
                } else {
                    uint64_t a;
                    std::string e;
                    if (!resolve_expr(env, head, a, e)) {
                        res.error = e; res.line = L.no; fail_cleanup(); return false;
                    }
                    cur = a;
                    haveCur = true;
                }
                continue;
            }

            if (!haveCur) {
                res.error = "no address set — add an origin line like \"game.exe\"+1A2B3C: or newmem:";
                res.line = L.no; fail_cleanup(); return false;
            }

            std::string sub = fold_arith(substitute_syms(env, L.text, labels, cur));
            uint8_t buf[32];
            char err[192];
            size_t n = umf_asm_encode(sub.c_str(), cur, buf, sizeof(buf), err, sizeof(err));
            if (!n) {
                res.error = (err[0] ? std::string(err) : std::string("could not assemble")) +
                            "  ->  " + L.text;
                res.line = L.no; fail_cleanup(); return false;
            }
            // A relative branch must actually be able to reach its target.
            {
                size_t sp = 0;
                while (sp < sub.size() && !isspace((unsigned char)sub[sp])) sp++;
                std::string mn = sub.substr(0, sp);
                std::string op = trim_copy(sub.substr(sp));
                uint64_t tgt;
                if (is_rel_branch(mn) && !op.empty() && op.find('[') == std::string::npos &&
                    num_parse(op, false, tgt)) {
                    int64_t rel = (int64_t)tgt - (int64_t)(cur + n);
                    if (rel < INT32_MIN || rel > INT32_MAX) {
                        res.error = "branch target is more than 2GB away; allocate the cave near the "
                                    "patch site: alloc(newmem, 256, <site address>)";
                        res.line = L.no; fail_cleanup(); return false;
                    }
                }
            }
            items.push_back({L.no, cur, std::vector<uint8_t>(buf, buf + n)});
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
        res.error = "no instructions to write";
        fail_cleanup();
        return false;
    }

    // ── 3. merge into contiguous segments, classify, write ──
    struct Seg { uint64_t addr; std::vector<uint8_t> bytes; bool cave; };
    std::vector<Seg> segs;
    for (auto& it : items) {
        if (!segs.empty() && segs.back().addr + segs.back().bytes.size() == it.addr)
            segs.back().bytes.insert(segs.back().bytes.end(), it.bytes.begin(), it.bytes.end());
        else
            segs.push_back({it.addr, it.bytes, false});
    }
    for (auto& s : segs)
        for (auto& cr : caves)
            if (s.addr >= (uint64_t)cr.first && s.addr + s.bytes.size() <= (uint64_t)cr.first + cr.second) {
                s.cave = true;
                break;
            }

    // Refuse to patch bytes another active script already patched. Otherwise the
    // second script would capture the first one's detour as its "original", and
    // disabling them out of order would restore a jump into a freed cave.
    if (active) {
        for (const auto& s : segs) {
            if (s.cave) continue;
            uint64_t aLo = s.addr, aHi = s.addr + s.bytes.size();
            for (const auto& other : *active) {
                for (const auto& r : other.restore) {
                    uint64_t bLo = (uint64_t)r.first, bHi = bLo + r.second.size();
                    if (aLo < bHi && bLo < aHi) {
                        res.error = "address " + hexs(s.addr) + " is already patched by the active "
                                    "script '" + other.name + "' - disable that one first";
                        fail_cleanup();
                        return false;
                    }
                }
            }
        }
    }

    // Dry run: everything above validated the script for real (allocations,
    // labels, branch reach, encodings) without touching the target. Report what
    // it *would* do, release the caves, and stop here.
    if (dry) {
        for (auto& s : segs)
            act.notes.push_back(std::string(s.cave ? "would fill cave  " : "would patch ") +
                                hexs(s.addr) + "  " + std::to_string(s.bytes.size()) + " bytes");
        fail_cleanup();
        res.ok = true;
        res.notes = act.notes;
        return true;
    }

    auto rollback = [&] {
        std::string error;
        if (!asm_disable(t, act, &error)) {
            res.error += "; rollback incomplete: " + error;
            out = std::move(act);
        }
    };

    // Caves first: the game must never jump into a half-written cave.
    for (int phase = 0; phase < 2; ++phase) {
        for (auto& s : segs) {
            if (s.cave != (phase == 0)) continue;
            if (!s.cave) {
                std::vector<uint8_t> orig(s.bytes.size());
                if (!t.read((uintptr_t)s.addr, orig.data(), orig.size())) {
                    res.error = "could not read the original bytes at " + hexs(s.addr);
                    rollback();
                    return false;
                }
                act.restore.push_back({(uintptr_t)s.addr, orig});
            }
            if (!t.write((uintptr_t)s.addr, s.bytes.data(), s.bytes.size())) {
                res.error = "write failed at " + hexs(s.addr) + " (page protection or a detached target)";
                rollback();
                return false;
            }
            act.notes.push_back(std::string(s.cave ? "cave  " : "patch ") + hexs(s.addr) +
                                "  " + std::to_string(s.bytes.size()) + " bytes");
        }
    }

    res.ok = true;
    res.notes = act.notes;
    out = std::move(act);
    return true;
}

bool asm_disable(Target& t, ActiveScript& s, std::string* error) {
    if (error) error->clear();
    if ((!s.restore.empty() || !s.allocs.empty()) && (!t.attached() || (s.pid && s.pid != t.pid()))) {
        if (error) *error = "script belongs to a different or detached process";
        return false;
    }
    while (!s.restore.empty()) {
        const auto& r = s.restore.back();
        if (!t.write(r.first, r.second.data(), r.second.size())) {
            if (error) *error = "restore failed at " + hexs(r.first) + "; caves retained for retry";
            return false;
        }
        s.restore.pop_back();
    }
    while (!s.allocs.empty()) {
        if (!t.free_exec(s.allocs.back())) {
            if (error) *error = "could not free cave at " + hexs(s.allocs.back());
            return false;
        }
        s.allocs.pop_back();
    }
    return true;
}

std::string asm_cave_template(uintptr_t addr, int len, const std::string& origLines,
                              const std::string& site) {
    std::string siteStr = site.empty() ? ("0x" + hexs(addr)) : site;

    std::string nops;
    for (int i = 0; i < len - 5; ++i) nops += "  nop\n";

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
    s += nops;
    s += "\n";
    s += "returnhere:\n";
    s += "[DISABLE]\n";
    s += "// Disable restores the original bytes and frees the cave automatically.\n";
    return s;
}

} // namespace hx
