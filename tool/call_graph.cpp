// call_graph.cpp — Read-only x64 .pdata function boundaries & static call tree (ADR-041).
#include "call_graph.hpp"

#include <Zydis/Zydis.h>

#include <algorithm>
#include <cstring>
#include <unordered_set>

namespace hx {

namespace {

bool is_function_begin(const std::vector<FunctionEntry>& funcs, uintptr_t addr) noexcept {
    auto it = std::lower_bound(funcs.begin(), funcs.end(), addr,
                               [](const FunctionEntry& f, uintptr_t a) { return f.begin < a; });
    return it != funcs.end() && it->begin == addr;
}

// Walk [fn.begin, fn.end) with Zydis so only genuine instruction-boundary E8
// CALL and E9 tail-call JMP instructions are considered (never 0xE8/0xE9 inside
// immediate operands or displacements).
void scan_function_edges(const uint8_t* code, size_t codeLen, const FunctionEntry& fn,
                         const std::vector<FunctionEntry>& funcs,
                         std::vector<CallEdge>& out, size_t maxEdges,
                         uintptr_t filterCallee /* 0 = all callees */) {
    ZydisDecoder dec;
    ZydisDecoderInit(&dec, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    size_t off = 0;
    while (off < codeLen && out.size() < maxEdges) {
        ZydisDecodedInstruction ins;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, code + off, codeLen - off, &ins, ops))) {
            ++off;
            continue;
        }
        const bool isCall = (ins.mnemonic == ZYDIS_MNEMONIC_CALL);
        const bool isJmp  = (ins.mnemonic == ZYDIS_MNEMONIC_JMP);
        if ((isCall || isJmp) && ins.operand_count_visible >= 1 &&
            ops[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE && ops[0].imm.is_relative) {
            ZyanU64 targetAddr = 0;
            const uintptr_t site = fn.begin + off;
            if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&ins, &ops[0], site, &targetAddr))) {
                const uintptr_t tgt = (uintptr_t)targetAddr;
                // For JMP, only treat as a tail-call if it leaves the current function.
                const bool outsideSelf = (tgt < fn.begin || tgt >= fn.end);
                if (isCall || outsideSelf) {
                    if (is_function_begin(funcs, tgt)) {
                        if (!filterCallee || tgt == filterCallee) {
                            out.push_back({site, fn.begin, tgt, isJmp});
                        }
                    }
                }
            }
        }
        off += ins.length ? ins.length : 1;
    }
}

void build_tree_rec(const Target& target, const std::vector<FunctionEntry>& funcs,
                    CallTreeNode& node, int maxDepth, size_t maxChildren,
                    std::unordered_set<uintptr_t>& activePath) {
    if (node.depth >= maxDepth) return;
    const FunctionEntry* fn = find_containing_function(funcs, node.funcBegin);
    if (!fn || fn->begin != node.funcBegin) return;

    auto edges = find_callees(target, funcs, *fn, maxChildren * 2);
    std::unordered_set<uintptr_t> seenChild;
    for (const auto& e : edges) {
        if (node.children.size() >= maxChildren) break;
        if (!seenChild.insert(e.calleeBegin).second) continue;
        CallTreeNode child;
        child.funcBegin = e.calleeBegin;
        child.depth = node.depth + 1;
        if (activePath.count(e.calleeBegin) != 0) {
            child.recursive = true;
            node.children.push_back(std::move(child));
            continue;
        }
        activePath.insert(e.calleeBegin);
        build_tree_rec(target, funcs, child, maxDepth, maxChildren, activePath);
        activePath.erase(e.calleeBegin);
        node.children.push_back(std::move(child));
    }
}

} // namespace

