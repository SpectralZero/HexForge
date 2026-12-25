// trainer.cpp — .hexforge (de)serialisation and single-file trainer overlay.
#include "trainer.hpp"

#include <windows.h>
#include <cstring>
#include <cerrno>
#include <cmath>
#include <cctype>
#include <limits>
#include <type_traits>
#include <charconv>
#include <memory>
#include <new>
#include <atomic>
#include <algorithm>
#include <iterator>

namespace hx {

const char kTrainerMagic[8]  = "HXFTRN1";   // 7 chars + NUL = 8 bytes
const char kTrainerMagic2[8] = "HXFTRN2";   // v2: text + embedded cover image

static std::string_view trimmed(std::string_view s) {
    while (!s.empty() && isspace((unsigned char)s.front())) s.remove_prefix(1);
    while (!s.empty() && isspace((unsigned char)s.back())) s.remove_suffix(1);
    return s;
}

bool parse_uint64(std::string_view text, int base, uint64_t& out) {
    text = trimmed(text);
    if (!text.empty() && text.front() == '+') text.remove_prefix(1);
    if (base == 16 && text.size() >= 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
        text.remove_prefix(2);
    if (text.empty() || (base != 10 && base != 16)) return false;
    uint64_t value = 0;
    auto r = std::from_chars(text.data(), text.data() + text.size(), value, base);
    if (r.ec != std::errc{} || r.ptr != text.data() + text.size()) return false;
    out = value;
    return true;
}

bool parse_int64(std::string_view text, int base, int64_t& out) {
    text = trimmed(text);
    bool negative = !text.empty() && text.front() == '-';
    if (negative || (!text.empty() && text.front() == '+')) text.remove_prefix(1);
    if (text.empty() || text.front() == '+' || text.front() == '-' || isspace((unsigned char)text.front()))
        return false;
    uint64_t value = 0;
    uint64_t limit = (uint64_t)INT64_MAX + (negative ? 1 : 0);
    if (!parse_uint64(text, base, value) || value > limit) return false;
    out = negative ? (value == limit ? INT64_MIN : -(int64_t)value) : (int64_t)value;
    return true;
}

bool parse_typed_value(ScanType type, std::string_view text, void* out, std::string* error) {
    if (error) error->clear();
    auto fail = [&] { if (error) *error = "invalid or out-of-range value"; return false; };
    text = trimmed(text);
    if (!out || text.empty()) return fail();
    auto parse = [&](auto sample) {
        using T = decltype(sample);
        T value{};
        if constexpr (std::is_integral_v<T>) {
            size_t sign = text.front() == '+' || text.front() == '-' ? 1 : 0;
            int base = text.size() >= sign + 2 && text[sign] == '0' &&
                       (text[sign + 1] == 'x' || text[sign + 1] == 'X') ? 16 : 10;
            int64_t parsed = 0;
            if (!parse_int64(text, base, parsed) || parsed < std::numeric_limits<T>::min() ||
                parsed > std::numeric_limits<T>::max()) return fail();
            value = (T)parsed;
        } else {
            auto digits = text;
            bool negative = digits.front() == '-';
            if (negative || digits.front() == '+') digits.remove_prefix(1);
            if (digits.empty() || digits.front() == '+' || digits.front() == '-') return fail();
            auto format = std::chars_format::general;
            if (digits.size() >= 2 && digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X')) {
                digits.remove_prefix(2);
                format = std::chars_format::hex;
            }
            if (digits.empty() || digits.front() == '+' || digits.front() == '-') return fail();
            auto r = std::from_chars(digits.data(), digits.data() + digits.size(), value, format);
            if (r.ec != std::errc{} || r.ptr != digits.data() + digits.size() || !std::isfinite(value)) return fail();
            if (negative) value = -value;
        }
        memcpy(out, &value, sizeof(value));
        return true;
    };
    switch (type) {
        case ScanType::I8: return parse(int8_t{});
        case ScanType::I16: return parse(int16_t{});
        case ScanType::I32: return parse(int32_t{});
        case ScanType::I64: return parse(int64_t{});
        case ScanType::F32: return parse(float{});
        case ScanType::F64: return parse(double{});
    }
    return fail();
}

bool parse_scan_value(ScanType type, std::string_view text, ScanValue& out, std::string* error) {
    uint8_t bytes[8] = {};
    if (!parse_typed_value(type, text, bytes, error)) return false;
    if (type == ScanType::F32 || type == ScanType::F64) {
        double value = 0;
        if (type == ScanType::F32) {
            if (!parse_typed_value(ScanType::F64, text, &value, error)) return false;
        } else {
            memcpy(&value, bytes, sizeof(value));
        }
        ScanValue query{value};
        if (!prepare_scan_value(type, query)) {
            if (error) *error = "scan query is outside the native type range";
            return false;
        }
        out = query;
        return true;
    }
    int64_t value = 0;
    switch (type) {
        case ScanType::I8: { int8_t v; memcpy(&v, bytes, sizeof(v)); value = v; break; }
        case ScanType::I16: { int16_t v; memcpy(&v, bytes, sizeof(v)); value = v; break; }
        case ScanType::I32: { int32_t v; memcpy(&v, bytes, sizeof(v)); value = v; break; }
        case ScanType::I64: memcpy(&value, bytes, sizeof(value)); break;
        default: return false;
    }
    out = value;
    return true;
}

bool write_typed(const Target& target, uintptr_t addr, ScanType type, std::string_view text, std::string* error) {
    uint8_t bytes[8] = {};
    if (!parse_typed_value(type, text, bytes, error)) return false;
    size_t size = type_size(type);
    if (!addr || size > UINTPTR_MAX - addr) {
        if (error) *error = "invalid write span";
        return false;
    }
    if (!target.write(addr, bytes, size)) {
        if (error) *error = "value write failed";
        return false;
    }
    return true;
}

static bool file_error(std::string* error, const char* operation, DWORD code) {
    if (error) *error = std::string(operation) + " (Windows error " + std::to_string(code) + ")";
    return false;
}

bool read_file(const std::wstring& path, size_t limit, std::string& out, std::string* error) {
    if (error) error->clear();
    if (path.empty() || path.find(L'\0') != path.npos) return file_error(error, "invalid file path", ERROR_INVALID_NAME);
    HANDLE raw = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                             FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (raw == INVALID_HANDLE_VALUE) return file_error(error, "could not open file", GetLastError());
    std::unique_ptr<void, decltype(&CloseHandle)> file(raw, CloseHandle);
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(raw, &size)) return file_error(error, "could not measure file", GetLastError());
    if (size.QuadPart < 0 || (uint64_t)size.QuadPart > limit) {
        if (error) *error = "file exceeds its byte budget";
        return false;
    }
    try {
        std::string bytes((size_t)size.QuadPart, '\0');
        size_t done = 0;
        while (done < bytes.size()) {
            DWORD n = (DWORD)std::min<size_t>(bytes.size() - done, 1u << 20), got = 0;
            if (!ReadFile(raw, bytes.data() + done, n, &got, nullptr))
                return file_error(error, "incomplete file read", GetLastError());
            if (got != n) return file_error(error, "incomplete file read", ERROR_HANDLE_EOF);
            done += got;
        }
        if (!CloseHandle(file.release())) return file_error(error, "could not close file", GetLastError());
        out = std::move(bytes);
        return true;
    } catch (const std::bad_alloc&) {
        if (error) *error = "out of memory";
        return false;
    }
}

bool save_file(const std::wstring& path, std::string_view bytes, std::string* error) {
    if (error) error->clear();
    if (path.empty() || path.find(L'\0') != path.npos) return file_error(error, "invalid file path", ERROR_INVALID_NAME);
    size_t slash = path.find_last_of(L"\\/");
    std::wstring folder = slash == std::wstring::npos ? L"" : path.substr(0, slash + 1);
    static std::atomic<uint64_t> sequence{0};
    std::wstring temp;
    HANDLE file = INVALID_HANDLE_VALUE;
    DWORD attributes = GetFileAttributesW(path.c_str());
    bool replacing = attributes != INVALID_FILE_ATTRIBUTES;
    if (replacing && (attributes & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_DIRECTORY)))
        return file_error(error, "destination is read-only or a directory", ERROR_ACCESS_DENIED);
    if (!replacing && GetLastError() != ERROR_FILE_NOT_FOUND && GetLastError() != ERROR_PATH_NOT_FOUND)
        return file_error(error, "could not inspect destination", GetLastError());
    for (int i = 0; i < 32; ++i) {
        temp = folder + L".hexforge-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
               std::to_wstring(sequence.fetch_add(1)) + L".tmp";
        if (replacing) {
            // CopyFile preserves existing security/stream attributes, including
            // EFS metadata, before we replace only the staged file's main data.
            if (!CopyFileW(path.c_str(), temp.c_str(), TRUE)) {
                DWORD code = GetLastError();
                if (code == ERROR_FILE_EXISTS || code == ERROR_ALREADY_EXISTS) continue;
                // A failed copy may leave a partial destination. Do not delete
                // an uncertain path; the original is still intact.
                return file_error(error, "could not stage destination; any partial temporary file was retained", code);
            }
            file = CreateFileW(temp.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
            if (file == INVALID_HANDLE_VALUE) {
                DWORD code = GetLastError();
                DeleteFileW(temp.c_str());
                return file_error(error, "could not open staged destination", code);
            }
        } else {
            file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        }
        if (file != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_FILE_EXISTS && GetLastError() != ERROR_ALREADY_EXISTS)
            return file_error(error, "could not create temporary file", GetLastError());
    }
    if (file == INVALID_HANDLE_VALUE) return file_error(error, "temporary filename collisions", ERROR_FILE_EXISTS);
    DWORD failure = ERROR_SUCCESS;
    size_t done = 0;
    while (done < bytes.size()) {
        DWORD n = (DWORD)std::min<size_t>(bytes.size() - done, 1u << 20), put = 0;
        if (!WriteFile(file, bytes.data() + done, n, &put, nullptr) || put != n) {
            failure = GetLastError();
            if (!failure) failure = ERROR_WRITE_FAULT;
            break;
        }
        done += put;
    }
    if (!failure && !SetEndOfFile(file)) failure = GetLastError();
    if (!failure && !FlushFileBuffers(file)) failure = GetLastError();
    if (!CloseHandle(file) && !failure) failure = GetLastError();
    if (!failure) {
        // One same-directory rename, without COPY_ALLOWED: unlike ReplaceFile's
        // multi-step failure states, there is no delete-then-move cleanup window.
        DWORD flags = MOVEFILE_WRITE_THROUGH | (replacing ? MOVEFILE_REPLACE_EXISTING : 0);
        if (!MoveFileExW(temp.c_str(), path.c_str(), flags)) failure = GetLastError();
    }
    if (failure) {
        DeleteFileW(temp.c_str());
        return file_error(error, "file save failed", failure);
    }
    return true;
}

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

// #VERSION fields are hex byte lists; parse into bytes with a fixed bound.
static bool parse_hex_bytes(const std::string& text, std::vector<uint8_t>& out, size_t limit) {
    out.clear();
    size_t at = 0;
    while (at < text.size()) {
        while (at < text.size() && text[at] == ' ') ++at;
        if (at >= text.size()) break;
        if (text[at] == '?' && at + 1 < text.size() && text[at + 1] == '?') {
            out.push_back(0);
            at += 2;
            if (out.size() > limit) return false;
            continue;
        }
        auto nib = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        if (at + 1 >= text.size()) return false;
        int hi = nib(text[at]), lo = nib(text[at + 1]);
        if (hi < 0 || lo < 0) return false;
        out.push_back((uint8_t)((hi << 4) | lo));
        at += 2;
        if (out.size() > limit) return false;
    }
    return true;
}

static std::string format_hex_bytes(const std::vector<uint8_t>& bytes) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (size_t i = 0; i < bytes.size(); ++i) {
        if (i) out.push_back(' ');
        out.push_back(hex[(bytes[i] >> 4) & 0xF]);
        out.push_back(hex[bytes[i] & 0xF]);
    }
    return out;
}

