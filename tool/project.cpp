// project.cpp — .hxproj session workspace manifest parser/serializer (ADR-051).
#include "project.hpp"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace hx {

namespace {

bool has_nul(std::string_view s) noexcept {
    return s.find('\0') != std::string_view::npos;
}

bool has_crlf(std::string_view s) noexcept {
    return s.find('\r') != std::string_view::npos || s.find('\n') != std::string_view::npos;
}

std::string escape_inline(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (char c : s) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:   out.push_back(c); break;
        }
    }
    return out;
}

bool unescape_inline(std::string_view s, size_t maxBytes, std::string& out, std::string* error) {
    out.clear();
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (out.size() >= maxBytes) {
            if (error) *error = "inline project field exceeds size limit";
            return false;
        }
        char c = s[i];
        if (c == '\\') {
            if (i + 1 >= s.size()) {
                if (error) *error = "truncated escape sequence in project file";
                return false;
            }
            char n = s[++i];
            switch (n) {
                case '\\': out.push_back('\\'); break;
                case 'n':  out.push_back('\n'); break;
                case 'r':  out.push_back('\r'); break;
                case 't':  out.push_back('\t'); break;
                default:
                    if (error) *error = "unknown escape sequence in project file";
                    return false;
            }
        } else {
            out.push_back(c);
        }
    }
    return true;
}

bool parse_hex64(std::string_view s, uint64_t& out) {
    if (s.empty()) return false;
    if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s.remove_prefix(2);
    if (s.empty() || s.size() > 16) return false;
    uint64_t v = 0;
    for (char c : s) {
        int d = -1;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = 10 + (c - 'a');
        else if (c >= 'A' && c <= 'F') d = 10 + (c - 'A');
        else return false;
        v = (v << 4) | (uint64_t)d;
    }
    out = v;
    return true;
}

bool parse_u32_hex_or_dec(std::string_view s, uint32_t& out) {
    uint64_t v = 0;
    if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        if (!parse_hex64(s, v) || v > 0xFFFFFFFFULL) return false;
        out = (uint32_t)v;
        return true;
    }
    if (s.empty() || s.size() > 10) return false;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + (uint64_t)(c - '0');
        if (v > 0xFFFFFFFFULL) return false;
    }
    out = (uint32_t)v;
    return true;
}

std::string fmt_hex64(uint64_t v) {
    char b[24];
    snprintf(b, sizeof(b), "0x%llX", (unsigned long long)v);
    return b;
}

std::string fmt_hex32(uint32_t v) {
    char b[16];
    snprintf(b, sizeof(b), "0x%08X", (unsigned)v);
    return b;
}

bool ieq_wide(const std::wstring& a, const std::wstring& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (towlower(a[i]) != towlower(b[i])) return false;
    return true;
}

} // namespace

std::string canonical_exe_name(std::string_view raw) {
    while (!raw.empty() && std::isspace((unsigned char)raw.front())) raw.remove_prefix(1);
    while (!raw.empty() && std::isspace((unsigned char)raw.back())) raw.remove_suffix(1);
    if (raw.size() >= 5 && raw.substr(raw.size() - 5) == " [PE]")
        raw.remove_suffix(5);
    return std::string(raw);
}

