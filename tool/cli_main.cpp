// cli_main.cpp — Headless HexForge CLI & opt-in read-only MCP server (ADR-057).
// Strictly read-only: exposes static PE inspection and C3 Zydis-semantic AOB
// analysis over CLI or stdio JSON-RPC 2.0 MCP. Zero target writes.
#include "brand.hpp"
#include "pe_target.hpp"
#include "aob_migrator.hpp"

#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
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
        else if (c >= 0x20) o.push_back((char)c);
    }
    return o;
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

std::string do_pe_info_json(const std::string& pathUtf8) {
    hx::PeImageInfo pe;
    std::string err;
    if (!hx::load_pe_image(widen_utf8(pathUtf8), pe, &err)) {
        return "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}";
    }
    char buf[512];
    std::snprintf(buf, sizeof(buf),
                  "{\"ok\":true,\"name\":\"%s\",\"is64\":%s,\"imageBase\":\"0x%llX\","
                  "\"sizeOfImage\":%u,\"entryPoint\":\"0x%llX\",\"sections\":%zu,"
                  "\"signed\":%s,\"dotnet\":%s}",
                  json_escape(narrow_utf8(pe.name)).c_str(),
                  pe.is64 ? "true" : "false",
                  (unsigned long long)pe.imageBase,
                  (unsigned)pe.sizeOfImage,
                  (unsigned long long)(pe.imageBase + pe.entryPointRva),
                  pe.sections.size(),
                  pe.hasAuthenticode ? "true" : "false",
                  pe.isClr ? "true" : "false");
    return std::string(buf);
}

std::string do_build_semantic_aob_json(const std::string& hexText, bool is32) {
    std::vector<uint8_t> bytes;
    if (!parse_hex_bytes(hexText, bytes))
        return "{\"ok\":false,\"error\":\"invalid hex bytes (need 4..64 concrete hex bytes)\"}";
    std::vector<uint8_t> pat, mask;
    std::string patText, err;
    if (!hx::build_semantic_aob(bytes, is32, pat, mask, patText, &err))
        return "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}";
    return "{\"ok\":true,\"semanticPattern\":\"" + json_escape(patText) + "\"}";
}

std::string do_migrate_aob_json(const std::string& pathUtf8, const std::string& hexText) {
    std::vector<uint8_t> bytes;
    if (!parse_hex_bytes(hexText, bytes))
        return "{\"ok\":false,\"error\":\"invalid hex bytes (need 4..64 concrete hex bytes)\"}";
    hx::PeImageInfo pe;
    std::string err;
    if (!hx::load_pe_image(widen_utf8(pathUtf8), pe, &err))
        return "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}";
    if (pe.virtualImage.empty() || pe.virtualImage.size() > 128u * 1024u * 1024u)
        return "{\"ok\":false,\"error\":\"PE image exceeds 128 MiB CLI migration cap\"}";
    auto res = hx::migrate_aob_in_buffer(bytes, pe.virtualImage.data(), pe.virtualImage.size(), !pe.is64);
    const char* st = res.status == hx::MigrateStatus::UniqueMatch ? "unique"
                   : res.status == hx::MigrateStatus::Ambiguous   ? "ambiguous"
                   : res.status == hx::MigrateStatus::NoMatch     ? "no_match" : "invalid";
    char buf[512];
    std::snprintf(buf, sizeof(buf),
                  "{\"ok\":%s,\"status\":\"%s\",\"matchCount\":%zu,\"matchOffset\":\"0x%llX\","
                  "\"semanticPattern\":\"%s\",\"reason\":\"%s\"}",
                  res.status == hx::MigrateStatus::UniqueMatch ? "true" : "false",
                  st, res.matchCount, (unsigned long long)res.matchOffset,
                  json_escape(res.semanticPattern).c_str(),
                  json_escape(res.reason).c_str());
    return std::string(buf);
}

bool json_str_field(const std::string& json, const char* key, std::string& out) {
    std::string needle = std::string("\"") + key + "\"";
    size_t p = json.find(needle);
    if (p == std::string::npos) return false;
    p = json.find(':', p + needle.size());
    if (p == std::string::npos) return false;
    p = json.find('"', p + 1);
    if (p == std::string::npos) return false;
    ++p;
    std::string v;
    while (p < json.size() && json[p] != '"' && v.size() < 4096) {
        if (json[p] == '\\' && p + 1 < json.size()) {
            ++p;
            v.push_back(json[p]);
        } else {
            v.push_back(json[p]);
        }
        ++p;
    }
    if (p < json.size() && json[p] == '"') { out = std::move(v); return true; }
    return false;
}

std::string json_id_raw(const std::string& json) {
    size_t p = json.find("\"id\"");
    if (p == std::string::npos) return "null";
    p = json.find(':', p + 4);
    if (p == std::string::npos) return "null";
    ++p;
    while (p < json.size() && (json[p] == ' ' || json[p] == '\t')) ++p;
    if (p >= json.size()) return "null";
    if (json[p] == '"') {
        size_t e = json.find('"', p + 1);
        return e == std::string::npos ? "null" : json.substr(p, e - p + 1);
    }
    size_t e = p;
    while (e < json.size() && (std::isdigit((unsigned char)json[e]) || json[e] == '-')) ++e;
    return e > p ? json.substr(p, e - p) : "null";
}