static std::string module_utf8(const std::wstring& name) {
    if (name.empty() || name.size() > kMaxTrainerMetadata) return {};
    int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name.data(), (int)name.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)n, 0);
    if (n) WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name.data(), (int)name.size(), s.data(), n, nullptr, nullptr);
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
    return parse_uint64(text, 16, value);
}

static bool parse_pointer(const std::string& module, const std::string& root,
                          const std::string& offsets, PtrChain& out) {
    std::string name = unesc_script(module);
    if (name.empty() || name.size() > kMaxTrainerMetadata || name.find_first_of("\r\n\0", 0, 3) != std::string::npos) return false;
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
        int64_t off = 0;
        if (!parse_int64(token, 16, off) || out.offsets.size() >= 16) return false;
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

std::vector<PtrChain> compare_pointer_maps(const std::vector<PtrChain>& mapA,
                                           const std::vector<PtrChain>& mapB,
                                           int64_t maxDeviation,
                                           const std::wstring& onlyModule) {
    std::vector<PtrChain> out;
    if (maxDeviation < 0) maxDeviation = 0;
    auto eq_ci = [](const std::wstring& a, const std::wstring& b) {
        return a.size() == b.size() && _wcsicmp(a.c_str(), b.c_str()) == 0;
    };
    auto abs_diff = [](int64_t a, int64_t b) -> int64_t {
        return a >= b ? (a - b) : (b - a);
    };
    for (const auto& a : mapA) {
        if (a.module.empty() || a.offsets.empty()) continue;
        if (!onlyModule.empty() && !eq_ci(a.module, onlyModule)) continue;
        bool matched = false;
        for (const auto& b : mapB) {
            if (b.offsets.size() != a.offsets.size()) continue;
            if (!eq_ci(a.module, b.module)) continue;
            const int64_t rootDiff = abs_diff((int64_t)a.module_offset, (int64_t)b.module_offset);
            if (rootDiff > maxDeviation) continue;
            bool offsetsOk = true;
            for (size_t k = 0; k < a.offsets.size(); ++k) {
                if (abs_diff(a.offsets[k], b.offsets[k]) > maxDeviation) {
                    offsetsOk = false;
                    break;
                }
            }
            if (offsetsOk) { matched = true; break; }
        }
        if (matched) out.push_back(a);
    }
    return out;
}

void split_cheat_category(std::string_view label,
                          std::string& categoryOut,
                          std::string& displayNameOut) {
    while (!label.empty() && (label.front() == ' ' || label.front() == '\t')) label.remove_prefix(1);
    if (label.size() >= 3 && label.front() == '[') {
        size_t close = label.find(']');
        if (close != std::string_view::npos && close > 1) {
            std::string_view cat = label.substr(1, close - 1);
            std::string_view rest = label.substr(close + 1);
            while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) rest.remove_prefix(1);
            categoryOut.assign(cat.data(), cat.size());
            displayNameOut.assign(rest.empty() ? label.data() : rest.data(),
                                  rest.empty() ? label.size() : rest.size());
            return;
        }
    }
    categoryOut = "General";
    displayNameOut.assign(label.data(), label.size());
}

