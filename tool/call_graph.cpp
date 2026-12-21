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

namespace {

struct PeSectionSpan {
    uint32_t rva = 0;
    uint32_t size = 0;
    uint32_t characteristics = 0;
};

bool read_pe_sections(const Target& target, uintptr_t moduleBase, size_t moduleSize,
                      std::vector<PeSectionSpan>& out, bool& is64Out, std::string* error) {
    out.clear();
    is64Out = true;
    uint8_t hdr[4096] = {};
    if (!target.read(moduleBase, hdr, sizeof(hdr))) {
        if (error) *error = "could not read module PE header";
        return false;
    }
    IMAGE_DOS_HEADER dos{};
    memcpy(&dos, hdr, sizeof(dos));
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0 ||
        (size_t)dos.e_lfanew + 4 + sizeof(IMAGE_FILE_HEADER) + 2 > sizeof(hdr)) {
        if (error) *error = "invalid PE DOS/NT header";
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
    is64Out = (magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC);
    const size_t secOff = ntOff + 4 + sizeof(fh) + fh.SizeOfOptionalHeader;
    const size_t numSec = (std::min)((size_t)fh.NumberOfSections, (size_t)96);
    if (secOff + numSec * sizeof(IMAGE_SECTION_HEADER) > sizeof(hdr)) {
        if (error) *error = "PE section table exceeds header page";
        return false;
    }
    for (size_t i = 0; i < numSec; ++i) {
        IMAGE_SECTION_HEADER sh{};
        memcpy(&sh, hdr + secOff + i * sizeof(sh), sizeof(sh));
        uint32_t span = (std::max)(sh.Misc.VirtualSize, sh.SizeOfRawData);
        if (!span || sh.VirtualAddress >= moduleSize) continue;
        if ((uint64_t)sh.VirtualAddress + span > moduleSize)
            span = (uint32_t)(moduleSize - sh.VirtualAddress);
        out.push_back({sh.VirtualAddress, span, sh.Characteristics});
    }
    return !out.empty();
}

bool is_printable_ascii(uint8_t b) noexcept {
    return (b >= 0x20 && b <= 0x7E) || b == '\t';
}

void scan_code_block_for_string_refs(const uint8_t* code, size_t codeLen, uintptr_t blockBase,
                                     uintptr_t funcBegin, uintptr_t stringAddr, bool is64,
                                     std::vector<StringXref>& out, size_t maxRefs) {
    if (codeLen < 4 || out.size() >= maxRefs) return;

    // Fast prefilter before invoking Zydis: for x64 RIP-relative memory operands,
    // the 4-byte disp32 sits within [0, 8] bytes before the instruction's next RIP.
    if (is64) {
        bool candidate = false;
        for (size_t off = 0; off + 4 <= codeLen; ++off) {
            int32_t disp = 0;
            memcpy(&disp, code + off, 4);
            const uintptr_t baseNext = blockBase + off + 4;
            const uintptr_t resolved = (uintptr_t)((int64_t)baseNext + (int64_t)disp);
            if (resolved <= stringAddr && stringAddr - resolved <= 8) {
                candidate = true;
                break;
            }
        }
        if (!candidate) return;
    }

    ZydisDecoder dec;
    ZydisDecoderInit(&dec, is64 ? ZYDIS_MACHINE_MODE_LONG_64 : ZYDIS_MACHINE_MODE_LEGACY_32,
                     is64 ? ZYDIS_STACK_WIDTH_64 : ZYDIS_STACK_WIDTH_32);
    ZydisFormatter fmt;
    ZydisFormatterInit(&fmt, ZYDIS_FORMATTER_STYLE_INTEL);

    size_t off = 0;
    while (off < codeLen && out.size() < maxRefs) {
        ZydisDecodedInstruction ins;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, code + off, codeLen - off, &ins, ops))) {
            ++off;
            continue;
        }
        const uintptr_t site = blockBase + off;
        bool matched = false;
        for (ZyanU8 k = 0; k < ins.operand_count_visible; ++k) {
            if (is64 && ops[k].type == ZYDIS_OPERAND_TYPE_MEMORY &&
                ops[k].mem.base == ZYDIS_REGISTER_RIP) {
                ZyanU64 targetAddr = 0;
                if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&ins, &ops[k], site, &targetAddr)) &&
                    (uintptr_t)targetAddr == stringAddr) {
                    matched = true;
                    break;
                }
            } else if (!is64 && ops[k].type == ZYDIS_OPERAND_TYPE_IMMEDIATE &&
                       !ops[k].imm.is_relative && (uintptr_t)ops[k].imm.value.u == stringAddr) {
                matched = true;
                break;
            }
        }
        if (matched) {
            char text[128] = {};
            ZydisFormatterFormatInstruction(&fmt, &ins, ops, ins.operand_count_visible,
                                            text, sizeof(text), site, ZYAN_NULL);
            out.push_back({site, funcBegin, text});
        }
        off += ins.length ? ins.length : 1;
    }
}

} // namespace

