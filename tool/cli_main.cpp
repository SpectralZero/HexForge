// cli_main.cpp — Headless read-only HexForge CLI (ADR-057; --mcp removed in v2.6.0).
// Strictly read-only: static PE inspection, Zydis disassembly, string/IAT
// extraction, C3 semantic AOB building/migration, and mmap HXSNAP01 diffing.
// Zero target writes; zero AI/MCP endpoints.
//
// Exit codes:
//   0 = success
//   1 = runtime / IO / parse / refusal error
//   2 = invalid usage or unknown command
#include "brand.hpp"
#include "pe_target.hpp"
#include "aob_migrator.hpp"
#include "snapshot.hpp"

#include <Zydis/Zydis.h>
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

std::wstring widen_utf8(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

std::string narrow_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::string json_escape(const std::string& s) {
    std::string o;
    o.reserve(s.size() + 8);
    for (unsigned char c : s) {
        if (c == '"') o += "\\\"";
        else if (c == '\\') o += "\\\\";
        else if (c == '\n') o += "\\n";
        else if (c == '\r') o += "\\r";
        else if (c == '\t') o += "\\t";
        else if (c >= 0x20 && c < 0x7F) o.push_back((char)c);
    }
    return o;
}

std::string to_lower_ascii(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

bool parse_hex_u64(const char* s, uint64_t& out) {
    if (!s || !*s) return false;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
    if (!*s) return false;
    char* end = nullptr;
    unsigned long long v = std::strtoull(s, &end, 16);
    if (!end || *end != '\0') return false;
    out = (uint64_t)v;
    return true;
}

bool parse_hex_bytes(const std::string& text, std::vector<uint8_t>& out) {
    out.clear();
    size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == ',')) ++i;
        if (i >= text.size()) break;
        if (i + 1 >= text.size()) return false;
        auto nib = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        int hi = nib(text[i]), lo = nib(text[i + 1]);
        if (hi < 0 || lo < 0) return false;
        out.push_back((uint8_t)((hi << 4) | lo));
        i += 2;
        if (out.size() > 64) return false;
    }
    return !out.empty();
}

int cmd_pe_info(const std::string& pathUtf8) {
    hx::PeImageInfo pe;
    std::string err;
    if (!hx::load_pe_image(widen_utf8(pathUtf8), pe, &err)) {
        std::printf("{\"ok\":false,\"error\":\"%s\"}\n", json_escape(err).c_str());
        return 1;
    }
    std::printf("{\"ok\":true,\"name\":\"%s\",\"is64\":%s,\"imageBase\":\"0x%llX\","
                "\"sizeOfImage\":%u,\"entryPoint\":\"0x%llX\",\"sections\":%zu,"
                "\"signed\":%s,\"dotnet\":%s}\n",
                json_escape(narrow_utf8(pe.name)).c_str(),
                pe.is64 ? "true" : "false",
                (unsigned long long)pe.imageBase,
                (unsigned)pe.sizeOfImage,
                (unsigned long long)(pe.imageBase + pe.entryPointRva),
                pe.sections.size(),
                pe.hasAuthenticode ? "true" : "false",
                pe.isClr ? "true" : "false");
    return 0;
}

int cmd_disasm(const std::string& pathUtf8, uint64_t rva, int count) {
    if (count < 1) count = 1;
    if (count > 256) count = 256;
    hx::PeImageInfo pe;
    std::string err;
    if (!hx::load_pe_image(widen_utf8(pathUtf8), pe, &err)) {
        std::printf("{\"ok\":false,\"error\":\"%s\"}\n", json_escape(err).c_str());
        return 1;
    }
    if (rva >= pe.virtualImage.size()) {
        std::printf("{\"ok\":false,\"error\":\"RVA 0x%llX out of image bounds (0x%zX)\"}\n",
                    (unsigned long long)rva, pe.virtualImage.size());
        return 1;
    }

    ZydisDecoder dec;
    ZydisDecoderInit(&dec,
                     pe.is64 ? ZYDIS_MACHINE_MODE_LONG_64 : ZYDIS_MACHINE_MODE_LEGACY_32,
                     pe.is64 ? ZYDIS_STACK_WIDTH_64 : ZYDIS_STACK_WIDTH_32);
    ZydisFormatter fmt;
    ZydisFormatterInit(&fmt, ZYDIS_FORMATTER_STYLE_INTEL);

    std::printf("{\"ok\":true,\"is64\":%s,\"items\":[", pe.is64 ? "true" : "false");
    size_t off = (size_t)rva;
    int emitted = 0;
    while (emitted < count && off < pe.virtualImage.size()) {
        ZydisDecodedInstruction ins;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        const size_t avail = pe.virtualImage.size() - off;
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, pe.virtualImage.data() + off, avail, &ins, ops))) {
            break;
        }
        char text[128] = {};
        ZydisFormatterFormatInstruction(&fmt, &ins, ops, ins.operand_count_visible,
                                        text, sizeof(text), pe.imageBase + off, nullptr);
        std::string hexBytes;
        for (uint8_t b = 0; b < ins.length; ++b) {
            char hb[4];
            std::snprintf(hb, sizeof(hb), "%s%02X", b ? " " : "", pe.virtualImage[off + b]);
            hexBytes += hb;
        }
        std::printf("%s{\"addr\":\"0x%llX\",\"rva\":\"0x%zX\",\"bytes\":\"%s\",\"text\":\"%s\"}",
                    emitted ? "," : "",
                    (unsigned long long)(pe.imageBase + off), off,
                    hexBytes.c_str(), json_escape(text).c_str());
        off += ins.length;
        ++emitted;
    }
    std::printf("]}\n");
    return 0;
}