TrainerAuditReport audit_trainer_readiness(const TrainerDoc& doc, const Target* liveTarget) {
    TrainerAuditReport rep;
    const bool attached = liveTarget && liveTarget->attached();
    rep.checkedLive = attached;

    std::vector<int> seenHotkeys;
    for (size_t i = 0; i < doc.cheats.size(); ++i) {
        const Cheat& c = doc.cheats[i];
        std::string lbl(c.label);
        bool rowError = false;
        bool rowWarn  = false;
        auto add = [&](AuditSeverity sev, const std::string& msg) {
            rep.findings.push_back({sev, i, lbl, msg});
            if (sev == AuditSeverity::Error) { rowError = true; ++rep.errorCount; }
            else if (sev == AuditSeverity::Warning) { rowWarn = true; ++rep.warningCount; }
        };

        if (c.hotkey) {
            bool dup = false;
            for (int hk : seenHotkeys) if (hk == c.hotkey) { dup = true; break; }
            if (dup) add(AuditSeverity::Warning, "duplicate hotkey binding (" + hk_name(c.hotkey) + ")");
            seenHotkeys.push_back(c.hotkey);
        }

        if (c.kind == 0) {
            add(AuditSeverity::Warning, "absolute address will not survive game restart");
        } else if (c.kind == 1) {
            if (c.aob[0] == '\0') add(AuditSeverity::Error, "AOB NOP is missing its byte pattern");
            else if (!attached) add(AuditSeverity::Warning, "AOB unchecked (not attached to target)");
            if (!c.version.present) add(AuditSeverity::Warning, "no #VERSION health record saved");
        } else if (c.kind == 4) {
            if (!c.advanced) add(AuditSeverity::Error, "raw detour is not acknowledged");
            if (c.aob[0] == '\0') add(AuditSeverity::Error, "raw detour is missing its AOB pattern");
            else if (!attached) add(AuditSeverity::Warning, "AOB unchecked (not attached to target)");
        } else if (c.kind == 5) {
            if (c.script.empty()) add(AuditSeverity::Error, "Lua cheat is missing its ENABLE chunk");
            if (c.scriptOff.empty()) add(AuditSeverity::Warning, "Lua cheat has empty DISABLE chunk (enable-only)");
        }

        if (!rowError && !rowWarn) ++rep.okCount;
    }
    return rep;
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
    size_t length = strnlen_s(c.value, sizeof(c.value));
    uint8_t parsed[8] = {};
    if (length == sizeof(c.value) || c.freezeMode < 0 || c.freezeMode > 2 ||
        !parse_typed_value(scan_type_of(c.type), std::string_view(c.value, length), parsed, &c.rtError)) {
        if (c.rtError.empty()) c.rtError = "invalid value-cheat configuration";
        return false;
    }
    auto apply = [&](auto sample) {
        using T = decltype(sample);
        T current{};
        if (!t.read(a, &current, sizeof(current))) { c.rtError = "value read failed"; return false; }
        T desired{};
        memcpy(&desired, parsed, sizeof(desired));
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
    auto valid_text = [](std::string_view s, size_t limit) { return s.size() <= limit && s.find('\0') == s.npos; };
    if (doc.cheats.size() > kMaxTrainerEntries || doc.image.size() > kMaxTrainerImage) return {};
    for (const auto* s : {&doc.title, &doc.target, &doc.github, &doc.discord, &doc.author, &doc.version, &doc.updateUrl, &doc.imageName})
        if (!valid_text(*s, kMaxTrainerMetadata)) return {};
    for (const auto& c : doc.cheats) {
        if (!memchr(c.label, 0, sizeof(c.label)) || !memchr(c.value, 0, sizeof(c.value)) ||
            !memchr(c.note, 0, sizeof(c.note)) || !memchr(c.aob, 0, sizeof(c.aob)) ||
            !memchr(c.module, 0, sizeof(c.module)) ||
            c.type < 0 || c.type > 5 || c.kind < 0 || c.kind > 5 || c.mode < 0 || c.mode > 1 ||
            !valid_text(c.script, kMaxAsmSource) || !valid_text(c.scriptOff, kMaxAsmSource)) return {};
        if (c.kind == 5 && c.script.empty()) return {};   // a Lua cheat needs its enable chunk
        if (c.kind == 3) {
            std::string name = module_utf8(c.pointer.module);
            if (name.empty() || !valid_text(name, kMaxTrainerMetadata) || name.find_first_of("\r\n") != name.npos ||
                c.pointer.offsets.empty() || c.pointer.offsets.size() > 16) return {};
        }
        if (c.kind == 4 &&
            (c.script.empty() || c.aob[0] == '\0' || std::string_view(c.aob).find_first_of("\r\n") != std::string_view::npos))
            return {};   // a raw detour must carry both code and a location pattern
    }
    std::string o = "HEXFORGE1\n";
    o += "#TITLE=" + sanitize(doc.title) + "\n";
    o += "#TARGET=" + sanitize(doc.target) + "\n";
    if (!doc.github.empty())    o += "#GITHUB=" + sanitize(doc.github) + "\n";
    if (!doc.discord.empty())   o += "#DISCORD=" + sanitize(doc.discord) + "\n";
    if (!doc.author.empty())    o += "#AUTHOR=" + sanitize(doc.author) + "\n";
    if (!doc.version.empty())   o += "#VERSION=" + sanitize(doc.version) + "\n";
    if (!doc.updateUrl.empty()) o += "#UPDATE_URL=" + sanitize(doc.updateUrl) + "\n";
    if (!doc.imageName.empty()) o += "#IMAGE=" + sanitize(doc.imageName) + "\n";
    // Always embed the palette so the exported runner matches the Studio. Older
    // documents without this block fall back to Obsidian when parsed.
    o += "#THEME=";
    o += theme_slug(doc.theme);
    o += "\n";
    // Optional window layout. Omitting it when it is default keeps older files and
    // the common case unchanged. An empty item list means "document order", which
    // is also the default, so it is not a difference.
    {
        TrainerLayout def = default_layout(doc.cheats.size());
        bool custom = doc.layout.version != def.version || doc.layout.columns != def.columns ||
                      doc.layout.buttonWidth != def.buttonWidth ||
                      doc.layout.buttonHeight != def.buttonHeight ||
                      doc.layout.spacing != def.spacing || doc.layout.accent != def.accent ||
                      (!doc.layout.items.empty() && doc.layout.items != def.items);
        if (custom) {
            char head[128];
            snprintf(head, sizeof(head), "#LAYOUT=%u|%d|%d|%d|%d|%08X|",
                     doc.layout.version, doc.layout.columns, doc.layout.buttonWidth,
                     doc.layout.buttonHeight, doc.layout.spacing, doc.layout.accent);
            std::string items;
            for (const auto& item : doc.layout.items) {
                if (!items.empty()) items.push_back(',');
                items += std::to_string(item.cheat) + ":" + std::to_string(item.order) + ":" +
                         (item.hidden ? "1" : "0");
            }
            o += head;
            o += items;
            o += '\n';
        }
    }
    for (size_t i = 0; i < doc.cheats.size(); ++i) {
        const Cheat& vc = doc.cheats[i];
        if (!vc.version.present) continue;
        if (vc.version.tag.size() > 128 || vc.version.aob.size() > 64 || vc.version.aobMask.size() > 64 ||
            vc.version.bytesAtMatch.size() > 64) return {};
        std::string aobText;
        for (size_t k = 0; k < vc.version.aob.size(); ++k) {
            if (k) aobText.push_back(' ');
            const bool fixed = k >= vc.version.aobMask.size() || vc.version.aobMask[k] != 0;
            if (fixed) {
                char b[4];
                snprintf(b, sizeof(b), "%02X", vc.version.aob[k]);
                aobText += b;
            } else {
                aobText += "??";
            }
        }
        char head[256];
        snprintf(head, sizeof(head), "#VERSION=%zu|%s|%08X|%08X|%08X|",
                 i, sanitize(vc.version.tag).c_str(), (unsigned)vc.version.moduleTimeDateStamp,
                 (unsigned)vc.version.moduleSizeOfImage, (unsigned)vc.version.exeHash32);
        o += head;
        o += aobText;
        o += '|';
        o += format_hex_bytes(vc.version.bytesAtMatch);
        o += '\n';
        if (o.size() > kMaxTrainerText) return {};
    }
    for (size_t i = 0; i < doc.cheats.size(); ++i) {
        const Cheat& pc = doc.cheats[i];
        if (pc.uiControl == 0 && pc.paramName[0] == '\0') continue;
        if (pc.uiControl < 0 || pc.uiControl > 2 || !memchr(pc.paramName, 0, sizeof(pc.paramName))) return {};
        char pbuf[160];
        snprintf(pbuf, sizeof(pbuf), "#PARAM=%zu|%d|%s|%.4g|%.4g|%.4g\n",
                 i, pc.uiControl, sanitize(pc.paramName).c_str(),
                 (double)pc.paramMin, (double)pc.paramMax, (double)pc.paramStep);
        o += pbuf;
        if (o.size() > kMaxTrainerText) return {};
    }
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
        } else if (c.kind == 4) {
            // Field 12 = advanced flag (1/0), field 13 = module name (may be empty).
            o += '|';
            o += c.advanced ? '1' : '0';
            o += '|' + esc_script(std::string(c.module));
        } else if (c.kind == 5) {
            // Field 12 = the disable chunk (may be empty). Always emitted so the
            // enable/disable pair round-trips even when disable is blank.
            o += '|';
            o += esc_script(c.scriptOff);
        }
        o += '\n';
        if (o.size() > kMaxTrainerText) return {};
    }
    return o;
}

