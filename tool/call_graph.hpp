// call_graph.hpp — Read-only x64 .pdata function boundaries & static call tree (ADR-041).
//
// Enumerates RUNTIME_FUNCTION entries from a PE32+ module's .pdata exception
// directory (works on both live targets and Static PE mode), walks function
// bodies with Zydis instruction boundaries (preventing false positives from
// 0xE8/0xE9 bytes inside immediates), and builds bounded, cycle-safe callers,
// callees, and 2-hop call trees.
//
// Limitation (documented in ADR-041): static rel32 analysis discovers direct
// E8 CALL and E9 tail-JMP edges only; indirect calls (call rax, call [rbx+off],
// FF 15 IAT thunks) are not resolved statically.
#pragma once

#include "backend.hpp"

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace hx {

inline constexpr size_t kMaxPdataFunctions = 262144;
inline constexpr size_t kMaxFunctionScanBytes = 1u << 20; // 1 MiB per function
inline constexpr int kMaxCallTreeDepth = 4;

struct FunctionEntry {
    uintptr_t begin = 0;
    uintptr_t end = 0;
    uint32_t beginRva = 0;
    uint32_t endRva = 0;
    uint32_t unwindRva = 0;
};

struct CallEdge {
    uintptr_t callSite = 0;
    uintptr_t callerBegin = 0;
    uintptr_t calleeBegin = 0;
    bool isTailCall = false;
};

struct CallTreeNode {
    uintptr_t funcBegin = 0;
    int depth = 0;
    bool recursive = false; // true when cycle/self-recursion detected
    std::vector<CallTreeNode> children;
};

// Enumerate sorted, validated x64 RUNTIME_FUNCTION entries for a module.
// Refuses 32-bit (PE32) or malformed modules cleanly.
bool enumerate_pdata_functions(const Target& target, uintptr_t moduleBase, size_t moduleSize,
                               std::vector<FunctionEntry>& out, std::string* error = nullptr);

// O(log N) lookup of the .pdata function containing `addr` (nullptr if none).
const FunctionEntry* find_containing_function(const std::vector<FunctionEntry>& funcs,
                                              uintptr_t addr) noexcept;

// Zydis instruction-boundary walk of `fn` returning direct rel32 callees that
// target a known .pdata function BeginAddress.
std::vector<CallEdge> find_callees(const Target& target, const std::vector<FunctionEntry>& funcs,
                                   const FunctionEntry& fn, size_t maxEdges = 256);

// Bounded read-only scan across `.pdata` functions for direct rel32 callers
// targeting `targetFuncBegin` (Zydis-verified at real instruction boundaries).
std::vector<CallEdge> find_callers(const Target& target, const std::vector<FunctionEntry>& funcs,
                                   uintptr_t targetFuncBegin, size_t maxEdges = 128,
                                   size_t maxFunctionsToScan = 16384);

// Build a cycle-safe call tree (default 2-hop) rooted at `rootFuncBegin`.
// Uses an explicit visited path set + depth cap so recursion terminates cleanly.
CallTreeNode build_call_tree(const Target& target, const std::vector<FunctionEntry>& funcs,
                             uintptr_t rootFuncBegin, int maxDepth = 2,
                             size_t maxChildrenPerNode = 24);

// ── String XREFs (ADR-047) ──────────────────────────────────────────────────
inline constexpr size_t kMaxModuleStrings = 65536;
inline constexpr size_t kMaxModuleStringScanBytes = 64u << 20; // 64 MiB read cap

struct ModuleStringEntry {
    uintptr_t addr = 0;
    uint32_t rva = 0;
    bool isUtf16 = false;
    std::string text;
};

struct StringXref {
    uintptr_t site = 0;
    uintptr_t funcBegin = 0; // containing .pdata function, or 0 if outside .pdata
    std::string disasm;
};

// Enumerate printable ASCII/UTF-8 and UTF-16LE strings from readable non-code
// PE sections of a module (works in both live-target and Static PE modes).
bool enumerate_module_strings(const Target& target, uintptr_t moduleBase, size_t moduleSize,
                              std::vector<ModuleStringEntry>& out, size_t minLen = 4,
                              size_t maxStrings = kMaxModuleStrings, std::string* error = nullptr,
                              const std::atomic<bool>* cancel = nullptr);

// Find x64 RIP-relative code references (e.g. LEA reg, [rip+disp32]) landing
// on `stringAddr` by walking module .pdata functions (or executable sections
// if .pdata is absent) at verified Zydis instruction boundaries.
std::vector<StringXref> find_string_xrefs(const Target& target, uintptr_t moduleBase, size_t moduleSize,
                                          uintptr_t stringAddr, const std::vector<FunctionEntry>* pdataFuncs = nullptr,
                                          size_t maxRefs = 128, const std::atomic<bool>* cancel = nullptr);

// ── PE Import Table (IAT) (ADR-048) ─────────────────────────────────────────
inline constexpr size_t kMaxModuleImports = 32768;

struct ImportEntry {
    std::string dll;
    std::string function;
    uint32_t iatSlotRva = 0;
    uintptr_t iatSlotAddr = 0;
    uintptr_t resolvedAddr = 0; // live IAT slot value (0 in Static PE mode)
    uint16_t ordinal = 0;
    bool byOrdinal = false;
};

// Enumerate IMAGE_DIRECTORY_ENTRY_IMPORT descriptors and IAT slot RVAs for a
// PE32 or PE32+ module (works identically in live-target and Static PE modes).
bool enumerate_module_imports(const Target& target, uintptr_t moduleBase, size_t moduleSize,
                              std::vector<ImportEntry>& out, size_t maxImports = kMaxModuleImports,
                              std::string* error = nullptr);

// ── FF 15 / FF 25 Indirect-Call XREFs (ADR-049) ─────────────────────────────
// Scan module .pdata functions (or executable sections if .pdata is absent) at
// verified Zydis instruction boundaries for `CALL/JMP qword ptr [rip+disp32]`
// (FF 15 / FF 25) targeting `iatSlotAddr`.
std::vector<StringXref> find_indirect_callers(const Target& target, uintptr_t moduleBase, size_t moduleSize,
                                              uintptr_t iatSlotAddr, const std::vector<FunctionEntry>* pdataFuncs = nullptr,
                                              size_t maxRefs = 128, const std::atomic<bool>* cancel = nullptr);

} // namespace hx