int cmd_strings(const std::string& pathUtf8, const std::string& filter) {
    hx::PeImageInfo pe;
    std::string err;
    if (!hx::load_pe_image(widen_utf8(pathUtf8), pe, &err)) {
        std::printf("{\"ok\":false,\"error\":\"%s\"}\n", json_escape(err).c_str());
        return 1;
    }
    const std::string fLow = to_lower_ascii(filter);
    constexpr size_t kCap = 500;
    struct StrItem { uint32_t rva; uint64_t va; std::string text; };
    std::vector<StrItem> out;
    out.reserve(128);
    size_t totalMatched = 0;

    for (const auto& sec : pe.sections) {
        if (sec.characteristics & IMAGE_SCN_MEM_EXECUTE) continue;
        if (sec.virtualAddress >= pe.virtualImage.size()) continue;
        const size_t start = sec.virtualAddress;
        const size_t end = std::min(pe.virtualImage.size(), start + (size_t)sec.virtualSize);
        size_t i = start;
        while (i < end) {
            size_t runStart = i;
            while (i < end && pe.virtualImage[i] >= 0x20 && pe.virtualImage[i] <= 0x7E) ++i;
            size_t len = i - runStart;
            if (len >= 4) {
                std::string s(reinterpret_cast<const char*>(pe.virtualImage.data() + runStart),
                              std::min<size_t>(len, 160));
                if (fLow.empty() || to_lower_ascii(s).find(fLow) != std::string::npos) {
                    ++totalMatched;
                    if (out.size() < kCap) {
                        out.push_back({(uint32_t)runStart, pe.imageBase + runStart, std::move(s)});
                    }
                }
            }
            ++i;
        }
    }

    std::printf("{\"ok\":true,\"total\":%zu,\"shown\":%zu,\"items\":[", totalMatched, out.size());
    for (size_t i = 0; i < out.size(); ++i) {
        std::printf("%s{\"rva\":\"0x%X\",\"va\":\"0x%llX\",\"text\":\"%s\"}",
                    i ? "," : "", out[i].rva, (unsigned long long)out[i].va,
                    json_escape(out[i].text).c_str());
    }
    std::printf("]}\n");
    return 0;
}

