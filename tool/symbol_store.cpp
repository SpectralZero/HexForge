// symbol_store.cpp — Thread-safe local PDB symbol loader via dbghelp (ADR-040).
#include "symbol_store.hpp"

#include <windows.h>
#include <dbghelp.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace hx {

namespace {

// All dbghelp APIs share single-threaded internal state (Microsoft Learn).
std::mutex g_dbghelpMtx;

std::string wide_to_utf8(const wchar_t* w, size_t len) {
    if (!w || !len) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w, (int)len, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, (int)len, s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

// Validate that `pdbPath` exists on disk and begins with a Microsoft PDB MSF
// signature (MSF 7.00 or legacy 2.00) so corrupt/arbitrary files fail closed.
bool validate_pdb_file(const std::wstring& pdbPath, std::string* error) {
    if (pdbPath.empty()) { if (error) *error = "empty PDB path"; return false; }
    HANDLE h = CreateFileW(pdbPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (error) *error = "PDB file not found or unreadable";
        return false;
    }
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 64) {
        CloseHandle(h);
        if (error) *error = "PDB file is empty or truncated";
        return false;
    }
    char sig[48] = {};
    DWORD got = 0;
    BOOL ok = ReadFile(h, sig, sizeof(sig), &got, nullptr);
    CloseHandle(h);
    if (!ok || got < 32) {
        if (error) *error = "could not read PDB header";
        return false;
    }
    static constexpr const char* kMsf7 = "Microsoft C/C++ MSF 7.00";
    static constexpr const char* kMsf2 = "Microsoft C/C++ program database 2.00";
    if (memcmp(sig, kMsf7, strlen(kMsf7)) != 0 && memcmp(sig, kMsf2, strlen(kMsf2)) != 0) {
        if (error) *error = "file is not a valid Microsoft PDB (invalid MSF header)";
        return false;
    }
    return true;
}

struct PeCodeViewRsds {
    GUID guid{};
    uint32_t age = 0;
    std::wstring pdbPath;
};

bool extract_pe_codeview_rsds(const std::wstring& pePath, PeCodeViewRsds& out) {
    out = PeCodeViewRsds{};
    if (pePath.empty()) return false;
    HANDLE h = CreateFileW(pePath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < (LONGLONG)sizeof(IMAGE_DOS_HEADER) ||
        sz.QuadPart > (256ll << 20)) {
        CloseHandle(h);
        return false;
    }
    HANDLE map = CreateFileMappingW(h, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!map) { CloseHandle(h); return false; }
    const uint8_t* base = (const uint8_t*)MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0);
    if (!base) { CloseHandle(map); CloseHandle(h); return false; }

    const size_t fileSize = (size_t)sz.QuadPart;
    bool found = false;
    do {
        IMAGE_DOS_HEADER dos{};
        memcpy(&dos, base, sizeof(dos));
        if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0) break;
        const size_t ntOff = (size_t)dos.e_lfanew;
        if (ntOff + 4 + sizeof(IMAGE_FILE_HEADER) > fileSize) break;
        DWORD sig = 0;
        memcpy(&sig, base + ntOff, 4);
        if (sig != IMAGE_NT_SIGNATURE) break;
        IMAGE_FILE_HEADER fh{};
        memcpy(&fh, base + ntOff + 4, sizeof(fh));
        const size_t optOff = ntOff + 4 + sizeof(fh);
        if (fh.SizeOfOptionalHeader < 2 || optOff + fh.SizeOfOptionalHeader > fileSize) break;
        WORD magic = 0;
        memcpy(&magic, base + optOff, 2);

