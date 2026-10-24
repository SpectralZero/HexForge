// trainer.cpp — .hexforge (de)serialisation and single-file trainer overlay.
#include "trainer.hpp"

#include <windows.h>
#include <cstring>
#include <cerrno>
#include <cmath>
#include <cctype>
#include <limits>
#include <type_traits>

namespace hx {

const char kTrainerMagic[8]  = "HXFTRN1";   // 7 chars + NUL = 8 bytes
const char kTrainerMagic2[8] = "HXFTRN2";   // v2: text + embedded cover image

static std::string sanitize(const std::string& in) {
    std::string o;
    o.reserve(in.size());
    for (char c : in) {
        if (c == '|' || c == '\n' || c == '\r') o += ' ';
        else o += c;
    }
    return o;
}

// An auto-assembler script is multi-line and may contain '|', so it cannot go
// through sanitize() (which would flatten it). It gets reversible escaping
// instead: "\\" for a backslash, "\n" for a newline, "\p" for a pipe.
static std::string esc_script(const std::string& in) {
    std::string o;
    o.reserve(in.size() + 32);
    for (char c : in) {
        if (c == '\\') o += "\\\\";
        else if (c == '\n') o += "\\n";
        else if (c == '|') o += "\\p";
        else if (c == '\r') continue;
        else o += c;
    }
    return o;
}

static std::string unesc_script(const std::string& in) {
    std::string o;
    o.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '\\' && i + 1 < in.size()) {
            char n = in[++i];
            if (n == 'n') o += '\n';
            else if (n == 'p') o += '|';
            else if (n == '\\') o += '\\';
            else { o += '\\'; o += n; }
        } else {
            o += in[i];
        }
    }
    return o;
}

static std::string module_utf8(const std::wstring& name) {
    if (name.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, name.data(), (int)name.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)n, 0);
    if (n) WideCharToMultiByte(CP_UTF8, 0, name.data(), (int)name.size(), s.data(), n, nullptr, nullptr);
    return s;
}

static std::string pointer_offsets(const PtrChain& chain) {
    std::string s;
    for (int64_t off : chain.offsets) {
        uint64_t magnitude = off < 0 ? 0ull - (uint64_t)off : (uint64_t)off;
        char b[32];
        snprintf(b, sizeof(b), "%s%s%llX", s.empty() ? "" : ",", off < 0 ? "-" : "",
                 (unsigned long long)magnitude);
        s += b;
    }
    return s;
}

static bool parse_hex(const std::string& text, uint64_t& value) {
    size_t start = text.rfind("0x", 0) == 0 || text.rfind("0X", 0) == 0 ? 2 : 0;
    if (start == text.size()) return false;
    value = 0;
    for (size_t i = start; i < text.size(); ++i) {
        unsigned char ch = (unsigned char)text[i];
        int d = ch >= '0' && ch <= '9' ? ch - '0'
              : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10
              : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
        if (d < 0 || value > (UINT64_MAX - (uint64_t)d) / 16) return false;
        value = value * 16 + (uint64_t)d;
    }
    return true;
}

static bool parse_pointer(const std::string& module, const std::string& root,
                          const std::string& offsets, PtrChain& out) {
    std::string name = unesc_script(module);
    if (name.empty() || name.find_first_of("\r\n\0", 0, 3) != std::string::npos) return false;
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), (int)name.size(), nullptr, 0);
    if (!n) return false;
    out.module.resize((size_t)n);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), (int)name.size(), out.module.data(), n);
    uint64_t r = 0;
    if (!parse_hex(root, r) || r > SIZE_MAX) return false;
    out.module_offset = (size_t)r;
    size_t start = 0;
    do {
        size_t comma = offsets.find(',', start);
        std::string token = offsets.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        bool negative = !token.empty() && token[0] == '-';
        if (negative || (!token.empty() && token[0] == '+')) token.erase(0, 1);
        uint64_t magnitude = 0;
        uint64_t limit = negative ? (uint64_t)INT64_MAX + 1 : (uint64_t)INT64_MAX;
        if (!parse_hex(token, magnitude) || magnitude > limit || out.offsets.size() >= 16) return false;
        int64_t off = negative ? (magnitude == limit ? INT64_MIN : -(int64_t)magnitude) : (int64_t)magnitude;
        out.offsets.push_back(off);
        if (comma == std::string::npos) break;
        start = comma + 1;
    } while (true);
    return !out.offsets.empty();
}

