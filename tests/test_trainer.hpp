#pragma once

#include <functional>
#include <string>

namespace hx { class Target; }

void test_trainer(hx::Target& target, const std::wstring& directory,
                  const std::function<void(bool, const std::string&)>& check);

// Phase E struct header generator gate (tests/test_struct_codegen.cpp).
void test_struct_codegen(const std::wstring& directory,
                         const std::function<void(bool, const std::string&)>& check);

// Phase E module+RVA annotation store (tests/test_xref_index.cpp).
void test_xref_index(const std::function<void(bool, const std::string&)>& check);

// Automation layer: signatures and recipe diagnosis (tests/test_signature.cpp).
void test_signature(const std::function<void(bool, const std::string&)>& check);
void test_recipe(const std::function<void(bool, const std::string&)>& check);

// Phase F: external .CT import (tests/test_ct_import.cpp).
void test_ct_import(const std::function<void(bool, const std::string&)>& check);

// Phase F: Lua editor text analysis (tests/test_lua_text.cpp).
void test_lua_text(const std::function<void(bool, const std::string&)>& check);

// Phase F: trainer window layout (tests/test_trainer_layout.cpp).
void test_trainer_layout(const std::function<void(bool, const std::string&)>& check);

// Phase F: Studio mod packaging (tests/test_mod_packager.cpp).
void test_mod_packager(const std::function<void(bool, const std::string&)>& check);

// Phase G: in-game overlay model (tests/test_overlay_model.cpp).
void test_overlay_model(const std::function<void(bool, const std::string&)>& check);

// Phase F: editable tree over imported .CT entries (tests/test_ct_tree.cpp).
void test_ct_tree(const std::function<void(bool, const std::string&)>& check);

// Phase F: hook target expression parser (tests/test_hook_expr.cpp).
void test_hook_expr(const std::function<void(bool, const std::string&)>& check);

// Phase D: monotonic time-scaling core (tests/test_timer_scale.cpp).
void test_timer_scale(const std::function<void(bool, const std::string&)>& check);

// v2.0.0: snapshot capture, semantic diff and persistence (tests/test_snapshot.cpp).
void test_snapshot(const std::wstring& directory, const std::function<void(bool, const std::string&)>& check);

// v2.0.0: cheat health + versioning (tests/test_cheat_health.cpp).
void test_cheat_health(const std::function<void(bool, const std::string&)>& check);

// v2.0.0: entity clustering from a seed (tests/test_cluster.cpp).
void test_cluster(const std::function<void(bool, const std::string&)>& check);

// v2.3.0: read-only static PE file Target mode (tests/test_pe_target.cpp).
void test_pe_target(const std::wstring& exeDir, const std::function<void(bool, const std::string&)>& check);

// v2.3.0: local PDB symbol loading via dbghelp (tests/test_symbols.cpp).
void test_symbols(const std::wstring& exeDir, const std::function<void(bool, const std::string&)>& check);

// v2.3.0: .pdata function boundaries & static call tree (tests/test_call_graph.cpp).
void test_call_graph(const std::wstring& exeDir, const std::function<void(bool, const std::string&)>& check);

// v2.3.0: Trace Diff, Struct Diff, and Lua Hook Codegen (tests/test_re_workflows.cpp).
void test_re_workflows(const std::function<void(bool, const std::string&)>& check);

// v2.4.0: .hxproj session workspace (tests/test_project.cpp).
void test_project(const std::function<void(bool, const std::string&)>& check);
