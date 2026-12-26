// ptrmap_io.cpp — HEXPTR1 (.ptrmap) text parser, serializer, and App load/save helpers.
// Extracted verbatim from tool/app.cpp in v2.7.0 Phase 1 cleanup.
#include "ptrmap_io.hpp"
#include "app_state.hpp"
#include "app_utils.hpp"
#include "app_worker.hpp"
#include "trainer.hpp"
#include "ui_struct.hpp"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <new>

namespace {

bool ptr_module_from_utf8(std::string_view text, std::wstring& out, std::string* error) {
    if (text.empty() || text.size() > kMaxPtrModuleBytes || text.front() == '#' ||
        text.find_first_of("|\r\n") != std::string_view::npos || text.find('\0') != std::string_view::npos)
        return input_error(error, "module name is empty, reserved, too long, or contains a delimiter");
    if (!decode_utf8(text, out)) return input_error(error, "module name is not complete valid UTF-8");
    return true;
}

} // namespace

// .ptrmap hops are uint64 bit patterns, not .hexforge signed-magnitude literals.
bool parse_ptrmap_text(std::string_view text, PtrMapText& out, std::string* error) {
    try {
        PtrMapText staged;
        bool header = false;
        bool ok = parse_text_rows(text, kMaxPtrMapText, kMaxPtrMapRows + 2, kMaxMapRowBytes,
            [&](std::string_view row) {
                if (row.empty()) return true;
                if (row == "HEXPTR1") {
                    if (header || !staged.chains.empty()) return input_error(error, "duplicate or misplaced HEXPTR1 header");
                    header = true;
                    return true;
                }
                if (row.front() == '#') {
                    if (row.substr(0, 8) == "#TARGET=") {
                        uint64_t value = 0;
                        if (!parse_hex_uint(row.substr(8), value) || value > UINTPTR_MAX)
                            return input_error(error, "invalid target address");
                        staged.target = (uintptr_t)value;
                        staged.hasTarget = true;
                    }
                    return true;
                }
                if (staged.chains.size() >= kMaxPtrMapRows) return input_error(error, "too many pointer chains");
                size_t p1 = row.find('|'), p2 = p1 == std::string_view::npos ? p1 : row.find('|', p1 + 1);
                if (p1 == std::string_view::npos || p2 == std::string_view::npos ||
                    row.find('|', p2 + 1) != std::string_view::npos)
                    return input_error(error, "expected module|RVA|hop,hop,...");
                hx::PtrChain chain;
                if (!ptr_module_from_utf8(row.substr(0, p1), chain.module, error)) return false;
                uint64_t rva = 0;
                if (!parse_hex_uint(row.substr(p1 + 1, p2 - p1 - 1), rva) || rva > SIZE_MAX)
                    return input_error(error, "invalid module RVA");
                chain.module_offset = (size_t)rva;
                std::string_view hops = row.substr(p2 + 1);
                size_t start = 0;
                for (;;) {
                    if (chain.offsets.size() >= 16) return input_error(error, "a pointer chain may have at most 16 hops");
                    size_t comma = hops.find(',', start);
                    uint64_t bits = 0;
                    if (!parse_hex_uint(hops.substr(start, comma == std::string_view::npos ? comma : comma - start), bits))
                        return input_error(error, "each pointer hop must be nonempty complete uint64 hexadecimal bits");
                    int64_t hop = 0;
                    memcpy(&hop, &bits, sizeof(hop));
                    chain.offsets.push_back(hop);
                    if (comma == std::string_view::npos) break;
                    start = comma + 1;
                }
                staged.chains.push_back(std::move(chain));
                return true;
            }, error);
        if (!ok) return false;
        if (!header && staged.chains.empty()) return input_error(error, "empty map requires an explicit HEXPTR1 header");
        out = std::move(staged);
        return true;
    } catch (const std::bad_alloc&) { return input_error(error, "not enough memory to parse the pointer map"); }
}