bool enumerate_module_strings(const Target& target, uintptr_t moduleBase, size_t moduleSize,
                              std::vector<ModuleStringEntry>& out, size_t minLen,
                              size_t maxStrings, std::string* error,
                              const std::atomic<bool>* cancel) {
    out.clear();
    if (error) error->clear();
    if (minLen < 3) minLen = 3;
    if (minLen > 64) minLen = 64;
    if (!moduleBase || moduleSize < 0x1000) {
        if (error) *error = "invalid module base or size";
        return false;
    }

    std::vector<PeSectionSpan> sections;
    bool is64 = true;
    if (!read_pe_sections(target, moduleBase, moduleSize, sections, is64, error)) return false;

    size_t totalRead = 0;
    std::vector<uint8_t> chunk;
    constexpr size_t kChunk = 256u << 10;
    constexpr size_t kMaxPreview = 160;

    for (const auto& sec : sections) {
        if (cancel && cancel->load()) break;
        if (out.size() >= maxStrings || totalRead >= kMaxModuleStringScanBytes) break;
        // Scan readable non-executable data sections (.rdata, .data, etc.).
        if (!(sec.characteristics & IMAGE_SCN_MEM_READ) || (sec.characteristics & IMAGE_SCN_MEM_EXECUTE))
            continue;

        uint32_t off = 0;
        while (off < sec.size && out.size() < maxStrings && totalRead < kMaxModuleStringScanBytes) {
            if (cancel && cancel->load()) break;
            const size_t want = (std::min)({(size_t)(sec.size - off), kChunk, kMaxModuleStringScanBytes - totalRead});
            chunk.resize(want);
            if (!target.read(moduleBase + sec.rva + off, chunk.data(), want)) {
                off += (uint32_t)want;
                continue;
            }
            totalRead += want;

            // 1. Printable ASCII / UTF-8 runs.
            size_t i = 0;
            while (i < want && out.size() < maxStrings) {
                if (!is_printable_ascii(chunk[i])) { ++i; continue; }
                size_t start = i;
                while (i < want && is_printable_ascii(chunk[i]) && (i - start) < kMaxPreview) ++i;
                size_t len = i - start;
                // Require NUL terminator or hitting preview cap to avoid random binary noise.
                const bool terminated = (i < want && chunk[i] == 0) || len == kMaxPreview;
                if (len >= minLen && terminated) {
                    const uint32_t rva = sec.rva + off + (uint32_t)start;
                    out.push_back({moduleBase + rva, rva, false,
                                   std::string(reinterpret_cast<const char*>(chunk.data() + start), len)});
                }
                while (i < want && is_printable_ascii(chunk[i])) ++i;
            }

            // 2. Printable UTF-16LE runs (2-byte aligned within the chunk).
            size_t j = 0;
            while (j + 1 < want && out.size() < maxStrings) {
                if (!(is_printable_ascii(chunk[j]) && chunk[j + 1] == 0)) { j += 2; continue; }
                size_t start = j;
                std::string decoded;
                decoded.reserve(32);
                while (j + 1 < want && is_printable_ascii(chunk[j]) && chunk[j + 1] == 0 &&
                       decoded.size() < kMaxPreview) {
                    decoded.push_back((char)chunk[j]);
                    j += 2;
                }
                const bool terminated = (j + 1 < want && chunk[j] == 0 && chunk[j + 1] == 0) ||
                                        decoded.size() == kMaxPreview;
                if (decoded.size() >= minLen && terminated) {
                    const uint32_t rva = sec.rva + off + (uint32_t)start;
                    out.push_back({moduleBase + rva, rva, true, std::move(decoded)});
                }
                while (j + 1 < want && is_printable_ascii(chunk[j]) && chunk[j + 1] == 0) j += 2;
            }

            off += (uint32_t)want;
        }
    }

    std::sort(out.begin(), out.end(), [](const ModuleStringEntry& a, const ModuleStringEntry& b) {
        return a.rva < b.rva;
    });
    out.erase(std::unique(out.begin(), out.end(), [](const ModuleStringEntry& a, const ModuleStringEntry& b) {
        return a.rva == b.rva && a.isUtf16 == b.isUtf16;
    }), out.end());
    return true;
}