std::string format_pointer_chain(const PtrChain& chain) {
    char root[32];
    snprintf(root, sizeof(root), "+0x%llX", (unsigned long long)chain.module_offset);
    std::string s = module_utf8(chain.module) + root;
    for (int64_t off : chain.offsets) {
        char b[40];
        uint64_t magnitude = off < 0 ? 0ull - (uint64_t)off : (uint64_t)off;
        snprintf(b, sizeof(b), " -> %s0x%llX", off < 0 ? "-" : "+", (unsigned long long)magnitude);
        s += b;
    }
    return s;
}

uintptr_t resolve_value_address(const Target& t, Cheat& c) {
    c.rtAddr = 0;
    c.rtError.clear();
    if (!is_value_cheat(c) || c.type < 0 || c.type > 5) {
        c.rtError = "invalid value-cheat type";
        return 0;
    }
    if (!t.attached()) { c.rtError = "waiting for a target process"; return 0; }
    uintptr_t a = c.kind == 3 ? t.resolve_chain(c.pointer) : c.addr;
    uint8_t bytes[8];
    if (!a || !t.read(a, bytes, type_size(scan_type_of(c.type)))) {
        c.rtError = c.kind == 3 ? "pointer path is unresolved; writes paused" : "value address is unreadable";
        return 0;
    }
    c.rtAddr = a;
    return a;
}

bool apply_value_cheat(const Target& t, Cheat& c, bool freezing) {
    uintptr_t a = resolve_value_address(t, c);
    if (!a) return false;
    // Keep integers in integer form: routing int64 through double loses bits.
    auto apply = [&](auto sample) {
        using T = decltype(sample);
        T current{};
        if (!t.read(a, &current, sizeof(current))) { c.rtError = "value read failed"; return false; }
        char* end = nullptr;
        errno = 0;
        T desired{};
        bool valid = true;
        if constexpr (std::is_integral_v<T>) {
            const char* p = c.value;
            while (isspace((unsigned char)*p)) ++p;
            if (*p == '+' || *p == '-') ++p;
            int base = p[0] == '0' && (p[1] == 'x' || p[1] == 'X') ? 16 : 10;
            long long v = strtoll(c.value, &end, base);
            valid = v >= std::numeric_limits<T>::min() && v <= std::numeric_limits<T>::max();
            if (valid) desired = (T)v;
        } else {
            double v = strtod(c.value, &end);
            valid = std::isfinite(v) && std::fabs(v) <= std::numeric_limits<T>::max();
            if (valid) desired = (T)v;
        }
        valid = valid && errno != ERANGE && end != c.value;
        if (end) while (isspace((unsigned char)*end)) ++end;
        if (!valid || !end || *end) { c.rtError = "invalid or out-of-range value"; return false; }
        if (freezing && ((c.freezeMode == 1 && current >= desired) ||
                         (c.freezeMode == 2 && current <= desired))) return true;
        if (!t.write(a, &desired, sizeof(desired))) { c.rtError = "value write failed"; return false; }
        return true;
    };
    switch (scan_type_of(c.type)) {
        case ScanType::I8: return apply(int8_t{});
        case ScanType::I16: return apply(int16_t{});
        case ScanType::I32: return apply(int32_t{});
        case ScanType::I64: return apply(int64_t{});
        case ScanType::F32: return apply(float{});
        case ScanType::F64: return apply(double{});
    }
    return false;
}