bool serialize_ptrmap_text(const std::vector<hx::PtrChain>& chains, uintptr_t target,
                           std::string& out, std::string* error) {
    if (chains.size() > kMaxPtrMapRows) return input_error(error, "too many pointer chains to save");
    try {
        char number[64];
        snprintf(number, sizeof(number), "HEXPTR1\n#TARGET=%llX\n", (unsigned long long)target);
        std::string staged = number;
        for (const auto& chain : chains) {
            if (chain.module.empty() || chain.module.size() > kMaxPtrModuleBytes ||
                chain.module.find(L'\0') != std::wstring::npos || chain.offsets.empty() || chain.offsets.size() > 16)
                return input_error(error, "invalid module name or hop count in the pointer map");
            int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, chain.module.data(),
                                           (int)chain.module.size(), nullptr, 0, nullptr, nullptr);
            if (count <= 0 || (size_t)count > kMaxPtrModuleBytes)
                return input_error(error, "module name is not valid UTF-16 or exceeds 4096 UTF-8 bytes");
            std::string row((size_t)count, 0);
            if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, chain.module.data(), (int)chain.module.size(),
                                    row.data(), count, nullptr, nullptr) != count)
                return input_error(error, "could not encode the module name");
            std::wstring checkedModule;
            if (!ptr_module_from_utf8(row, checkedModule, error)) return false;
            snprintf(number, sizeof(number), "|%llX|", (unsigned long long)chain.module_offset);
            row += number;
            for (size_t i = 0; i < chain.offsets.size(); ++i) {
                uint64_t bits = 0;
                memcpy(&bits, &chain.offsets[i], sizeof(bits));
                snprintf(number, sizeof(number), "%s%llX", i ? "," : "", (unsigned long long)bits);
                row += number;
            }
            if (row.size() > kMaxMapRowBytes || row.size() + 1 > kMaxPtrMapText - staged.size())
                return input_error(error, "serialized pointer map exceeds a text or physical-row budget");
            staged += row;
            staged += '\n';
        }
        PtrMapText checked;
        if (!parse_ptrmap_text(staged, checked, error)) return false;
        out.swap(staged);
        return true;
    } catch (const std::bad_alloc&) { return input_error(error, "not enough memory to serialize the pointer map"); }
}

bool load_ptrmap_text(App& app, std::string_view text, std::string* error) {
    std::string why;
    auto fail = [&] {
        app.addlog("pointer map load failed: " + why);
        return input_error(error, why);
    };
    if (app.ptrScanning.load()) { why = "a pointer scan is still running"; return fail(); }
    PtrMapText staged;
    if (!parse_ptrmap_text(text, staged, &why)) return fail();
    try {
        std::vector<uintptr_t> resolved;
        std::string status;
        prepare_ptr_cache(app.target, staged.chains, resolved, status);
        char address[32] = {};
        if (staged.hasTarget) snprintf(address, sizeof(address), "%llX", (unsigned long long)staged.target);
        app.ptrChains.swap(staged.chains);
        app.ptrResolved.swap(resolved);
        app.ptrStatus.swap(status);
        if (staged.hasTarget) {
            app.ptrScanTarget = staged.target;
            copy_ui_text(app.ptrAddr, address);
        }
        return true;
    } catch (const std::bad_alloc&) { why = "not enough memory to prepare the pointer cache"; return fail(); }
}

bool save_ptrmap(App& app, const std::string& path) {
    std::string text, error;
    if (!serialize_ptrmap_text(app.ptrChains, app.ptrScanTarget, text, &error) ||
        !hx::save_file(u2w(path), text, &error)) {
        app.addlog("pointer map save failed: " + error);
        return false;
    }
    return true;
}

bool load_ptrmap(App& app, const std::string& path) {
    std::string text, error;
    if (!hx::read_file(u2w(path), kMaxPtrMapText, text, &error)) {
        app.addlog("pointer map load failed: " + error);
        return false;
    }
    return load_ptrmap_text(app, text);
}
