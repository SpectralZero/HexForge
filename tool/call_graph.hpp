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

} // namespace hx
