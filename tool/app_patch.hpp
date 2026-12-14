// app_patch.hpp — code-patch, detour, address-resolution, and block-relocation
// logic extracted from app.cpp. UI tabs call these; nothing here draws.
#pragma once

#include "app_state.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

struct App;  // already defined in app_state.hpp

bool import_aa_editor(App& app, std::string_view source, std::string_view name,
                      std::string* error = nullptr);
bool replace_cheat_source(hx::Cheat& cheat, std::string_view source, std::string* error = nullptr);

void apply_patch(App& app, uintptr_t addr, const std::vector<uint8_t>& bytes,
                 const std::string& desc,
                 const std::vector<uint32_t>& boundaries = std::vector<uint32_t>{0});
void revert_patch(App& app, size_t idx);
bool install_auto_detour(App& app, uintptr_t site);

const hx::ModuleEntry* module_of(const App& app, uintptr_t address, uint32_t& rva);
uintptr_t resolve_addr_input(App& app, const char* raw, std::string* err);
std::string relocate_block(uintptr_t addr, const uint8_t* code, int len,
                           int& relocated, int& unsafe,
                           const std::vector<hx::ModuleEntry>* modules = nullptr);