std::string serialize_trainer(const TrainerDoc& doc) {
    std::string o = "HEXFORGE1\n";
    o += "#TITLE=" + sanitize(doc.title) + "\n";
    o += "#TARGET=" + sanitize(doc.target) + "\n";
    if (!doc.github.empty())    o += "#GITHUB=" + sanitize(doc.github) + "\n";
    if (!doc.discord.empty())   o += "#DISCORD=" + sanitize(doc.discord) + "\n";
    if (!doc.author.empty())    o += "#AUTHOR=" + sanitize(doc.author) + "\n";
    if (!doc.version.empty())   o += "#VERSION=" + sanitize(doc.version) + "\n";
    if (!doc.imageName.empty()) o += "#IMAGE=" + sanitize(doc.imageName) + "\n";
    for (const auto& c : doc.cheats) {
        // Built with std::string, not a fixed buffer: field 12 can hold a
        // multi-kilobyte cave script.
        char head[640];
        snprintf(head, sizeof(head), "%s|%llX|%d|%s|%d|%d|%d|%s|%d|%d|%s",
                 sanitize(c.label).c_str(), (unsigned long long)(c.kind == 3 ? 0 : c.addr), c.type,
                 sanitize(c.value).c_str(), c.freeze ? 1 : 0, c.hotkey, c.mode,
                 sanitize(c.note).c_str(), c.freezeMode, c.kind, sanitize(c.aob).c_str());
        o += head;
        o += '|';
        o += esc_script(c.script);      // field 12, empty for value/NOP cheats
        if (c.kind == 3) {
            char root[32];
            snprintf(root, sizeof(root), "%llX", (unsigned long long)c.pointer.module_offset);
            o += '|' + esc_script(module_utf8(c.pointer.module)) + '|' + root + '|' + pointer_offsets(c.pointer);
        }
        o += '\n';
    }
    return o;
}

bool parse_trainer(const std::string& text, TrainerDoc& out) {
    out = TrainerDoc{};
    out.cheats.clear();
    size_t pos = 0;
    bool sawHeader = false;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        std::string line = text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        pos = (nl == std::string::npos) ? text.size() : nl + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (line.empty()) continue;

        if (line == "HEXFORGE1") { sawHeader = true; continue; }
        if (line[0] == '#') {
            size_t eq = line.find('=');
            if (eq != std::string::npos) {
                std::string key = line.substr(1, eq - 1);
                std::string val = line.substr(eq + 1);
                if (key == "TITLE") out.title = val;
                else if (key == "TARGET") out.target = val;
                else if (key == "GITHUB") out.github = val;
                else if (key == "DISCORD") out.discord = val;
                else if (key == "AUTHOR") out.author = val;
                else if (key == "VERSION") out.version = val;
                else if (key == "IMAGE") out.imageName = val;
            }
            continue;
        }

        // Trailing pointer fields: module|rootOffsetHex|signedHexOffsets.
        std::string f[15];
        int nf = 0;
        size_t start = 0;
        for (size_t i = 0; i <= line.size() && nf < 15; ++i) {
            if (i == line.size() || line[i] == '|') {
                f[nf++] = line.substr(start, i - start);
                start = i + 1;
                if (i == line.size()) break;
            }
        }
        if (nf >= 6) {
            Cheat c;
            snprintf(c.label, sizeof(c.label), "%s", f[0].c_str());
            c.addr = (uintptr_t)strtoull(f[1].c_str(), nullptr, 16);
            c.type = atoi(f[2].c_str());
            snprintf(c.value, sizeof(c.value), "%s", f[3].c_str());
            c.freeze = atoi(f[4].c_str()) != 0;
            c.hotkey = atoi(f[5].c_str());
            c.mode = (nf >= 7) ? atoi(f[6].c_str()) : 0;
            if (nf >= 8) snprintf(c.note, sizeof(c.note), "%s", f[7].c_str());
            c.freezeMode = (nf >= 9) ? atoi(f[8].c_str()) : 0;
            c.kind = (nf >= 10) ? atoi(f[9].c_str()) : 0;
            if (nf >= 11) snprintf(c.aob, sizeof(c.aob), "%s", f[10].c_str());
            if (nf >= 12) c.script = unesc_script(f[11]);
            if (c.kind == 3) {
                if (nf < 15 || c.type < 0 || c.type > 5 || c.mode < 0 || c.mode > 1 ||
                    c.freezeMode < 0 || c.freezeMode > 2 || !parse_pointer(f[12], f[13], f[14], c.pointer)) {
                    out = TrainerDoc{};
                    return false;
                }
                c.addr = 0; // never trust a previous session's resolved address
            }
            // A code cheat (NOP patch or script) always starts disarmed,
            // regardless of the saved freeze bit.
            if (is_code_cheat(c)) c.freeze = false;
            out.cheats.push_back(c);
        }
    }
    return sawHeader || !out.cheats.empty();
}

