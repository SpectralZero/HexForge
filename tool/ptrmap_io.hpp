// ptrmap_io.hpp — HEXPTR1 (.ptrmap) text parser, serializer, and App load/save helpers.
// Extracted from tool/app.cpp in v2.7.0 Phase 1 cleanup.
#pragma once

#include "backend.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

struct App;

inline constexpr size_t kMaxPtrMapText = 128u << 20;
inline constexpr size_t kMaxPtrMapRows = 100000;
inline constexpr size_t kMaxPtrModuleBytes = 4096;

struct PtrMapText {
    std::vector<hx::PtrChain> chains;
    uintptr_t target = 0;
    bool hasTarget = false;
};

void prepare_ptr_cache(const hx::Target& target, const std::vector<hx::PtrChain>& chains,
                       std::vector<uintptr_t>& resolved, std::string& status);
bool parse_ptrmap_text(std::string_view text, PtrMapText& out, std::string* error = nullptr);
bool serialize_ptrmap_text(const std::vector<hx::PtrChain>& chains, uintptr_t target,
                           std::string& out, std::string* error = nullptr);
bool load_ptrmap_text(App& app, std::string_view text, std::string* error = nullptr);
bool save_ptrmap(App& app, const std::string& path);
bool load_ptrmap(App& app, const std::string& path);