int cmd_imports(const std::string& pathUtf8, const std::string& filter) {
    hx::PeImageInfo pe;
    std::string err;
    if (!hx::load_pe_image(widen_utf8(pathUtf8), pe, &err)) {
        std::printf("{\"ok\":false,\"error\":\"%s\"}\n", json_escape(err).c_str());
        return 1;
    }
    const auto& img = pe.virtualImage;
    if (img.size() < sizeof(IMAGE_DOS_HEADER)) {
        std::printf("{\"ok\":false,\"error\":\"image too small\"}\n");
        return 1;
    }
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(img.data());
    if ((size_t)dos->e_lfanew + sizeof(IMAGE_NT_HEADERS32) > img.size()) {
        std::printf("{\"ok\":false,\"error\":\"invalid NT header offset\"}\n");
        return 1;
    }
    uint32_t impRva = 0, impSize = 0;
    if (pe.is64) {
        if ((size_t)dos->e_lfanew + sizeof(IMAGE_NT_HEADERS64) > img.size()) {
            std::printf("{\"ok\":false,\"error\":\"truncated PE64 header\"}\n");
            return 1;
        }
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(img.data() + dos->e_lfanew);
        if (nt->OptionalHeader.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_IMPORT) {
            impRva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
            impSize = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].Size;
        }
    } else {
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(img.data() + dos->e_lfanew);
        if (nt->OptionalHeader.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_IMPORT) {
            impRva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
            impSize = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].Size;
        }
    }

    auto read_cstr = [&](uint32_t rva) -> std::string {
        if (rva == 0 || rva >= img.size()) return {};
        size_t end = rva;
        while (end < img.size() && img[end] != 0 && (end - rva) < 256) ++end;
        return std::string(reinterpret_cast<const char*>(img.data() + rva), end - rva);
    };

    const std::string fLow = to_lower_ascii(filter);
    constexpr size_t kCap = 500;
    struct ImpItem { std::string dll; std::string name; uint32_t iatRva; };
    std::vector<ImpItem> out;
    size_t totalMatched = 0;

    if (impRva && impSize && impRva < img.size()) {
        size_t descOff = impRva;
        for (int d = 0; d < 2048 && descOff + sizeof(IMAGE_IMPORT_DESCRIPTOR) <= img.size(); ++d) {
            IMAGE_IMPORT_DESCRIPTOR desc{};
            std::memcpy(&desc, img.data() + descOff, sizeof(desc));
            descOff += sizeof(desc);
            if (!desc.Name && !desc.FirstThunk && !desc.OriginalFirstThunk) break;
            std::string dll = read_cstr(desc.Name);
            uint32_t ilt = desc.OriginalFirstThunk ? desc.OriginalFirstThunk : desc.FirstThunk;
            uint32_t iat = desc.FirstThunk;
            const size_t stride = pe.is64 ? 8 : 4;
            for (size_t idx = 0; idx < 4096; ++idx) {
                uint32_t entryOff = ilt + (uint32_t)(idx * stride);
                if (entryOff + stride > img.size()) break;
                uint64_t val = 0;
                std::memcpy(&val, img.data() + entryOff, stride);
                if (val == 0) break;
                std::string fn;
                const uint64_t ordFlag = pe.is64 ? IMAGE_ORDINAL_FLAG64 : IMAGE_ORDINAL_FLAG32;
                if (val & ordFlag) {
                    char ob[32];
                    std::snprintf(ob, sizeof(ob), "#%llu", (unsigned long long)(val & 0xFFFF));
                    fn = ob;
                } else {
                    uint32_t nameRva = (uint32_t)(val & 0xFFFFFFFFu) + 2;
                    fn = read_cstr(nameRva);
                }
                if (fLow.empty() ||
                    to_lower_ascii(dll).find(fLow) != std::string::npos ||
                    to_lower_ascii(fn).find(fLow) != std::string::npos) {
                    ++totalMatched;
                    if (out.size() < kCap) {
                        out.push_back({dll, fn, iat + (uint32_t)(idx * stride)});
                    }
                }
            }
        }
    }

    std::printf("{\"ok\":true,\"total\":%zu,\"shown\":%zu,\"items\":[", totalMatched, out.size());
    for (size_t i = 0; i < out.size(); ++i) {
        std::printf("%s{\"dll\":\"%s\",\"name\":\"%s\",\"iatRva\":\"0x%X\"}",
                    i ? "," : "",
                    json_escape(out[i].dll).c_str(),
                    json_escape(out[i].name).c_str(),
                    out[i].iatRva);
    }
    std::printf("]}\n");
    return 0;
}

int cmd_build_aob(const std::string& hexText, bool is32) {
    std::vector<uint8_t> bytes;
    if (!parse_hex_bytes(hexText, bytes)) {
        std::printf("{\"ok\":false,\"error\":\"invalid hex bytes (need 4..64 concrete hex bytes)\"}\n");
        return 1;
    }
    std::vector<uint8_t> pat, mask;
    std::string patText, err;
    if (!hx::build_semantic_aob(bytes, is32, pat, mask, patText, &err)) {
        std::printf("{\"ok\":false,\"error\":\"%s\"}\n", json_escape(err).c_str());
        return 1;
    }
    std::printf("{\"ok\":true,\"semanticPattern\":\"%s\"}\n", json_escape(patText).c_str());
    return 0;
}

int cmd_migrate_aob(const std::string& pathUtf8, const std::string& hexText) {
    std::vector<uint8_t> bytes;
    if (!parse_hex_bytes(hexText, bytes)) {
        std::printf("{\"ok\":false,\"error\":\"invalid hex bytes (need 4..64 concrete hex bytes)\"}\n");
        return 1;
    }
    hx::PeImageInfo pe;
    std::string err;
    if (!hx::load_pe_image(widen_utf8(pathUtf8), pe, &err)) {
        std::printf("{\"ok\":false,\"error\":\"%s\"}\n", json_escape(err).c_str());
        return 1;
    }
    if (pe.virtualImage.empty() || pe.virtualImage.size() > 128u * 1024u * 1024u) {
        std::printf("{\"ok\":false,\"error\":\"PE image exceeds 128 MiB CLI migration cap\"}\n");
        return 1;
    }
    auto res = hx::migrate_aob_in_buffer(bytes, pe.virtualImage.data(), pe.virtualImage.size(), !pe.is64);
    const char* st = res.status == hx::MigrateStatus::UniqueMatch ? "unique"
                   : res.status == hx::MigrateStatus::Ambiguous   ? "ambiguous"
                   : res.status == hx::MigrateStatus::NoMatch     ? "no_match" : "invalid";
    const bool ok = (res.status == hx::MigrateStatus::UniqueMatch);
    std::printf("{\"ok\":%s,\"status\":\"%s\",\"matchCount\":%zu,\"matchOffset\":\"0x%llX\","
                "\"semanticPattern\":\"%s\",\"reason\":\"%s\"}\n",
                ok ? "true" : "false", st, res.matchCount,
                (unsigned long long)res.matchOffset,
                json_escape(res.semanticPattern).c_str(),
                json_escape(res.reason).c_str());
    return ok ? 0 : 1;
}