        IMAGE_DATA_DIRECTORY dbgDir{};
        if (magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC &&
            fh.SizeOfOptionalHeader >= offsetof(IMAGE_OPTIONAL_HEADER64, DataDirectory)) {
            IMAGE_OPTIONAL_HEADER64 opt{};
            memcpy(&opt, base + optOff, (std::min)(sizeof(opt), (size_t)fh.SizeOfOptionalHeader));
            if (opt.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_DEBUG)
                dbgDir = opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
        } else if (magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC &&
                   fh.SizeOfOptionalHeader >= offsetof(IMAGE_OPTIONAL_HEADER32, DataDirectory)) {
            IMAGE_OPTIONAL_HEADER32 opt{};
            memcpy(&opt, base + optOff, (std::min)(sizeof(opt), (size_t)fh.SizeOfOptionalHeader));
            if (opt.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_DEBUG)
                dbgDir = opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
        } else {
            break;
        }
        if (!dbgDir.VirtualAddress || dbgDir.Size < sizeof(IMAGE_DEBUG_DIRECTORY)) break;

        const size_t secOff = optOff + fh.SizeOfOptionalHeader;
        if (secOff + (size_t)fh.NumberOfSections * sizeof(IMAGE_SECTION_HEADER) > fileSize) break;
        auto rva_to_raw = [&](uint32_t rva, size_t& rawOut) -> bool {
            for (WORD i = 0; i < fh.NumberOfSections; ++i) {
                IMAGE_SECTION_HEADER sh{};
                memcpy(&sh, base + secOff + i * sizeof(sh), sizeof(sh));
                if (sh.SizeOfRawData && rva >= sh.VirtualAddress &&
                    rva - sh.VirtualAddress < sh.SizeOfRawData) {
                    rawOut = sh.PointerToRawData + (rva - sh.VirtualAddress);
                    return rawOut < fileSize;
                }
            }
            return false;
        };

        size_t dbgRaw = 0;
        if (!rva_to_raw(dbgDir.VirtualAddress, dbgRaw)) break;
        const size_t count = (std::min)((size_t)(dbgDir.Size / sizeof(IMAGE_DEBUG_DIRECTORY)), (size_t)32);
        for (size_t i = 0; i < count; ++i) {
            if (dbgRaw + (i + 1) * sizeof(IMAGE_DEBUG_DIRECTORY) > fileSize) break;
            IMAGE_DEBUG_DIRECTORY dd{};
            memcpy(&dd, base + dbgRaw + i * sizeof(dd), sizeof(dd));
            if (dd.Type == IMAGE_DEBUG_TYPE_CODEVIEW && dd.PointerToRawData &&
                dd.SizeOfData > 24 && (size_t)dd.PointerToRawData + dd.SizeOfData <= fileSize) {
                const uint8_t* cv = base + dd.PointerToRawData;
                if (memcmp(cv, "RSDS", 4) == 0) {
                    memcpy(&out.guid, cv + 4, sizeof(GUID));
                    memcpy(&out.age, cv + 20, sizeof(uint32_t));
                    const char* p = (const char*)(cv + 24);
                    const size_t maxLen = (std::min)((size_t)(dd.SizeOfData - 24), (size_t)1024);
                    size_t len = 0;
                    while (len < maxLen && p[len] != '\0') ++len;
                    if (len > 0) out.pdbPath = utf8_to_wide(std::string(p, len));
                    found = true;
                    break;
                }
            }
        }
    } while (false);

    UnmapViewOfFile(base);
    CloseHandle(map);
    CloseHandle(h);
    return found;
}

struct PdbMsfGuidAge {
    GUID guid{};
    uint32_t age = 0;
};