int run_mcp_stdio() {
    std::string line;
    while (std::getline(std::cin, line)) {
        if (line.size() > 65536) {
            std::cout << "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32600,\"message\":\"request exceeds 64 KiB cap\"}}\n" << std::flush;
            continue;
        }
        if (line.empty()) continue;
        std::string method;
        if (!json_str_field(line, "method", method)) continue;
        std::string id = json_id_raw(line);

        if (method == "initialize") {
            std::cout << "{\"jsonrpc\":\"2.0\",\"id\":" << id
                      << ",\"result\":{\"protocolVersion\":\"2024-11-05\","
                         "\"capabilities\":{\"tools\":{}},"
                         "\"serverInfo\":{\"name\":\"hexforge-mcp\",\"version\":\"" << hx::kVersion << "\"}}}\n"
                      << std::flush;
        } else if (method == "notifications/initialized") {
            // Notification: no response.
        } else if (method == "tools/list") {
            std::cout << "{\"jsonrpc\":\"2.0\",\"id\":" << id
                      << ",\"result\":{\"tools\":["
                         "{\"name\":\"pe_info\",\"description\":\"Read-only static PE32/PE32+ metadata inspection\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},\"required\":[\"path\"]}},"
                         "{\"name\":\"build_semantic_aob\",\"description\":\"Decode x64 instruction bytes with Zydis and wildcard volatile displacements/branches\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"bytes\":{\"type\":\"string\"}},\"required\":[\"bytes\"]}},"
                         "{\"name\":\"migrate_aob\",\"description\":\"C3 Zydis-semantic AOB migration against a PE binary (unique match only, read-only)\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"bytes\":{\"type\":\"string\"}},\"required\":[\"path\",\"bytes\"]}}"
                         "]}}\n"
                      << std::flush;
        } else if (method == "tools/call") {
            std::string toolName;
            if (!json_str_field(line, "name", toolName)) {
                std::cout << "{\"jsonrpc\":\"2.0\",\"id\":" << id
                          << ",\"error\":{\"code\":-32602,\"message\":\"missing tool name\"}}\n" << std::flush;
                continue;
            }
            std::string payload;
            if (toolName == "pe_info") {
                std::string path;
                if (!json_str_field(line, "path", path)) payload = "{\"ok\":false,\"error\":\"missing path\"}";
                else payload = do_pe_info_json(path);
            } else if (toolName == "build_semantic_aob") {
                std::string bytes;
                if (!json_str_field(line, "bytes", bytes)) payload = "{\"ok\":false,\"error\":\"missing bytes\"}";
                else payload = do_build_semantic_aob_json(bytes, false);
            } else if (toolName == "migrate_aob") {
                std::string path, bytes;
                if (!json_str_field(line, "path", path) || !json_str_field(line, "bytes", bytes))
                    payload = "{\"ok\":false,\"error\":\"missing path or bytes\"}";
                else payload = do_migrate_aob_json(path, bytes);
            } else {
                std::cout << "{\"jsonrpc\":\"2.0\",\"id\":" << id
                          << ",\"error\":{\"code\":-32601,\"message\":\"unknown read-only tool\"}}\n" << std::flush;
                continue;
            }
            std::cout << "{\"jsonrpc\":\"2.0\",\"id\":" << id
                      << ",\"result\":{\"content\":[{\"type\":\"text\",\"text\":\""
                      << json_escape(payload) << "\"}]}}\n" << std::flush;
        } else {
            std::cout << "{\"jsonrpc\":\"2.0\",\"id\":" << id
                      << ",\"error\":{\"code\":-32601,\"message\":\"method not found\"}}\n" << std::flush;
        }
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2 || std::strcmp(argv[1], "--help") == 0 || std::strcmp(argv[1], "-h") == 0) {
        std::printf("HexForge CLI v%s (read-only analysis & MCP server, ADR-057)\n"
                    "Usage:\n"
                    "  hexforge_cli --version\n"
                    "  hexforge_cli pe-info <path>\n"
                    "  hexforge_cli build-aob <hex-bytes>\n"
                    "  hexforge_cli migrate-aob <pe-path> <hex-bytes>\n"
                    "  hexforge_cli --mcp   (stdio JSON-RPC 2.0 read-only MCP server)\n",
                    hx::kVersion);
        return 0;
    }
    if (std::strcmp(argv[1], "--version") == 0) {
        std::printf("HexForge CLI v%s\n", hx::kVersion);
        return 0;
    }
    if (std::strcmp(argv[1], "--mcp") == 0) {
        return run_mcp_stdio();
    }
    if (std::strcmp(argv[1], "pe-info") == 0 && argc >= 3) {
        std::puts(do_pe_info_json(argv[2]).c_str());
        return 0;
    }
    if (std::strcmp(argv[1], "build-aob") == 0 && argc >= 3) {
        std::puts(do_build_semantic_aob_json(argv[2], false).c_str());
        return 0;
    }
    if (std::strcmp(argv[1], "migrate-aob") == 0 && argc >= 4) {
        std::puts(do_migrate_aob_json(argv[2], argv[3]).c_str());
        return 0;
    }
    std::fprintf(stderr, "hexforge_cli: unknown command or missing arguments (use --help)\n");
    return 2;
}
