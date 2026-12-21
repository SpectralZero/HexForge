// symbol_store.hpp — Thread-safe local PDB symbol loader via dbghelp (ADR-040).
//
// Wraps SymInitializeW / SymLoadModuleExW / SymFromAddrW behind a process-wide
// dbghelp mutex (dbghelp APIs are single-threaded) and an address-lookup cache
// so 60 FPS UI rendering never contends on dbghelp. Supports explicit
// BaseOfDll + DllSize so PDBs resolve identically for both live processes and
// Static PE file targets.
#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace hx {

struct SymbolResult {
    bool found = false;
    std::string name;
    uint64_t displacement = 0;
    std::string formatted; // "name" or "name+0xDisp"
};

struct LoadedPdbInfo {
    uintptr_t base = 0;
    uint32_t size = 0;
    std::wstring pdbPath;
};

class SymbolStore {
public:
    SymbolStore();
    ~SymbolStore();
    SymbolStore(const SymbolStore&) = delete;
    SymbolStore& operator=(const SymbolStore&) = delete;

    // Load an explicit local .pdb file at [baseAddr, baseAddr + imageSize).
    // Validates the MSF PDB header upfront; when `expectedModulePath` is given
    // and carries a CodeView RSDS record, verifies the PDB's GUID and Age match
    // the module (refusing wrong-module PDBs cleanly).
    bool load_pdb(const std::wstring& pdbPath, uintptr_t baseAddr, uint32_t imageSize,
                  std::string* error = nullptr, const std::wstring& expectedModulePath = {});

    // Auto-discover a local .pdb for a module binary (adjacent <stem>.pdb or
    // local CodeView RSDS path embedded in the PE debug directory) and load it.
    bool load_module_auto(const std::wstring& modulePath, uintptr_t baseAddr, uint32_t imageSize,
                          std::wstring* resolvedPdbOut = nullptr, std::string* error = nullptr);

    // Resolve a virtual address to its nearest symbol + displacement.
    // Thread-safe; caches results for fast UI rendering.
    bool resolve(uintptr_t addr, SymbolResult& out) const;

    // Convenience formatter: returns "Sym+0xDisp" or empty string if unresolved.
    std::string format(uintptr_t addr) const;

    bool has_loaded() const;
    std::vector<LoadedPdbInfo> loaded_modules() const;
    void clear();

private:
    bool ensure_initialized_locked(std::string* error);

    void* symHandle_ = nullptr; // synthetic unique HANDLE passed to SymInitializeW
    bool initialized_ = false;
    mutable std::mutex stateMtx_;
    std::vector<LoadedPdbInfo> loaded_;
    mutable std::unordered_map<uintptr_t, SymbolResult> cache_;
};

// Extract the local CodeView RSDS PDB path embedded in a PE file on disk (if any).
bool extract_pe_pdb_path(const std::wstring& pePath, std::wstring& outPdbPath);

} // namespace hx