// Extract the PDB's GUID and Age directly from MSF 7.00 Stream 1 (PDB Info
// Stream) so wrong-module PDBs are rejected fail-closed before SymLoadModuleExW.
bool extract_pdb_msf7_guid_age(const std::wstring& pdbPath, PdbMsfGuidAge& out) {
    out = PdbMsfGuidAge{};
    HANDLE h = CreateFileW(pdbPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 56) {
        CloseHandle(h);
        return false;
    }
    const uint64_t fileSize = (uint64_t)sz.QuadPart;

    auto read_at = [&](uint64_t off, void* dst, uint32_t len) -> bool {
        if (off > fileSize || len > fileSize - off) return false;
        LARGE_INTEGER li{};
        li.QuadPart = (LONGLONG)off;
        if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) return false;
        DWORD got = 0;
        return ReadFile(h, dst, len, &got, nullptr) && got == len;
    };

    uint8_t sb[56] = {};
    bool ok = false;
    do {
        if (!read_at(0, sb, sizeof(sb))) break;
        static constexpr const char kMsf7[] = "Microsoft C/C++ MSF 7.00\r\n\x1a" "DS\0\0";
        if (memcmp(sb, kMsf7, 32) != 0) break;

        uint32_t blockSize = 0, numBlocks = 0, numDirBytes = 0, blockMapAddr = 0;
        memcpy(&blockSize, sb + 32, 4);
        memcpy(&numBlocks, sb + 40, 4);
        memcpy(&numDirBytes, sb + 44, 4);
        memcpy(&blockMapAddr, sb + 52, 4);

        if (blockSize < 512 || blockSize > 65536 || (blockSize & (blockSize - 1)) != 0) break;
        if (numDirBytes < 12 || numDirBytes > (32u << 20)) break;
        if (blockMapAddr >= numBlocks) break;

        const uint32_t numDirBlocks = (numDirBytes + blockSize - 1) / blockSize;
        if (numDirBlocks == 0 || (uint64_t)numDirBlocks * 4 > blockSize) break;
        std::vector<uint32_t> dirBlockIds(numDirBlocks);
        if (!read_at((uint64_t)blockMapAddr * blockSize, dirBlockIds.data(), numDirBlocks * 4)) break;

        std::vector<uint8_t> dir(numDirBytes);
        uint32_t copied = 0;
        bool dirOk = true;
        for (uint32_t i = 0; i < numDirBlocks; ++i) {
            if (dirBlockIds[i] >= numBlocks) { dirOk = false; break; }
            const uint32_t chunk = (std::min)(blockSize, numDirBytes - copied);
            if (!read_at((uint64_t)dirBlockIds[i] * blockSize, dir.data() + copied, chunk)) {
                dirOk = false;
                break;
            }
            copied += chunk;
        }
        if (!dirOk || dir.size() < 12) break;

        uint32_t numStreams = 0;
        memcpy(&numStreams, dir.data(), 4);
        if (numStreams < 2 || numStreams > (1u << 20)) break;
        const uint64_t sizesEnd = 4ULL + (uint64_t)numStreams * 4ULL;
        if (sizesEnd > dir.size()) break;

        uint32_t s0Size = 0, s1Size = 0;
        memcpy(&s0Size, dir.data() + 4, 4);
        memcpy(&s1Size, dir.data() + 8, 4);
        if (s1Size == 0xFFFFFFFFu || s1Size < 28) break;

        const uint32_t s0Blocks = (s0Size == 0xFFFFFFFFu) ? 0u : ((s0Size + blockSize - 1) / blockSize);
        const uint64_t s1BlockIdxOff = sizesEnd + (uint64_t)s0Blocks * 4ULL;
        if (s1BlockIdxOff + 4ULL > dir.size()) break;

        uint32_t s1Block0 = 0;
        memcpy(&s1Block0, dir.data() + s1BlockIdxOff, 4);
        if (s1Block0 >= numBlocks) break;

        uint8_t hdr[28] = {};
        if (!read_at((uint64_t)s1Block0 * blockSize, hdr, sizeof(hdr))) break;
        memcpy(&out.age, hdr + 8, 4);
        memcpy(&out.guid, hdr + 12, sizeof(GUID));
        ok = true;
    } while (false);

    CloseHandle(h);
    return ok;
}

} // namespace

bool extract_pe_pdb_path(const std::wstring& pePath, std::wstring& outPdbPath) {
    outPdbPath.clear();
    PeCodeViewRsds cv;
    if (!extract_pe_codeview_rsds(pePath, cv) || cv.pdbPath.empty()) return false;
    outPdbPath = std::move(cv.pdbPath);
    return true;
}