int cmd_snapshot_diff(const std::string& olderUtf8, const std::string& newerUtf8, size_t limit) {
    if (limit < 1) limit = 1;
    if (limit > 500) limit = 500;
    std::vector<hx::SnapshotChange> changes;
    std::string err;
    if (!hx::diff_snapshot_files(widen_utf8(olderUtf8), widen_utf8(newerUtf8), changes, &err)) {
        std::printf("{\"ok\":false,\"error\":\"%s\"}\n", json_escape(err).c_str());
        return 1;
    }
    const size_t shown = std::min(changes.size(), limit);
    std::printf("{\"ok\":true,\"totalChanges\":%zu,\"shown\":%zu,\"items\":[",
                changes.size(), shown);
    for (size_t i = 0; i < shown; ++i) {
        const auto& c = changes[i];
        std::printf("%s{\"addr\":\"0x%llX\",\"length\":%u,\"group\":\"%s\",\"kind\":\"%s\"}",
                    i ? "," : "", (unsigned long long)c.addr,
                    (unsigned)c.length,
                    hx::snapshot_group_name(c.group),
                    hx::snapshot_value_kind_name(c.kind));
    }
    std::printf("]}\n");
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2 || std::strcmp(argv[1], "--help") == 0 || std::strcmp(argv[1], "-h") == 0) {
        std::printf("HexForge CLI v%s (pure read-only scriptable analysis, ADR-057)\n"
                    "Usage:\n"
                    "  hexforge_cli --version\n"
                    "  hexforge_cli pe-info <pe-path>\n"
                    "  hexforge_cli disasm <pe-path> <rva-hex> [count<=256]\n"
                    "  hexforge_cli strings <pe-path> [filter]\n"
                    "  hexforge_cli imports <pe-path> [filter]\n"
                    "  hexforge_cli build-aob <hex-bytes>\n"
                    "  hexforge_cli migrate-aob <pe-path> <hex-bytes>\n"
                    "  hexforge_cli snapshot-diff <older.hxsnap> <newer.hxsnap> [limit<=500]\n",
                    hx::kVersion);
        return 0;
    }
    if (std::strcmp(argv[1], "--version") == 0) {
        std::printf("HexForge CLI v%s\n", hx::kVersion);
        return 0;
    }
    if (std::strcmp(argv[1], "pe-info") == 0 && argc >= 3) {
        return cmd_pe_info(argv[2]);
    }
    if (std::strcmp(argv[1], "disasm") == 0 && argc >= 4) {
        uint64_t rva = 0;
        if (!parse_hex_u64(argv[3], rva)) {
            std::fprintf(stderr, "hexforge_cli: invalid hex RVA '%s'\n", argv[3]);
            return 2;
        }
        int count = (argc >= 5) ? std::atoi(argv[4]) : 16;
        return cmd_disasm(argv[2], rva, count);
    }
    if (std::strcmp(argv[1], "strings") == 0 && argc >= 3) {
        return cmd_strings(argv[2], argc >= 4 ? argv[3] : "");
    }
    if (std::strcmp(argv[1], "imports") == 0 && argc >= 3) {
        return cmd_imports(argv[2], argc >= 4 ? argv[3] : "");
    }
    if (std::strcmp(argv[1], "build-aob") == 0 && argc >= 3) {
        return cmd_build_aob(argv[2], false);
    }
    if (std::strcmp(argv[1], "migrate-aob") == 0 && argc >= 4) {
        return cmd_migrate_aob(argv[2], argv[3]);
    }
    if (std::strcmp(argv[1], "snapshot-diff") == 0 && argc >= 4) {
        size_t limit = (argc >= 5) ? (size_t)std::strtoul(argv[4], nullptr, 10) : 100;
        return cmd_snapshot_diff(argv[2], argv[3], limit);
    }
    std::fprintf(stderr, "hexforge_cli: unknown command or missing arguments (use --help)\n");
    return 2;
}