std::vector<StringXref> find_string_xrefs(const Target& target, uintptr_t moduleBase, size_t moduleSize,
                                          uintptr_t stringAddr, const std::vector<FunctionEntry>* pdataFuncs,
                                          size_t maxRefs, const std::atomic<bool>* cancel) {
    std::vector<StringXref> out;
    if (!moduleBase || moduleSize < 0x1000 || !stringAddr) return out;

    std::vector<PeSectionSpan> sections;
    bool is64 = true;
    if (!read_pe_sections(target, moduleBase, moduleSize, sections, is64, nullptr)) return out;

    // Prefer .pdata function boundaries on x64 for exact instruction alignment.
    std::vector<FunctionEntry> localFuncs;
    const std::vector<FunctionEntry>* funcs = pdataFuncs;
    if (is64 && (!funcs || funcs->empty())) {
        if (enumerate_pdata_functions(target, moduleBase, moduleSize, localFuncs))
            funcs = &localFuncs;
    }

    std::vector<uint8_t> buf;
    if (is64 && funcs && !funcs->empty()) {
        for (size_t i = 0; i < funcs->size() && out.size() < maxRefs; ++i) {
            if (cancel && cancel->load()) break;
            const auto& fn = (*funcs)[i];
            if (fn.end <= fn.begin) continue;
            const size_t len = (std::min)((size_t)(fn.end - fn.begin), kMaxFunctionScanBytes);
            if (len < 7) continue;
            buf.resize(len);
            if (!target.read(fn.begin, buf.data(), len)) continue;
            scan_code_block_for_string_refs(buf.data(), len, fn.begin, fn.begin, stringAddr, true, out, maxRefs);
        }
        return out;
    }

    // Fallback for PE32 or stripped modules without .pdata: scan executable sections.
    constexpr size_t kChunk = 256u << 10;
    size_t totalRead = 0;
    for (const auto& sec : sections) {
        if (cancel && cancel->load()) break;
        if (out.size() >= maxRefs || totalRead >= kMaxModuleStringScanBytes) break;
        if (!(sec.characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        uint32_t off = 0;
        while (off < sec.size && out.size() < maxRefs && totalRead < kMaxModuleStringScanBytes) {
            if (cancel && cancel->load()) break;
            const size_t want = (std::min)({(size_t)(sec.size - off), kChunk, kMaxModuleStringScanBytes - totalRead});
            buf.resize(want);
            if (target.read(moduleBase + sec.rva + off, buf.data(), want)) {
                totalRead += want;
                scan_code_block_for_string_refs(buf.data(), want, moduleBase + sec.rva + off, 0,
                                                stringAddr, is64, out, maxRefs);
            }
            off += (uint32_t)want;
        }
    }
    return out;
}

bool enumerate_module_imports(const Target& target, uintptr_t moduleBase, size_t moduleSize,
                              std::vector<ImportEntry>& out, size_t maxImports,
                              std::string* error) {
    out.clear();
    if (error) error->clear();
    if (!moduleBase || moduleSize < 0x1000) {
        if (error) *error = "invalid module base or size";
        return false;
    }

    auto read_rva = [&](uint32_t rva, void* dst, size_t len) -> bool {
        if (rva >= moduleSize || len > moduleSize - rva) return false;
        return target.read(moduleBase + rva, dst, len);
    };
    auto read_cstr_rva = [&](uint32_t rva, size_t maxLen, std::string& dst) -> bool {
        dst.clear();
        if (!rva || rva >= moduleSize) return false;
        const size_t avail = (std::min)(maxLen, moduleSize - rva);
        std::vector<char> buf(avail + 1, 0);
        if (!target.read(moduleBase + rva, buf.data(), avail)) return false;
        size_t len = 0;
        while (len < avail && buf[len] != '\0') ++len;
        if (len == 0) return false;
        dst.assign(buf.data(), len);
        return true;
    };

    uint8_t hdr[4096] = {};
    if (!target.read(moduleBase, hdr, sizeof(hdr))) {
        if (error) *error = "could not read module PE header";
        return false;
    }
    IMAGE_DOS_HEADER dos{};
    memcpy(&dos, hdr, sizeof(dos));
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0 ||
        (size_t)dos.e_lfanew + 4 + sizeof(IMAGE_FILE_HEADER) + 2 > sizeof(hdr)) {
        if (error) *error = "invalid PE DOS/NT header";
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
    const size_t optOff = ntOff + 4 + sizeof(fh);
    WORD magic = 0;
    memcpy(&magic, hdr + optOff, 2);

    bool is64 = false;
    IMAGE_DATA_DIRECTORY impDir{};
    if (magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC &&
        optOff + sizeof(IMAGE_OPTIONAL_HEADER64) <= sizeof(hdr)) {
        is64 = true;
        IMAGE_OPTIONAL_HEADER64 opt{};
        memcpy(&opt, hdr + optOff, sizeof(opt));
        if (opt.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_IMPORT)
            impDir = opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    } else if (magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC &&
               optOff + sizeof(IMAGE_OPTIONAL_HEADER32) <= sizeof(hdr)) {
        is64 = false;
        IMAGE_OPTIONAL_HEADER32 opt{};
        memcpy(&opt, hdr + optOff, sizeof(opt));
        if (opt.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_IMPORT)
            impDir = opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    } else {
        if (error) *error = "unsupported PE optional header magic";
        return false;
    }

    if (!impDir.VirtualAddress || impDir.Size < sizeof(IMAGE_IMPORT_DESCRIPTOR))
        return true; // module legitimately has no imports
    if (impDir.VirtualAddress >= moduleSize) {
        if (error) *error = "import directory RVA lies outside module bounds";
        return false;
    }

    const size_t maxDesc = (std::min)((size_t)(impDir.Size / sizeof(IMAGE_IMPORT_DESCRIPTOR)), (size_t)512);
    const size_t ptrSize = is64 ? 8u : 4u;
    const bool isStatic = target.is_static_pe();

    for (size_t di = 0; di < maxDesc && out.size() < maxImports; ++di) {
        IMAGE_IMPORT_DESCRIPTOR desc{};
        if (!read_rva(impDir.VirtualAddress + (uint32_t)(di * sizeof(IMAGE_IMPORT_DESCRIPTOR)),
                      &desc, sizeof(desc)))
            break;
        if (desc.Name == 0 && desc.FirstThunk == 0 && desc.OriginalFirstThunk == 0) break;
        if (!desc.FirstThunk || desc.FirstThunk >= moduleSize) continue;

        std::string dllName;
        if (!read_cstr_rva(desc.Name, 260, dllName)) dllName = "<unnamed>";

        const uint32_t iltRva = desc.OriginalFirstThunk ? desc.OriginalFirstThunk : desc.FirstThunk;
        const uint32_t iatRva = desc.FirstThunk;

        for (size_t ti = 0; ti < 8192 && out.size() < maxImports; ++ti) {
            const uint32_t iltEntryRva = iltRva + (uint32_t)(ti * ptrSize);
            const uint32_t iatEntryRva = iatRva + (uint32_t)(ti * ptrSize);
            uint64_t thunk = 0;
            if (is64) {
                if (!read_rva(iltEntryRva, &thunk, 8)) break;
            } else {
                uint32_t t32 = 0;
                if (!read_rva(iltEntryRva, &t32, 4)) break;
                thunk = t32;
            }
            if (thunk == 0) break;

            ImportEntry e;
            e.dll = dllName;
            e.iatSlotRva = iatEntryRva;
            e.iatSlotAddr = moduleBase + iatEntryRva;

            const bool byOrd = is64 ? ((thunk & IMAGE_ORDINAL_FLAG64) != 0)
                                    : ((thunk & IMAGE_ORDINAL_FLAG32) != 0);
            if (byOrd) {
                e.byOrdinal = true;
                e.ordinal = (uint16_t)(thunk & 0xFFFFu);
                char ob[24];
                snprintf(ob, sizeof(ob), "#%u", (unsigned)e.ordinal);
                e.function = ob;
            } else {
                const uint32_t nameRva = (uint32_t)(thunk & 0x7FFFFFFFu);
                uint16_t hint = 0;
                read_rva(nameRva, &hint, sizeof(hint));
                e.ordinal = hint;
                if (!read_cstr_rva(nameRva + 2, 256, e.function))
                    e.function = "<unresolved>";
            }

            if (!isStatic) {
                uint64_t livePtr = 0;
                if (is64) {
                    if (read_rva(iatEntryRva, &livePtr, 8)) e.resolvedAddr = (uintptr_t)livePtr;
                } else {
                    uint32_t p32 = 0;
                    if (read_rva(iatEntryRva, &p32, 4)) e.resolvedAddr = (uintptr_t)p32;
                }
            }
            out.push_back(std::move(e));
        }
    }
    return true;
}

namespace {

void scan_code_block_for_indirect_callers(const uint8_t* code, size_t codeLen, uintptr_t blockBase,
                                          uintptr_t funcBegin, uintptr_t iatSlotAddr, bool is64,
                                          std::vector<StringXref>& out, size_t maxRefs) {
    if (codeLen < 6 || out.size() >= maxRefs) return;

    // Fast prefilter: on x64, FF 15 <disp32> (CALL [rip+disp32]) and FF 25 <disp32>
    // (JMP [rip+disp32]) are 6 bytes with target == nextIP + disp32.
    if (is64) {
        bool candidate = false;
        for (size_t off = 0; off + 6 <= codeLen; ++off) {
            if (code[off] == 0xFF && (code[off + 1] == 0x15 || code[off + 1] == 0x25)) {
                int32_t disp = 0;
                memcpy(&disp, code + off + 2, 4);
                const uintptr_t resolved = (uintptr_t)((int64_t)(blockBase + off + 6) + (int64_t)disp);
                if (resolved == iatSlotAddr) {
                    candidate = true;
                    break;
                }
            }
        }
        if (!candidate) return;
    }

    ZydisDecoder dec;
    ZydisDecoderInit(&dec, is64 ? ZYDIS_MACHINE_MODE_LONG_64 : ZYDIS_MACHINE_MODE_LEGACY_32,
                     is64 ? ZYDIS_STACK_WIDTH_64 : ZYDIS_STACK_WIDTH_32);
    ZydisFormatter fmt;
    ZydisFormatterInit(&fmt, ZYDIS_FORMATTER_STYLE_INTEL);

    size_t off = 0;
    while (off < codeLen && out.size() < maxRefs) {
        ZydisDecodedInstruction ins;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, code + off, codeLen - off, &ins, ops))) {
            ++off;
            continue;
        }
        const bool isCallOrJmp = (ins.mnemonic == ZYDIS_MNEMONIC_CALL || ins.mnemonic == ZYDIS_MNEMONIC_JMP);
        if (isCallOrJmp && ins.operand_count_visible >= 1 && ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY) {
            const uintptr_t site = blockBase + off;
            bool matched = false;
            if (is64 && ops[0].mem.base == ZYDIS_REGISTER_RIP) {
                ZyanU64 targetAddr = 0;
                if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&ins, &ops[0], site, &targetAddr)) &&
                    (uintptr_t)targetAddr == iatSlotAddr) {
                    matched = true;
                }
            } else if (!is64 && ops[0].mem.base == ZYDIS_REGISTER_NONE &&
                       ops[0].mem.index == ZYDIS_REGISTER_NONE &&
                       ops[0].mem.disp.has_displacement &&
                       (uintptr_t)(uint32_t)ops[0].mem.disp.value == iatSlotAddr) {
                matched = true;
            }
            if (matched) {
                char text[128] = {};
                ZydisFormatterFormatInstruction(&fmt, &ins, ops, ins.operand_count_visible,
                                                text, sizeof(text), site, ZYAN_NULL);
                out.push_back({site, funcBegin, text});
            }
        }
        off += ins.length ? ins.length : 1;
    }
}

} // namespace