bool parse_trainer(const std::string& text, TrainerDoc& out, std::string* error) {
    if (error) error->clear();
    size_t lineNo = 0;
    auto fail = [&](const char* why) {
        if (error) *error = "line " + std::to_string(lineNo) + ": " + why;
        return false;
    };
    if (text.size() > kMaxTrainerText || text.find('\0') != text.npos) return fail("oversized text or embedded NUL");
    try {
        TrainerDoc parsed;
        struct PendingVersion { size_t index; CheatVersion version; };
        std::vector<PendingVersion> pendingVersions;
        struct PendingParam {
            size_t index = 0;
            int uiControl = 0;
            std::string paramName;
            float pmin = 0.1f, pmax = 100.0f, pstep = 0.5f;
        };
        std::vector<PendingParam> pendingParams;
        bool sawHeader = false;
        std::string_view input(text);
        while (!input.empty()) {
            if (++lineNo > 65536) return fail("document exceeds its line budget");
            size_t nl = input.find('\n');
            std::string_view line = input.substr(0, nl);
            input.remove_prefix(nl == input.npos ? input.size() : nl + 1);
            while (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            if (trimmed(line).empty()) continue;
            if (line == "HEXFORGE1") {
                if (sawHeader || !parsed.cheats.empty()) return fail("misplaced or repeated header");
                sawHeader = true;
                continue;
            }
            if (line.front() == '#') {
                size_t eq = line.find('=');
                if (eq == line.npos) continue;
                auto key = line.substr(1, eq - 1), value = line.substr(eq + 1);
                std::string* dest = key == "TITLE" ? &parsed.title : key == "TARGET" ? &parsed.target
                    : key == "GITHUB" ? &parsed.github : key == "DISCORD" ? &parsed.discord
                    : key == "AUTHOR" ? &parsed.author
                    : key == "UPDATE_URL" ? &parsed.updateUrl
                    : key == "VERSION" && value.find('|') == value.npos ? &parsed.version
                    : key == "IMAGE" ? &parsed.imageName : nullptr;
                if (dest) {
                    if (value.size() > kMaxTrainerMetadata || value.find('\r') != value.npos) return fail("invalid metadata");
                    dest->assign(value);
                } else if (key == "PARAM") {
                    std::string s(value);
                    std::vector<std::string> parts;
                    size_t start = 0;
                    for (;;) {
                        size_t bar = s.find('|', start);
                        parts.push_back(s.substr(start, bar == std::string::npos ? std::string::npos : bar - start));
                        if (bar == std::string::npos) break;
                        start = bar + 1;
                    }
                    if (parts.size() != 6) return fail("malformed param record");
                    uint64_t idx = 0, ctrl = 0;
                    if (!parse_uint64(parts[0], 10, idx) || idx > kMaxTrainerEntries ||
                        !parse_uint64(parts[1], 10, ctrl) || ctrl > 2 || parts[2].size() >= 32)
                        return fail("invalid param record");
                    PendingParam pp;
                    pp.index = (size_t)idx;
                    pp.uiControl = (int)ctrl;
                    pp.paramName = parts[2];
                    pp.pmin  = (float)std::strtod(parts[3].c_str(), nullptr);
                    pp.pmax  = (float)std::strtod(parts[4].c_str(), nullptr);
                    pp.pstep = (float)std::strtod(parts[5].c_str(), nullptr);
                    if (pp.pstep <= 0.0f) pp.pstep = 0.5f;
                    if (pp.pmax < pp.pmin) pp.pmax = pp.pmin + 1.0f;
                    pendingParams.push_back(std::move(pp));
                } else if (key == "THEME") {
                    if (value.size() > 32 || value.find('\r') != value.npos) return fail("invalid theme");
                    parsed.theme = theme_from_slug(value);
                } else if (key == "VERSION") {
                    // index|tag|TimeDateStamp|SizeOfImage|hash32|aob text|bytes hex
                    std::string s(value);
                    std::vector<std::string> parts;
                    size_t start = 0;
                    for (;;) {
                        size_t bar = s.find('|', start);
                        parts.push_back(s.substr(start, bar == std::string::npos ? std::string::npos : bar - start));
                        if (bar == std::string::npos) break;
                        start = bar + 1;
                    }
                    if (parts.size() != 7) return fail("malformed version record");
                    uint64_t idx = 0, stamp = 0, image = 0, hash = 0;
                    if (!parse_uint64(parts[0], 10, idx) || idx > kMaxTrainerEntries ||
                        !parse_uint64(parts[2], 16, stamp) || stamp > UINT32_MAX ||
                        !parse_uint64(parts[3], 16, image) || image > UINT32_MAX ||
                        !parse_uint64(parts[4], 16, hash) || hash > UINT32_MAX)
                        return fail("invalid version numbers");
                    if (parts[1].size() > 128 || parts[1].find('\r') != std::string::npos)
                        return fail("invalid version tag");
                    CheatVersion cv;
                    cv.tag = parts[1];
                    cv.moduleTimeDateStamp = (uint32_t)stamp;
                    cv.moduleSizeOfImage = (uint32_t)image;
                    cv.exeHash32 = (uint32_t)hash;
                    cv.aob.clear();
                    cv.aobMask.clear();
                    {
                        size_t at = 0;
                        while (at < parts[5].size()) {
                            while (at < parts[5].size() && parts[5][at] == ' ') ++at;
                            if (at >= parts[5].size()) break;
                            if (cv.aob.size() >= 64) return fail("version aob exceeds 64 bytes");
                            if (at + 1 < parts[5].size() && parts[5][at] == '?' && parts[5][at + 1] == '?') {
                                cv.aob.push_back(0);
                                cv.aobMask.push_back(0);
                                at += 2;
                            } else {
                                auto nib = [](char c) -> int {
                                    if (c >= '0' && c <= '9') return c - '0';
                                    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                                    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                                    return -1;
                                };
                                if (at + 1 >= parts[5].size()) return fail("invalid version aob");
                                int hi = nib(parts[5][at]), lo = nib(parts[5][at + 1]);
                                if (hi < 0 || lo < 0) return fail("invalid version aob");
                                cv.aob.push_back((uint8_t)((hi << 4) | lo));
                                cv.aobMask.push_back(1);
                                at += 2;
                            }
                        }
                        bool anyFixed = false;
                        for (uint8_t m : cv.aobMask) if (m) { anyFixed = true; break; }
                        if (!cv.aob.empty() && !anyFixed) return fail("version aob must contain at least one fixed byte");
                    }
                    if (!parse_hex_bytes(parts[6], cv.bytesAtMatch, 64)) return fail("invalid version bytes");
                    cv.present = true;
                    pendingVersions.push_back({(size_t)idx, std::move(cv)});
                } else if (key == "LAYOUT") {
                    // version|cols|bw|bh|spacing|accenthex|cheat:order:hidden,...
                    std::string s(value);
                    std::vector<std::string> parts;
                    size_t start = 0;
                    for (;;) {
                        size_t bar = s.find('|', start);
                        parts.push_back(s.substr(start, bar == std::string::npos ? std::string::npos : bar - start));
                        if (bar == std::string::npos) break;
                        start = bar + 1;
                    }
                    if (parts.size() != 7) return fail("malformed layout");
                    auto to_int = [](const std::string& t, long long& out) {
                        try { size_t used = 0; out = std::stoll(t, &used, 10); return used == t.size(); }
                        catch (...) { return false; }
                    };
                    TrainerLayout lay;
                    long long v = 0, ccols = 0, bw = 0, bh = 0, sp = 0;
                    if (!to_int(parts[0], v) || !to_int(parts[1], ccols) || !to_int(parts[2], bw) ||
                        !to_int(parts[3], bh) || !to_int(parts[4], sp))
                        return fail("malformed layout numbers");
                    lay.version = (uint32_t)v; lay.columns = (int)ccols; lay.buttonWidth = (int)bw;
                    lay.buttonHeight = (int)bh; lay.spacing = (int)sp;
                    lay.accent = (uint32_t)std::strtoul(parts[5].c_str(), nullptr, 16);
                    if (!parts[6].empty()) {
                        std::string items = parts[6];
                        size_t at = 0;
                        for (;;) {
                            size_t comma = items.find(',', at);
                            std::string one = items.substr(at, comma == std::string::npos ? std::string::npos : comma - at);
                            size_t c1 = one.find(':'), c2 = one.rfind(':');
                            if (c1 == std::string::npos || c2 == c1) return fail("malformed layout item");
                            long long ci = 0, oi = 0;
                            if (!to_int(one.substr(0, c1), ci) || !to_int(one.substr(c1 + 1, c2 - c1 - 1), oi))
                                return fail("malformed layout item numbers");
                            if (ci < 0 || ci >= (long long)kMaxTrainerEntries)
                                return fail("malformed layout item index");
                            lay.items.push_back({(size_t)ci, (int)oi, one.substr(c2 + 1) == "1"});
                            if (comma == std::string::npos) break;
                            at = comma + 1;
                        }
                    }
                    parsed.layout = std::move(lay);
                }
                continue;
            }
            if (parsed.cheats.size() == kMaxTrainerEntries || line.size() > kMaxTrainerRow)
                return fail("entry or line exceeds its budget");
            std::string_view f[15];
            size_t nf = 0;
            for (;;) {
                if (nf == std::size(f)) return fail("too many fields");
                size_t bar = line.find('|');
                f[nf++] = line.substr(0, bar);
                if (bar == line.npos) break;
                line.remove_prefix(bar + 1);
            }
            if (nf < 6) return fail("incomplete cheat row");
            Cheat c;
            auto copy = [&](auto& dest, size_t index) {
                if (index >= nf) return true;
                if (f[index].size() >= sizeof(dest) || f[index].find('\r') != f[index].npos) return false;
                memcpy(dest, f[index].data(), f[index].size());
                dest[f[index].size()] = 0;
                return true;
            };
            auto number = [&](size_t index, int min, int max, int& dest, bool optional = false) {
                if (optional && (index >= nf || f[index].empty())) return true;
                int64_t v = 0;
                if (index >= nf || !parse_int64(f[index], 10, v) || v < min || v > max) return false;
                dest = (int)v;
                return true;
            };
            uint64_t address = 0;
            int freeze = 0;
            if (!copy(c.label, 0) || !copy(c.value, 3) || !copy(c.note, 7) || !copy(c.aob, 10) ||
                !parse_uint64(f[1], 16, address) || address > UINTPTR_MAX ||
                !number(2, 0, 5, c.type) || !number(4, 0, 1, freeze) || !number(5, 0, 4095, c.hotkey) ||
                !number(6, 0, 1, c.mode, true) || !number(8, 0, 2, c.freezeMode, true) ||
                !number(9, 0, 5, c.kind, true)) return fail("invalid, overflowing or overlong field");
            c.addr = (uintptr_t)address;
            c.freeze = freeze != 0;
            // A packed hotkey with modifiers but no key cannot be registered.
            if (c.hotkey && hk_vk_of(c.hotkey) == 0) return fail("hotkey has modifiers but no key");
            if (nf >= 12) c.script = unesc_script(std::string(f[11]));
            if (c.script.size() > kMaxAsmSource || c.script.find('\0') != c.script.npos)
                return fail("invalid script size or embedded NUL");
            if (c.kind == 3) {
                if (nf != 15 || !parse_pointer(std::string(f[12]), std::string(f[13]), std::string(f[14]), c.pointer))
                    return fail("invalid pointer path");
                c.addr = 0;
            } else if (c.kind == 4) {
                // field 12 = advanced flag, field 13 = module. A missing flag means
                // "not acknowledged", which is the safe default.
                if (nf < 13) return fail("raw detour is missing its acknowledgement flag");
                int adv = 0;
                if (!f[12].empty() && !number(12, 0, 1, adv)) return fail("invalid raw detour acknowledgement");
                c.advanced = adv != 0;
                if (nf >= 14 && !copy(c.module, 13)) return fail("invalid raw detour module");
                c.freeze = false;
            } else if (c.kind == 5) {
                // A Lua cheat loads DISABLED: scripts must never run merely because
                // the file was opened. Field 12 is the optional disable chunk.
                if (c.script.empty()) return fail("Lua cheat is missing its enable script");
                if (nf >= 13 && !f[12].empty()) c.scriptOff = unesc_script(std::string(f[12]));
                if (c.scriptOff.size() > kMaxAsmSource || c.scriptOff.find('\0') != c.scriptOff.npos)
                    return fail("invalid Lua disable script size or embedded NUL");
                c.freeze = false;
            } else {
                for (size_t i = 12; i < nf; ++i) if (!f[i].empty()) return fail("pointer fields on a non-pointer cheat");
            }
            if (is_code_cheat(c) || is_lua_cheat(c)) c.freeze = false;
            parsed.cheats.push_back(std::move(c));
        }
        if (!sawHeader && parsed.cheats.empty()) return fail("no trainer header or entries");
        for (auto& pv : pendingVersions) {
            if (pv.index >= parsed.cheats.size()) return fail("version record references a missing cheat");
            parsed.cheats[pv.index].version = std::move(pv.version);
        }
        for (auto& pp : pendingParams) {
            if (pp.index >= parsed.cheats.size()) return fail("param record references a missing cheat");
            Cheat& tc = parsed.cheats[pp.index];
            tc.uiControl = pp.uiControl;
            strncpy_s(tc.paramName, sizeof(tc.paramName), pp.paramName.c_str(), _TRUNCATE);
            tc.paramMin = pp.pmin;
            tc.paramMax = pp.pmax;
            tc.paramStep = pp.pstep;
        }
        out = std::move(parsed);
        return true;
    } catch (const std::bad_alloc&) {
        if (error) *error = "out of memory";
        return false;
    }
}

bool read_embedded_trainer(TrainerDoc& out, const std::wstring& exe_path, std::string* error) {
    if (error) error->clear();
    auto fail = [&](const char* why) { if (error) *error = why; return false; };
    std::wstring path = exe_path;
    if (path.empty()) {
        wchar_t self[MAX_PATH];
        DWORD n = GetModuleFileNameW(nullptr, self, MAX_PATH);
        if (!n || n == MAX_PATH) return fail("could not obtain a complete executable path");
        path = self;
    }
    if (path.find(L'\0') != path.npos) return fail("invalid executable path");
    FILE* raw = nullptr;
    _wfopen_s(&raw, path.c_str(), L"rb");
    if (!raw) return fail("could not open executable");
    std::unique_ptr<FILE, decltype(&fclose)> file(raw, fclose);
    if (_fseeki64(raw, 0, SEEK_END) != 0) return fail("could not seek executable");
    int64_t size = _ftelli64(raw);
    if (size < 16) return fail("missing trainer footer");
    auto read_at = [&](uint64_t offset, void* dest, size_t count) {
        return offset <= (uint64_t)size && count <= (uint64_t)size - offset &&
               _fseeki64(raw, (int64_t)offset, SEEK_SET) == 0 && fread(dest, 1, count, raw) == count;
    };
    char magic[8] = {};
    if (!read_at((uint64_t)size - 8, magic, 8)) return fail("incomplete trainer footer read");
    uint64_t footer = memcmp(magic, kTrainerMagic2, 8) == 0 ? 24 : 16;
    if (footer == 16 && memcmp(magic, kTrainerMagic, 8) != 0) return fail("unrecognized trainer footer");
    if ((uint64_t)size < footer) return fail("truncated trainer footer");
    uint64_t textLen = 0, imgLen = 0;
    uint64_t body = (uint64_t)size - footer;
    if (!read_at(body, &textLen, 8) || (footer == 24 && !read_at(body + 8, &imgLen, 8)))
        return fail("incomplete trainer length read");
    // Subtraction checks precede every cast/allocation; no signed casts or sum
    // overflow can disguise a high-bit length as a small valid payload.
    if (!textLen || textLen > kMaxTrainerText || imgLen > kMaxTrainerImage ||
        textLen > body || imgLen > body - textLen) return fail("invalid trainer payload lengths");
    try {
        std::string text((size_t)textLen, '\0');
        if (!read_at(body - imgLen - textLen, text.data(), text.size())) return fail("incomplete trainer text read");
        TrainerDoc parsed;
        if (!parse_trainer(text, parsed, error)) return false;
        parsed.image.resize((size_t)imgLen);
        if (imgLen && !read_at(body - imgLen, parsed.image.data(), parsed.image.size()))
            return fail("incomplete trainer image read");
        if (fclose(file.release()) != 0) return fail("could not close executable");
        out = std::move(parsed);
        return true;
    } catch (const std::bad_alloc&) {
        return fail("out of memory");
    }
}

bool export_trainer(const std::wstring& output, const std::wstring& runner, const TrainerDoc& doc, std::string* error) {
    if (error) error->clear();
    try {
        std::string payload = serialize_trainer(doc);
        if (payload.empty()) { if (error) *error = "invalid or oversized trainer document"; return false; }
        std::string bytes;
        constexpr size_t maxExecutable = 256u << 20;
        if (!read_file(runner, maxExecutable, bytes, error)) return false;
        size_t extra = payload.size() + doc.image.size() + (doc.image.empty() ? 16 : 24);
        if (extra > maxExecutable - bytes.size()) { if (error) *error = "export exceeds executable byte budget"; return false; }
        bytes += payload;
        uint64_t textLen = payload.size(), imgLen = doc.image.size();
        if (imgLen) bytes.append((const char*)doc.image.data(), doc.image.size());
        bytes.append((const char*)&textLen, sizeof(textLen));
        if (imgLen) bytes.append((const char*)&imgLen, sizeof(imgLen));
        bytes.append(imgLen ? kTrainerMagic2 : kTrainerMagic, 8);
        return save_file(output, bytes, error);
    } catch (const std::bad_alloc&) {
        if (error) *error = "out of memory";
        return false;
    }
}

bool append_trainer_overlay(const std::wstring& exe_path, const TrainerDoc& doc, std::string* error) {
    return export_trainer(exe_path, exe_path, doc, error);
}

} // namespace hx