std::string serialize_project(const ProjectDoc& doc, std::string* error) {
    auto fail = [&](const char* why) -> std::string {
        if (error) *error = why;
        return {};
    };
    if (error) error->clear();

    if (doc.autoAsmCode.size() > kMaxProjectEditorBytes) return fail("Auto Asm buffer exceeds 256 KiB project cap");
    if (doc.luaCode.size() > kMaxProjectEditorBytes) return fail("Lua buffer exceeds 256 KiB project cap");
    if (doc.note.size() > kMaxProjectNoteBytes) return fail("project note exceeds 16 KiB cap");
    if (doc.watches.size() > kMaxProjectWatches) return fail("watch list exceeds 256-entry cap");
    if (doc.structLib.size() > kMaxProjectRefs || doc.snapshots.size() > kMaxProjectRefs ||
        doc.traceFiles.size() > kMaxProjectRefs || doc.symbolFiles.size() > kMaxProjectRefs)
        return fail("project reference list exceeds 64-entry cap");

    auto check_single = [&](std::string_view v) { return !has_nul(v) && !has_crlf(v) && v.size() <= 1024; };
    const std::string cleanExe = canonical_exe_name(doc.target.exeName);
    if (!check_single(cleanExe) || !check_single(doc.target.fullPath) ||
        !check_single(doc.xrefFile) || !check_single(doc.structFile) ||
        !check_single(doc.trainerFile) || !check_single(doc.disasmLocation) ||
        !check_single(doc.autoAsmName))
        return fail("single-line project field contains invalid characters or exceeds 1024 bytes");
    if (has_nul(doc.autoAsmCode) || has_nul(doc.luaCode) || has_nul(doc.note))
        return fail("inline project buffer contains NUL byte");

    std::string out;
    out.reserve(2048 + doc.autoAsmCode.size() + doc.luaCode.size() + doc.note.size());
    out += "HXPROJ1\n";
    if (!cleanExe.empty())              out += "TARGET_EXE=" + cleanExe + "\n";
    if (!doc.target.fullPath.empty())   out += "TARGET_PATH=" + doc.target.fullPath + "\n";
    if (doc.target.timeDateStamp)       out += "TARGET_STAMP=" + fmt_hex32(doc.target.timeDateStamp) + "\n";
    if (doc.target.sizeOfImage)         out += "TARGET_SIZE=" + fmt_hex32(doc.target.sizeOfImage) + "\n";
    if (doc.target.checkSum)            out += "TARGET_CHECKSUM=" + fmt_hex32(doc.target.checkSum) + "\n";
    if (doc.target.exeHash)             out += "TARGET_HASH=" + fmt_hex64(doc.target.exeHash) + "\n";

    if (!doc.xrefFile.empty())          out += "XREF_FILE=" + doc.xrefFile + "\n";
    if (!doc.structFile.empty())        out += "STRUCT_FILE=" + doc.structFile + "\n";
    for (const auto& s : doc.structLib) {
        if (!check_single(s)) return fail("invalid struct library path");
        if (!s.empty()) out += "STRUCT_LIB=" + s + "\n";
    }
    if (!doc.trainerFile.empty())       out += "TRAINER_FILE=" + doc.trainerFile + "\n";
    for (const auto& s : doc.snapshots) {
        if (!check_single(s)) return fail("invalid snapshot reference");
        if (!s.empty()) out += "SNAPSHOT_REF=" + s + "\n";
    }
    for (const auto& s : doc.traceFiles) {
        if (!check_single(s)) return fail("invalid trace path");
        if (!s.empty()) out += "TRACE_FILE=" + s + "\n";
    }
    for (const auto& s : doc.symbolFiles) {
        if (!check_single(s)) return fail("invalid symbol path");
        if (!s.empty()) out += "SYMBOL_FILE=" + s + "\n";
    }

    if (!doc.disasmLocation.empty())    out += "DISASM_ADDR=" + doc.disasmLocation + "\n";
    for (const auto& w : doc.watches) {
        if (!check_single(w.module) || !check_single(w.label) ||
            w.module.find('|') != std::string::npos || w.label.find('|') != std::string::npos)
            return fail("invalid watch entry characters");
        if (w.type < 0 || w.type > 5) return fail("invalid watch type");
        if (w.stale || w.module.empty()) {
            out += "WATCH=STALE|" + fmt_hex64(w.staleAbsAddr) + "|" + std::to_string(w.type) + "|" + w.label + "\n";
        } else {
            out += "WATCH=MOD|" + w.module + "+" + fmt_hex64(w.rva) + "|" + std::to_string(w.type) + "|" + w.label + "\n";
        }
    }

    if (!doc.autoAsmName.empty())       out += "AUTOASM_NAME=" + doc.autoAsmName + "\n";
    if (!doc.autoAsmCode.empty())       out += "AUTOASM_CODE=" + escape_inline(doc.autoAsmCode) + "\n";
    if (!doc.luaCode.empty())           out += "LUA_CODE=" + escape_inline(doc.luaCode) + "\n";
    if (!doc.note.empty())              out += "NOTE=" + escape_inline(doc.note) + "\n";
    if (doc.hasTheme)                   out += std::string("THEME=") + theme_slug(doc.theme) + "\n";

    if (out.size() > kMaxProjectFileBytes) return fail("serialized .hxproj exceeds 1 MiB limit");
    return out;
}