std::vector<StringXref> find_indirect_callers(const Target& target, uintptr_t moduleBase, size_t moduleSize,
                                              uintptr_t iatSlotAddr, const std::vector<FunctionEntry>* pdataFuncs,
                                              size_t maxRefs, const std::atomic<bool>* cancel) {
    std::vector<StringXref> out;
    if (!moduleBase || moduleSize < 0x1000 || !iatSlotAddr) return out;

    std::vector<PeSectionSpan> sections;
    bool is64 = true;
    if (!read_pe_sections(target, moduleBase, moduleSize, sections, is64, nullptr)) return out;

    std::vector<FunctionEntry> localFuncs;
    const std::vector<FunctionEntry>* funcs = pdataFuncs;
    if (is64 && (!funcs || funcs->empty())) {
        if (enumerate_pdata_functions(target, moduleBase, moduleSize, localFuncs))
            funcs = &localFuncs;
    }

    std::vector<uint8_t> buf;
    if (is64 && funcs && !funcs->empty()) {
        for (size_t i = 0; i < funcs->size() && out.size() < maxRefs; ++i) {
            if (cancel && cancel->load()) break;
            const auto& fn = (*funcs)[i];
            if (fn.end <= fn.begin) continue;
            const size_t len = (std::min)((size_t)(fn.end - fn.begin), kMaxFunctionScanBytes);
            if (len < 6) continue;
            buf.resize(len);
            if (!target.read(fn.begin, buf.data(), len)) continue;
            scan_code_block_for_indirect_callers(buf.data(), len, fn.begin, fn.begin, iatSlotAddr, true, out, maxRefs);
        }
        return out;
    }

    constexpr size_t kChunk = 256u << 10;
    size_t totalRead = 0;
    for (const auto& sec : sections) {
        if (cancel && cancel->load()) break;
        if (out.size() >= maxRefs || totalRead >= kMaxModuleStringScanBytes) break;
        if (!(sec.characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        uint32_t off = 0;
        while (off < sec.size && out.size() < maxRefs && totalRead < kMaxModuleStringScanBytes) {
            if (cancel && cancel->load()) break;
            const size_t want = (std::min)({(size_t)(sec.size - off), kChunk, kMaxModuleStringScanBytes - totalRead});
            buf.resize(want);
            if (target.read(moduleBase + sec.rva + off, buf.data(), want)) {
                totalRead += want;
                scan_code_block_for_indirect_callers(buf.data(), want, moduleBase + sec.rva + off, 0,
                                                     iatSlotAddr, is64, out, maxRefs);
            }
            off += (uint32_t)want;
        }
    }
    return out;
}

} // namespace hx