SymbolStore::SymbolStore() {
    // Unique non-zero synthetic process key for dbghelp.
    symHandle_ = (void*)((uintptr_t)this | 1ULL);
}

SymbolStore::~SymbolStore() {
    clear();
}

bool SymbolStore::ensure_initialized_locked(std::string* error) {
    if (initialized_) return true;
    std::lock_guard<std::mutex> dlk(g_dbghelpMtx);
    DWORD opts = SymGetOptions();
    opts |= SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_EXACT_SYMBOLS;
    opts &= ~SYMOPT_EXACT_SYMBOLS; // allow local PDBs with explicit BaseOfDll
    SymSetOptions(opts);
    if (!SymInitializeW((HANDLE)symHandle_, nullptr, FALSE)) {
        if (error) *error = "SymInitializeW failed (Windows error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    initialized_ = true;
    return true;
}

bool SymbolStore::load_pdb(const std::wstring& pdbPath, uintptr_t baseAddr, uint32_t imageSize,
                           std::string* error, const std::wstring& expectedModulePath) {
    if (error) error->clear();
    if (!baseAddr || !imageSize) {
        if (error) *error = "PDB load requires nonzero BaseOfDll and DllSize";
        return false;
    }
    if (!validate_pdb_file(pdbPath, error)) return false;

    PeCodeViewRsds expectedCv{};
    const bool hasExpectedCv = !expectedModulePath.empty() &&
                               extract_pe_codeview_rsds(expectedModulePath, expectedCv);
    // Validate PDB GUID + Age against the target module's CodeView RSDS
    // record before loading so a wrong-module PDB is refused fail-closed (BUG F6).
    if (hasExpectedCv) {
        PdbMsfGuidAge pdbInfo{};
        if (!extract_pdb_msf7_guid_age(pdbPath, pdbInfo) ||
            memcmp(&pdbInfo.guid, &expectedCv.guid, sizeof(GUID)) != 0 ||
            pdbInfo.age < expectedCv.age) {
            if (error) *error = "PDB does not match module: GUID/age mismatch";
            return false;
        }
    }

    std::lock_guard<std::mutex> lk(stateMtx_);
    if (!ensure_initialized_locked(error)) return false;

    {
        std::lock_guard<std::mutex> dlk(g_dbghelpMtx);
        // Unload any prior module at this exact base so reloading replaces cleanly.
        SymUnloadModule64((HANDLE)symHandle_, (DWORD64)baseAddr);
        DWORD64 loadedBase = SymLoadModuleExW((HANDLE)symHandle_, nullptr, pdbPath.c_str(), nullptr,
                                              (DWORD64)baseAddr, (DWORD)imageSize, nullptr, 0);
        if (!loadedBase) {
            DWORD code = GetLastError();
            if (error) *error = "SymLoadModuleExW failed (Windows error " + std::to_string(code) + ")";
            return false;
        }
    }

    loaded_.erase(std::remove_if(loaded_.begin(), loaded_.end(),
                                 [&](const LoadedPdbInfo& m) { return m.base == baseAddr; }),
                  loaded_.end());
    loaded_.push_back({baseAddr, imageSize, pdbPath});
    cache_.clear();
    return true;
}

bool SymbolStore::load_module_auto(const std::wstring& modulePath, uintptr_t baseAddr, uint32_t imageSize,
                                   std::wstring* resolvedPdbOut, std::string* error) {
    if (error) error->clear();
    if (resolvedPdbOut) resolvedPdbOut->clear();
    if (modulePath.empty()) {
        if (error) *error = "module has no on-disk path for PDB discovery";
        return false;
    }

    // 1. Check adjacent <stem>.pdb next to the module binary.
    std::wstring adjacent = modulePath;
    size_t dot = adjacent.find_last_of(L'.');
    size_t slash = adjacent.find_last_of(L"\\/");
    if (dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash))
        adjacent = adjacent.substr(0, dot) + L".pdb";
    else
        adjacent += L".pdb";

    if (GetFileAttributesW(adjacent.c_str()) != INVALID_FILE_ATTRIBUTES) {
        if (load_pdb(adjacent, baseAddr, imageSize, error, modulePath)) {
            if (resolvedPdbOut) *resolvedPdbOut = adjacent;
            return true;
        }
    }

    // 2. Check embedded CodeView RSDS PDB path from PE debug directory.
    std::wstring cvPath;
    if (extract_pe_pdb_path(modulePath, cvPath) &&
        GetFileAttributesW(cvPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
        if (load_pdb(cvPath, baseAddr, imageSize, error, modulePath)) {
            if (resolvedPdbOut) *resolvedPdbOut = cvPath;
            return true;
        }
    }

    if (error && error->empty()) {
        wchar_t envPath[1024] = {};
        DWORD n = GetEnvironmentVariableW(L"_NT_SYMBOL_PATH", envPath, 1024);
        if (n > 0 && n < 1024) {
            std::wstring env(envPath, n);
            if ((env.find(L"http://") != std::wstring::npos || env.find(L"https://") != std::wstring::npos) &&
                GetModuleHandleW(L"symsrv.dll") == nullptr) {
                *error = "symbol server path set in _NT_SYMBOL_PATH, but symsrv.dll is absent - local PDB only";
                return false;
            }
        }
        *error = "no local .pdb found next to module or in CodeView header";
    }
    return false;
}

bool SymbolStore::resolve(uintptr_t addr, SymbolResult& out) const {
    out = SymbolResult{};
    if (!addr) return false;

    std::lock_guard<std::mutex> lk(stateMtx_);
    if (!initialized_ || loaded_.empty()) return false;

    auto it = cache_.find(addr);
    if (it != cache_.end()) {
        out = it->second;
        return out.found;
    }

    // Only query dbghelp if addr falls inside a loaded PDB's address range.
    bool inRange = false;
    for (const auto& m : loaded_) {
        if (addr >= m.base && addr - m.base < m.size) { inRange = true; break; }
    }
    if (!inRange) return false;

    constexpr size_t kMaxSymName = 256;
    std::vector<uint8_t> buf(sizeof(SYMBOL_INFOW) + kMaxSymName * sizeof(wchar_t), 0);
    auto* sym = reinterpret_cast<SYMBOL_INFOW*>(buf.data());
    sym->SizeOfStruct = sizeof(SYMBOL_INFOW);
    sym->MaxNameLen = (ULONG)kMaxSymName;
    DWORD64 disp = 0;

    bool ok = false;
    {
        std::lock_guard<std::mutex> dlk(g_dbghelpMtx);
        ok = SymFromAddrW((HANDLE)symHandle_, (DWORD64)addr, &disp, sym) != FALSE;
    }

    if (ok && sym->NameLen > 0) {
        out.found = true;
        out.name = wide_to_utf8(sym->Name, sym->NameLen);
        out.displacement = disp;
        if (disp == 0) {
            out.formatted = out.name;
        } else {
            char db[32];
            snprintf(db, sizeof(db), "+0x%llX", (unsigned long long)disp);
            out.formatted = out.name + db;
        }
    }

    if (cache_.size() > 65536) cache_.clear();
    cache_[addr] = out;
    return out.found;
}

std::string SymbolStore::format(uintptr_t addr) const {
    SymbolResult r;
    return resolve(addr, r) ? r.formatted : std::string();
}

bool SymbolStore::has_loaded() const {
    std::lock_guard<std::mutex> lk(stateMtx_);
    return !loaded_.empty();
}

std::vector<LoadedPdbInfo> SymbolStore::loaded_modules() const {
    std::lock_guard<std::mutex> lk(stateMtx_);
    return loaded_;
}

void SymbolStore::clear() {
    std::lock_guard<std::mutex> lk(stateMtx_);
    if (initialized_) {
        std::lock_guard<std::mutex> dlk(g_dbghelpMtx);
        SymCleanup((HANDLE)symHandle_);
        initialized_ = false;
    }
    loaded_.clear();
    cache_.clear();
}

} // namespace hx