bool parse_project(std::string_view text, ProjectDoc& out, std::string* error) {
    auto fail = [&](const char* why) -> bool {
        if (error) *error = why;
        return false;
    };
    if (error) error->clear();
    if (text.empty()) return fail("project file is empty");
    if (text.size() > kMaxProjectFileBytes) return fail("project file exceeds 1 MiB limit");
    if (has_nul(text)) return fail("project file contains NUL bytes");

    ProjectDoc staged;
    bool sawHeader = false;
    size_t pos = 0;
    size_t lineCount = 0;

    while (pos < text.size()) {
        if (++lineCount > 2048) return fail("project file exceeds line budget");
        size_t nl = text.find('\n', pos);
        std::string_view line = text.substr(pos, nl == std::string_view::npos ? text.size() - pos : nl - pos);
        pos = (nl == std::string_view::npos) ? text.size() : nl + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.empty()) continue;

        if (!sawHeader) {
            if (line != "HXPROJ1") return fail("missing or invalid HXPROJ1 header");
            sawHeader = true;
            continue;
        }
        if (line.front() == '#') continue; // comment line

        size_t eq = line.find('=');
        if (eq == std::string_view::npos || eq == 0) return fail("malformed key=value line in project file");
        std::string_view key = line.substr(0, eq);
        std::string_view val = line.substr(eq + 1);

        if (key == "TARGET_EXE") {
            if (val.size() > 260) return fail("TARGET_EXE too long");
            staged.target.exeName = canonical_exe_name(val);
        } else if (key == "TARGET_PATH") {
            if (val.size() > 1024) return fail("TARGET_PATH too long");
            staged.target.fullPath.assign(val);
        } else if (key == "TARGET_STAMP") {
            if (!parse_u32_hex_or_dec(val, staged.target.timeDateStamp)) return fail("invalid TARGET_STAMP");
        } else if (key == "TARGET_SIZE") {
            if (!parse_u32_hex_or_dec(val, staged.target.sizeOfImage)) return fail("invalid TARGET_SIZE");
        } else if (key == "TARGET_CHECKSUM") {
            if (!parse_u32_hex_or_dec(val, staged.target.checkSum)) return fail("invalid TARGET_CHECKSUM");
        } else if (key == "TARGET_HASH") {
            if (!parse_hex64(val, staged.target.exeHash)) return fail("invalid TARGET_HASH");
        } else if (key == "XREF_FILE") {
            if (val.size() > 1024) return fail("XREF_FILE too long");
            staged.xrefFile.assign(val);
        } else if (key == "STRUCT_FILE") {
            if (val.size() > 1024) return fail("STRUCT_FILE too long");
            staged.structFile.assign(val);
        } else if (key == "STRUCT_LIB") {
            if (staged.structLib.size() >= kMaxProjectRefs || val.size() > 1024) return fail("STRUCT_LIB budget exceeded");
            staged.structLib.emplace_back(val);
        } else if (key == "TRAINER_FILE") {
            if (val.size() > 1024) return fail("TRAINER_FILE too long");
            staged.trainerFile.assign(val);
        } else if (key == "SNAPSHOT_REF") {
            if (staged.snapshots.size() >= kMaxProjectRefs || val.size() > 260) return fail("SNAPSHOT_REF budget exceeded");
            staged.snapshots.emplace_back(val);
        } else if (key == "TRACE_FILE") {
            if (staged.traceFiles.size() >= kMaxProjectRefs || val.size() > 1024) return fail("TRACE_FILE budget exceeded");
            staged.traceFiles.emplace_back(val);
        } else if (key == "SYMBOL_FILE") {
            if (staged.symbolFiles.size() >= kMaxProjectRefs || val.size() > 1024) return fail("SYMBOL_FILE budget exceeded");
            staged.symbolFiles.emplace_back(val);
        } else if (key == "DISASM_ADDR") {
            if (val.size() > 260) return fail("DISASM_ADDR too long");
            staged.disasmLocation.assign(val);
        } else if (key == "WATCH") {
            if (staged.watches.size() >= kMaxProjectWatches) return fail("WATCH budget exceeded");
            size_t p1 = val.find('|');
            if (p1 == std::string_view::npos) return fail("malformed WATCH entry");
            size_t p2 = val.find('|', p1 + 1);
            if (p2 == std::string_view::npos) return fail("malformed WATCH entry");
            size_t p3 = val.find('|', p2 + 1);
            if (p3 == std::string_view::npos) return fail("malformed WATCH entry");
            std::string_view kind = val.substr(0, p1);
            std::string_view loc  = val.substr(p1 + 1, p2 - p1 - 1);
            std::string_view typS = val.substr(p2 + 1, p3 - p2 - 1);
            std::string_view lbl  = val.substr(p3 + 1);
            uint32_t typ = 0;
            if (!parse_u32_hex_or_dec(typS, typ) || typ > 5) return fail("invalid WATCH type");
            ProjectWatchEntry w;
            w.type = (int)typ;
            w.label.assign(lbl.substr(0, 64));
            if (kind == "STALE") {
                uint64_t absA = 0;
                if (!parse_hex64(loc, absA)) return fail("invalid STALE WATCH address");
                w.stale = true;
                w.staleAbsAddr = (uintptr_t)absA;
            } else if (kind == "MOD") {
                size_t plus = loc.rfind('+');
                if (plus == std::string_view::npos || plus == 0) return fail("invalid MOD WATCH location");
                uint64_t rva = 0;
                if (!parse_hex64(loc.substr(plus + 1), rva)) return fail("invalid MOD WATCH RVA");
                w.module.assign(loc.substr(0, plus));
                w.rva = rva;
                w.stale = false;
            } else {
                return fail("unknown WATCH entry kind");
            }
            staged.watches.push_back(std::move(w));
        } else if (key == "AUTOASM_NAME") {
            if (val.size() > 128) return fail("AUTOASM_NAME too long");
            staged.autoAsmName.assign(val);
        } else if (key == "AUTOASM_CODE") {
            if (!unescape_inline(val, kMaxProjectEditorBytes, staged.autoAsmCode, error)) return false;
        } else if (key == "LUA_CODE") {
            if (!unescape_inline(val, kMaxProjectEditorBytes, staged.luaCode, error)) return false;
        } else if (key == "NOTE") {
            if (!unescape_inline(val, kMaxProjectNoteBytes, staged.note, error)) return false;
        } else if (key == "THEME") {
            staged.theme = theme_from_slug(val);
            staged.hasTheme = true;
        } else {
            return fail("unknown key in HXPROJ1 project file");
        }
    }

    if (!sawHeader) return fail("missing HXPROJ1 header");
    out = std::move(staged);
    return true;
}

