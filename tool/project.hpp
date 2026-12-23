// project.hpp — .hxproj session workspace manifest (ADR-051).
//
// HXPROJ1 is a bounded (<= 1 MiB), LF-only, line-oriented workspace manifest
// that references per-tab canonical files (.hxx, struct .hxs, .hexforge,
// snapshots, traces, symbols) by type-tagged relative path and inlines only
// state that has no standalone persistence (editor buffers, module+RVA disasm
// position, module+RVA watch entries, user note, and theme slug).
//
// Pure model: no ImGui dependency, staged parse + atomic commit, and hard
// sanitization guaranteeing no cheat/watch is ever auto-enabled on load.
#pragma once

#include "theme_id.hpp"
#include "trainer.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace hx {

inline constexpr size_t kMaxProjectFileBytes   = 1u << 20;   // 1 MiB manifest cap
inline constexpr size_t kMaxProjectEditorBytes = 256u << 10; // 256 KiB per inline editor buffer
inline constexpr size_t kMaxProjectNoteBytes   = 16u << 10;  // 16 KiB user note cap
inline constexpr size_t kMaxProjectWatches     = 256;
inline constexpr size_t kMaxProjectRefs        = 64;

struct ProjectIdentity {
    std::string exeName;      // canonical bare exe name (e.g. "re3.exe", never "[PE]")
    std::string fullPath;     // full path on disk when known
    uint32_t timeDateStamp = 0;
    uint32_t sizeOfImage   = 0;
    uint32_t checkSum      = 0;
    uint64_t exeHash       = 0; // FNV-1a 64-bit hash when available
};

struct ProjectWatchEntry {
    std::string module;       // empty if unresolved/stale absolute address
    uint64_t rva = 0;
    uintptr_t staleAbsAddr = 0;
    int type = 2;             // ScanType index (0..5)
    std::string label;
    bool stale = false;       // true when saved from an absolute address outside any module
};

struct ProjectDoc {
    ProjectIdentity target;

    // Type-tagged relative paths (relative to the .hxproj directory).
    std::string xrefFile;                // canonical .hxx annotations file
    std::string structFile;              // active struct layout .hxs file
    std::vector<std::string> structLib;  // additional referenced struct .hxs files
    std::string trainerFile;             // .hexforge trainer document
    std::vector<std::string> snapshots;  // snapshot names/stems
    std::vector<std::string> traceFiles; // trace JSON paths
    std::vector<std::string> symbolFiles;// external .pdb/.map/.json symbol paths

    // Inline session state (no standalone persistence).
    std::string disasmLocation;          // "module.exe+0xRVA" (empty if outside any module)
    std::vector<ProjectWatchEntry> watches;
    std::string autoAsmName;
    std::string autoAsmCode;
    std::string luaCode;
    std::string note;
    ThemeId theme = ThemeId::Obsidian;
    bool hasTheme = false;
};

// Serialize a ProjectDoc to canonical LF-only HXPROJ1 text.
// Returns empty string (and sets error) if any field violates bounds or contains NUL.
std::string serialize_project(const ProjectDoc& doc, std::string* error = nullptr);

// Staged, fail-closed parser for HXPROJ1 text.
// Leaves `out` untouched on any error (malformed header, unknown key, NUL byte,
// truncation, oversize > 1 MiB, or invalid watch/number).
bool parse_project(std::string_view text, ProjectDoc& out, std::string* error = nullptr);

// Hard invariant: every cheat and watch loaded via a project has freeze and all
// runtime-applied flags forced OFF. Never auto-enables anything.
void sanitize_project_cheats(std::vector<Cheat>& cheats, std::vector<Cheat>& watches) noexcept;

// Compare a saved project identity against the currently attached target's
// identity. Returns true if they match (or saved has no build stamp); returns
// false with a human-readable notice in `noticeOut` if the target build changed.
bool project_build_matches(const ProjectIdentity& saved, const ProjectIdentity& live,
                           std::string* noticeOut = nullptr);

// Compute a relative path from `projectDir` to `targetPath` when on the same
// volume/prefix; otherwise returns `targetPath` unchanged.
std::wstring make_project_rel_path(const std::wstring& projectDir, const std::wstring& targetPath);

// Resolve a stored path (relative to `projectDir` or absolute) to a full path.
std::wstring resolve_project_ref_path(const std::wstring& projectDir, const std::wstring& stored);

// Extract the directory portion (with trailing backslash) of a file path.
std::wstring project_dir_of(const std::wstring& filePath);

// Strip any UI status suffix (e.g. " [PE]") to obtain the canonical exe name.
std::string canonical_exe_name(std::string_view raw);

} // namespace hx