bool read_embedded_trainer(TrainerDoc& out, const std::wstring& exe_path) {
    std::wstring path = exe_path;
    if (path.empty()) {
        wchar_t self[MAX_PATH];
        if (!GetModuleFileNameW(nullptr, self, MAX_PATH)) return false;
        path = self;
    }
    FILE* f = nullptr;
    _wfopen_s(&f, path.c_str(), L"rb");
    if (!f) return false;

    _fseeki64(f, 0, SEEK_END);
    long long sz = _ftelli64(f);
    if (sz < 16) { fclose(f); return false; }

    char magic[8] = {};
    _fseeki64(f, sz - 8, SEEK_SET);
    if (fread(magic, 1, 8, f) != 8) { fclose(f); return false; }

    auto read_at = [&](long long off, void* dst, size_t n) -> bool {
        _fseeki64(f, off, SEEK_SET);
        return fread(dst, 1, n, f) == n;
    };

    bool ok = false;
    if (memcmp(magic, kTrainerMagic2, 8) == 0 && sz >= 24) {
        uint64_t textLen = 0, imgLen = 0;
        if (read_at(sz - 24, &textLen, 8) && read_at(sz - 16, &imgLen, 8) &&
            textLen > 0 && (long long)(textLen + imgLen) <= sz - 24) {
            std::string text(textLen, 0);
            long long textOff = sz - 24 - (long long)imgLen - (long long)textLen;
            if (read_at(textOff, text.data(), (size_t)textLen) && parse_trainer(text, out)) {
                if (imgLen > 0) {
                    out.image.resize((size_t)imgLen);
                    read_at(sz - 24 - (long long)imgLen, out.image.data(), (size_t)imgLen);
                }
                ok = true;
            }
        }
    } else if (memcmp(magic, kTrainerMagic, 8) == 0) {
        uint64_t len = 0;
        if (read_at(sz - 16, &len, 8) && len > 0 && (long long)len <= sz - 16) {
            std::string text(len, 0);
            if (read_at(sz - 16 - (long long)len, text.data(), (size_t)len))
                ok = parse_trainer(text, out);
        }
    }
    fclose(f);
    return ok;
}

bool append_trainer_overlay(const std::wstring& exe_path, const TrainerDoc& doc) {
    std::string payload = serialize_trainer(doc);
    FILE* f = nullptr;
    _wfopen_s(&f, exe_path.c_str(), L"ab");
    if (!f) return false;
    bool ok = fwrite(payload.data(), 1, payload.size(), f) == payload.size();
    if (!doc.image.empty()) {
        // v2: text + image
        ok = ok && fwrite(doc.image.data(), 1, doc.image.size(), f) == doc.image.size();
        uint64_t textLen = payload.size(), imgLen = doc.image.size();
        ok = ok && fwrite(&textLen, 1, 8, f) == 8;
        ok = ok && fwrite(&imgLen, 1, 8, f) == 8;
        ok = ok && fwrite(kTrainerMagic2, 1, 8, f) == 8;
    } else {
        // v1: text only
        uint64_t len = payload.size();
        ok = ok && fwrite(&len, 1, 8, f) == 8;
        ok = ok && fwrite(kTrainerMagic, 1, 8, f) == 8;
    }
    fclose(f);
    return ok;
}

} // namespace hx