void sanitize_project_cheats(std::vector<Cheat>& cheats, std::vector<Cheat>& watches) noexcept {
    auto clean_list = [](std::vector<Cheat>& list) {
        reset_code_cheat_state(list);
        for (auto& c : list) {
            c.freeze = false;
            c.rtApplied = false;
            c.rtRecoveryPending = false;
            c.rtLuaOn = false;
            c.rtLuaPending = false;
            c.rtAddr = 0;
        }
    };
    clean_list(cheats);
    clean_list(watches);
}

bool project_build_matches(const ProjectIdentity& saved, const ProjectIdentity& live,
                           std::string* noticeOut) {
    if (noticeOut) noticeOut->clear();
    if (saved.timeDateStamp == 0 && saved.sizeOfImage == 0 && saved.exeHash == 0) return true;
    std::vector<std::string> diffs;
    if (saved.timeDateStamp && live.timeDateStamp && saved.timeDateStamp != live.timeDateStamp)
        diffs.push_back("PE timestamp changed");
    if (saved.sizeOfImage && live.sizeOfImage && saved.sizeOfImage != live.sizeOfImage)
        diffs.push_back("SizeOfImage changed");
    if (saved.checkSum && live.checkSum && saved.checkSum != live.checkSum)
        diffs.push_back("PE CheckSum changed");
    if (saved.exeHash && live.exeHash && saved.exeHash != live.exeHash)
        diffs.push_back("binary hash changed");
    if (diffs.empty()) return true;
    if (noticeOut) {
        *noticeOut = "target build changed (";
        for (size_t i = 0; i < diffs.size(); ++i) {
            if (i) *noticeOut += ", ";
            *noticeOut += diffs[i];
        }
        *noticeOut += ") - annotations may be stale";
    }
    return false;
}

std::wstring project_dir_of(const std::wstring& filePath) {
    size_t slash = filePath.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return {};
    return filePath.substr(0, slash + 1);
}

std::wstring make_project_rel_path(const std::wstring& projectDir, const std::wstring& targetPath) {
    if (projectDir.empty() || targetPath.empty()) return targetPath;
    if (targetPath.size() > projectDir.size() &&
        ieq_wide(targetPath.substr(0, projectDir.size()), projectDir)) {
        return targetPath.substr(projectDir.size());
    }
    return targetPath;
}

std::wstring resolve_project_ref_path(const std::wstring& projectDir, const std::wstring& stored) {
    if (stored.empty()) return {};
    const bool absolute = (stored.size() >= 3 && stored[1] == L':' && (stored[2] == L'\\' || stored[2] == L'/')) ||
                          (stored.size() >= 2 && stored[0] == L'\\' && stored[1] == L'\\');
    if (absolute || projectDir.empty()) return stored;
    return projectDir + stored;
}

} // namespace hx