bool enumerate_pdata_functions(const Target& target, uintptr_t moduleBase, size_t moduleSize,
                               std::vector<FunctionEntry>& out, std::string* error) {
    out.clear();
    if (error) error->clear();
    if (!moduleBase || moduleSize < 0x1000) {
        if (error) *error = "invalid module base or size";
        return false;
    }

    uint8_t hdr[4096] = {};
    if (!target.read(moduleBase, hdr, sizeof(hdr))) {
        if (error) *error = "could not read module PE header";
        return false;
    }
    IMAGE_DOS_HEADER dos{};
    memcpy(&dos, hdr, sizeof(dos));
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0 ||
        (size_t)dos.e_lfanew + 4 + sizeof(IMAGE_FILE_HEADER) + sizeof(IMAGE_OPTIONAL_HEADER64) > sizeof(hdr)) {
        if (error) *error = "invalid or non-x64 PE header";
        return false;
    }
    const size_t ntOff = (size_t)dos.e_lfanew;
    DWORD sig = 0;
    memcpy(&sig, hdr + ntOff, 4);
    if (sig != IMAGE_NT_SIGNATURE) {
        if (error) *error = "missing PE signature";
        return false;
    }
    IMAGE_FILE_HEADER fh{};
    memcpy(&fh, hdr + ntOff + 4, sizeof(fh));
    WORD magic = 0;
    memcpy(&magic, hdr + ntOff + 4 + sizeof(fh), 2);
    if (magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        if (error) *error = ".pdata function table requires an x64 (PE32+) module";
        return false;
    }
    IMAGE_OPTIONAL_HEADER64 opt{};
    memcpy(&opt, hdr + ntOff + 4 + sizeof(fh), sizeof(opt));
    if (opt.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXCEPTION) {
        if (error) *error = "module has no exception (.pdata) directory";
        return false;
    }
    const auto& exc = opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (!exc.VirtualAddress || exc.Size < sizeof(RUNTIME_FUNCTION)) {
        if (error) *error = "module has an empty .pdata directory";
        return false;
    }
    if ((uint64_t)exc.VirtualAddress + exc.Size > moduleSize) {
        if (error) *error = ".pdata directory lies outside module bounds";
        return false;
    }

    const size_t rawCount = exc.Size / sizeof(RUNTIME_FUNCTION);
    const size_t count = (std::min)(rawCount, kMaxPdataFunctions);
    std::vector<RUNTIME_FUNCTION> raw(count);
    // Read in 256 KiB chunks so large .pdata tables succeed reliably.
    const size_t totalBytes = count * sizeof(RUNTIME_FUNCTION);
    uint8_t* dst = reinterpret_cast<uint8_t*>(raw.data());
    size_t done = 0;
    while (done < totalBytes) {
        const size_t chunk = (std::min)((size_t)(256u << 10), totalBytes - done);
        if (!target.read(moduleBase + exc.VirtualAddress + done, dst + done, chunk)) {
            if (error) *error = "could not read module .pdata table";
            return false;
        }
        done += chunk;
    }

    out.reserve(count);
    for (const auto& rf : raw) {
        if (rf.BeginAddress == 0 || rf.EndAddress <= rf.BeginAddress || rf.EndAddress > moduleSize)
            continue;
        FunctionEntry fe;
        fe.beginRva = rf.BeginAddress;
        fe.endRva = rf.EndAddress;
        fe.unwindRva = rf.UnwindData;
        fe.begin = moduleBase + rf.BeginAddress;
        fe.end = moduleBase + rf.EndAddress;
        out.push_back(fe);
    }

    std::sort(out.begin(), out.end(), [](const FunctionEntry& a, const FunctionEntry& b) {
        if (a.begin != b.begin) return a.begin < b.begin;
        return a.end > b.end;
    });
    // Deduplicate identical BeginAddress entries.
    out.erase(std::unique(out.begin(), out.end(), [](const FunctionEntry& a, const FunctionEntry& b) {
        return a.begin == b.begin;
    }), out.end());

    return !out.empty();
}

const FunctionEntry* find_containing_function(const std::vector<FunctionEntry>& funcs,
                                              uintptr_t addr) noexcept {
    if (funcs.empty() || !addr) return nullptr;
    auto it = std::upper_bound(funcs.begin(), funcs.end(), addr,
                               [](uintptr_t a, const FunctionEntry& f) { return a < f.begin; });
    if (it == funcs.begin()) return nullptr;
    --it;
    if (addr >= it->begin && addr < it->end) return &(*it);
    return nullptr;
}

std::vector<CallEdge> find_callees(const Target& target, const std::vector<FunctionEntry>& funcs,
                                   const FunctionEntry& fn, size_t maxEdges) {
    std::vector<CallEdge> out;
    if (fn.end <= fn.begin) return out;
    const size_t len = (std::min)((size_t)(fn.end - fn.begin), kMaxFunctionScanBytes);
    std::vector<uint8_t> code(len);
    if (!target.read(fn.begin, code.data(), len)) return out;
    scan_function_edges(code.data(), len, fn, funcs, out, maxEdges, 0);
    return out;
}

std::vector<CallEdge> find_callers(const Target& target, const std::vector<FunctionEntry>& funcs,
                                   uintptr_t targetFuncBegin, size_t maxEdges,
                                   size_t maxFunctionsToScan) {
    std::vector<CallEdge> out;
    if (!targetFuncBegin || funcs.empty()) return out;
    const size_t limit = (std::min)(funcs.size(), maxFunctionsToScan);
    std::vector<uint8_t> buf;
    for (size_t i = 0; i < limit && out.size() < maxEdges; ++i) {
        const auto& fn = funcs[i];
        if (fn.end <= fn.begin) continue;
        const size_t len = (std::min)((size_t)(fn.end - fn.begin), kMaxFunctionScanBytes);
        if (len < 5) continue;
        buf.resize(len);
        if (!target.read(fn.begin, buf.data(), len)) continue;
        // Quick prefilter: only invoke Zydis on this function if any 5-byte
        // E8/E9 rel32 candidate inside it lands on targetFuncBegin.
        bool candidate = false;
        for (size_t off = 0; off + 5 <= len; ++off) {
            if (buf[off] == 0xE8 || buf[off] == 0xE9) {
                int32_t rel = 0;
                memcpy(&rel, buf.data() + off + 1, 4);
                uintptr_t tgt = (uintptr_t)((int64_t)(fn.begin + off + 5) + (int64_t)rel);
                if (tgt == targetFuncBegin) { candidate = true; break; }
            }
        }
        if (!candidate) continue;
        // Verify with full Zydis instruction-boundary walk to eliminate false positives.
        scan_function_edges(buf.data(), len, fn, funcs, out, maxEdges, targetFuncBegin);
    }
    return out;
}

CallTreeNode build_call_tree(const Target& target, const std::vector<FunctionEntry>& funcs,
                             uintptr_t rootFuncBegin, int maxDepth, size_t maxChildrenPerNode) {
    CallTreeNode root;
    root.funcBegin = rootFuncBegin;
    root.depth = 0;
    if (maxDepth < 1) return root;
    if (maxDepth > kMaxCallTreeDepth) maxDepth = kMaxCallTreeDepth;
    std::unordered_set<uintptr_t> activePath;
    activePath.insert(rootFuncBegin);
    build_tree_rec(target, funcs, root, maxDepth, maxChildrenPerNode, activePath);
    return root;
}

} // namespace hx
