// symbol_store.cpp — Thread-safe local PDB symbol loader via dbghelp (ADR-040).
#include "symbol_store.hpp"

#include <windows.h>
#include <dbghelp.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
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
    if (!initialized_ && external_.empty()) return false;
    if (loaded_.empty() && external_.empty()) return false;

    auto it = cache_.find(addr);
    if (it != cache_.end()) {
        out = it->second;
        return out.found;
    }

    // 1. Check imported external symbol tables (.map / Ghidra JSON / Il2CppDumper script.json).
    for (const auto& ext : external_) {
        if (addr < ext.base || addr - ext.base >= ext.size || ext.symbols.empty()) continue;
        const uint32_t rva = (uint32_t)(addr - ext.base);
        auto ub = std::upper_bound(ext.symbols.begin(), ext.symbols.end(), rva,
                                   [](uint32_t v, const ExternalSymbol& s) { return v < s.rva; });
        if (ub != ext.symbols.begin()) {
            --ub;
            const uint64_t disp = (uint64_t)(rva - ub->rva);
            if (disp < 0x10000u) { // cap displacement at 64 KiB to avoid wildly unrelated matches
                out.found = true;
                out.name = ub->name;
                out.displacement = disp;
                if (disp == 0) {
                    out.formatted = out.name;
                } else {
                    char db[32];
                    snprintf(db, sizeof(db), "+0x%llX", (unsigned long long)disp);
                    out.formatted = out.name + db;
                }
                if (cache_.size() > 65536) cache_.clear();
                cache_[addr] = out;
                return true;
            }
        }
    }

    if (!initialized_ || loaded_.empty()) return false;

    // 2. Only query dbghelp if addr falls inside a loaded PDB's address range.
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

namespace {

constexpr size_t kMaxExtSymFileBytes = 32u << 20;
constexpr size_t kMaxExtSymbols = 500000;

bool read_bounded_file(const std::wstring& path, std::string& out, std::string* error) {
    out.clear();
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (error) *error = "symbol file not found or unreadable";
        return false;
    }
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || (uint64_t)sz.QuadPart > kMaxExtSymFileBytes) {
        CloseHandle(h);
        if (error) *error = "symbol file is empty or exceeds 32 MiB limit";
        return false;
    }
    out.resize((size_t)sz.QuadPart);
    size_t done = 0;
    while (done < out.size()) {
        DWORD chunk = (DWORD)(std::min)((size_t)(4u << 20), out.size() - done), got = 0;
        if (!ReadFile(h, out.data() + done, chunk, &got, nullptr) || got == 0) {
            CloseHandle(h);
            if (error) *error = "incomplete symbol file read";
            return false;
        }
        done += got;
    }
    CloseHandle(h);
    return true;
}

bool parse_hex_or_dec_u64(const std::string& s, uint64_t& out) {
    if (s.empty()) return false;
    const char* p = s.c_str();
    while (*p && std::isspace((unsigned char)*p)) ++p;
    if (!*p) return false;
    int base = 10;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) { base = 16; p += 2; }
    else {
        // If it contains hex letters A-F, parse as hex.
        for (const char* q = p; *q && !std::isspace((unsigned char)*q); ++q) {
            if ((*q >= 'a' && *q <= 'f') || (*q >= 'A' && *q <= 'F')) { base = 16; break; }
        }
    }
    char* end = nullptr;
    unsigned long long v = strtoull(p, &end, base);
    if (end == p) return false;
    out = (uint64_t)v;
    return true;
}

// Parse a JSON string token starting at `pos` (pointing at opening '"').
bool parse_json_str(const std::string& src, size_t& pos, std::string& out) {
    out.clear();
    if (pos >= src.size() || src[pos] != '"') return false;
    ++pos;
    while (pos < src.size()) {
        char c = src[pos++];
        if (c == '"') return true;
        if (c == '\\' && pos < src.size()) {
            char e = src[pos++];
            switch (e) {
                case '"': case '\\': case '/': out.push_back(e); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                default: out.push_back(e); break;
            }
        } else {
            out.push_back(c);
        }
    }
    return false;
}

void skip_ws(const std::string& src, size_t& pos) {
    while (pos < src.size() && std::isspace((unsigned char)src[pos])) ++pos;
}

void finalize_external_table(std::vector<ExternalSymbol>& syms) {
    std::sort(syms.begin(), syms.end(), [](const ExternalSymbol& a, const ExternalSymbol& b) {
        return a.rva < b.rva;
    });
    syms.erase(std::unique(syms.begin(), syms.end(), [](const ExternalSymbol& a, const ExternalSymbol& b) {
        return a.rva == b.rva;
    }), syms.end());
}

} // namespace

bool SymbolStore::load_map_file(const std::wstring& mapPath, uintptr_t baseAddr, uint32_t imageSize,
                                size_t* countOut, std::string* error) {
    if (error) error->clear();
    if (countOut) *countOut = 0;
    if (!baseAddr || !imageSize) {
        if (error) *error = "symbol import requires nonzero BaseOfDll and DllSize";
        return false;
    }
    std::string text;
    if (!read_bounded_file(mapPath, text, error)) return false;

    uint64_t preferredBase = 0;
    std::vector<ExternalSymbol> syms;
    size_t pos = 0;
    while (pos < text.size() && syms.size() < kMaxExtSymbols) {
        size_t nl = text.find('\n', pos);
        std::string line = text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        pos = (nl == std::string::npos) ? text.size() : nl + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
            line.pop_back();
        size_t s = 0;
        while (s < line.size() && (line[s] == ' ' || line[s] == '\t')) ++s;
        if (s >= line.size()) continue;
        line = line.substr(s);

        // MSVC header: "Preferred load address is 0000000140000000"
        if (line.rfind("Preferred load address is", 0) == 0) {
            size_t sp = line.find_last_of(" \t");
            if (sp != std::string::npos) {
                char* end = nullptr;
                unsigned long long v = strtoull(line.c_str() + sp + 1, &end, 16);
                if (end != line.c_str() + sp + 1) preferredBase = (uint64_t)v;
            }
            continue;
        }

        // Match "<hex4>:<hex8>  <name>  [<rvaPlusBase>]"
        if (line.size() < 12 || line[4] != ':') continue;
        bool hexPrefix = true;
        for (int k = 0; k < 4; ++k) if (!std::isxdigit((unsigned char)line[k])) hexPrefix = false;
        if (!hexPrefix) continue;

        char* offEnd = nullptr;
        unsigned long long secOff = strtoull(line.c_str() + 5, &offEnd, 16);
        if (offEnd == line.c_str() + 5 || (*offEnd != ' ' && *offEnd != '\t')) continue;

        const char* p = offEnd;
        while (*p == ' ' || *p == '\t') ++p;
        if (!*p) continue;
        const char* nameStart = p;
        while (*p && *p != ' ' && *p != '\t' && *p != ';') ++p;
        std::string name(nameStart, (size_t)(p - nameStart));
        if (name.empty() || name.size() > 256) continue;

        // Optional third token: Rva+Base hex address (MSVC linker .map).
        uint64_t rva = 0;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p && std::isxdigit((unsigned char)*p)) {
            char* vaEnd = nullptr;
            unsigned long long va = strtoull(p, &vaEnd, 16);
            if (vaEnd != p && (*vaEnd == '\0' || *vaEnd == ' ' || *vaEnd == '\t')) {
                if (preferredBase && va >= preferredBase && va - preferredBase < imageSize)
                    rva = va - preferredBase;
                else if (va >= baseAddr && va - baseAddr < imageSize)
                    rva = va - baseAddr;
                else if (va < imageSize)
                    rva = va;
            }
        }
        if (rva == 0) {
            // HexForge Export .map or section-relative fallback (0001:offset).
            if (secOff < imageSize) rva = secOff;
        }
        if (rva > 0 && rva < imageSize) {
            syms.push_back({(uint32_t)rva, std::move(name)});
        }
    }

    if (syms.empty()) {
        if (error) *error = "no valid symbols found in .map file";
        return false;
    }
    finalize_external_table(syms);
    if (countOut) *countOut = syms.size();

    std::lock_guard<std::mutex> lk(stateMtx_);
    external_.erase(std::remove_if(external_.begin(), external_.end(),
                                   [&](const LoadedExternalSymbols& e) { return e.base == baseAddr; }),
                    external_.end());
    external_.push_back({baseAddr, imageSize, mapPath, std::move(syms)});
    cache_.clear();
    return true;
}

bool SymbolStore::load_json_symbols(const std::wstring& jsonPath, uintptr_t baseAddr, uint32_t imageSize,
                                    size_t* countOut, std::string* error) {
    if (error) error->clear();
    if (countOut) *countOut = 0;
    if (!baseAddr || !imageSize) {
        if (error) *error = "symbol import requires nonzero BaseOfDll and DllSize";
        return false;
    }
    std::string src;
    if (!read_bounded_file(jsonPath, src, error)) return false;

    size_t first = 0;
    skip_ws(src, first);
    if (first >= src.size() || (src[first] != '{' && src[first] != '[')) {
        if (error) *error = "file is not a valid JSON symbol export";
        return false;
    }

    // Stream-scan JSON objects {...} collecting (name, rva/offset/address) pairs.
    // Supports Ghidra/IDA JSON symbol arrays and Il2CppDumper script.json.
    std::vector<ExternalSymbol> syms;
    size_t pos = first;
    while (pos < src.size() && syms.size() < kMaxExtSymbols) {
        size_t objStart = src.find('{', pos);
        if (objStart == std::string::npos) break;
        pos = objStart + 1;

        std::string symName;
        uint64_t symVal = 0;
        bool hasVal = false;
        bool valIsRva = false;

        int depth = 1;
        while (pos < src.size() && depth > 0) {
            skip_ws(src, pos);
            if (pos >= src.size()) break;
            char c = src[pos];
            if (c == '}') { ++pos; --depth; break; }
            if (c == '{') { ++pos; ++depth; continue; }
            if (c == ',' || c == '[' || c == ']') { ++pos; continue; }
            if (c != '"') { ++pos; continue; }

            std::string key;
            if (!parse_json_str(src, pos, key)) break;
            skip_ws(src, pos);
            if (pos >= src.size() || src[pos] != ':') continue;
            ++pos;
            skip_ws(src, pos);
            if (pos >= src.size()) break;

            // If value is an array/object (e.g. "ScriptMethod": [...]), descend into it!
            if (src[pos] == '[' || src[pos] == '{') {
                if (depth == 1) {
                    // Outer wrapper object (like Il2CppDumper script.json): break out so
                    // inner objects are parsed directly.
                    break;
                }
                ++pos;
                continue;
            }

            std::string valStr;
            if (src[pos] == '"') {
                if (!parse_json_str(src, pos, valStr)) break;
            } else {
                size_t vs = pos;
                while (pos < src.size() && src[pos] != ',' && src[pos] != '}' && src[pos] != ']' &&
                       !std::isspace((unsigned char)src[pos]))
                    ++pos;
                valStr = src.substr(vs, pos - vs);
            }

            if (depth == 1) {
                if (key == "name" || key == "Name" || key == "symbol") {
                    if (valStr.size() <= 256) symName = std::move(valStr);
                } else if (key == "rva" || key == "RVA" || key == "offset" || key == "Offset") {
                    if (parse_hex_or_dec_u64(valStr, symVal)) { hasVal = true; valIsRva = true; }
                } else if (key == "address" || key == "Address" || key == "va" || key == "VA") {
                    if (!hasVal && parse_hex_or_dec_u64(valStr, symVal)) { hasVal = true; valIsRva = false; }
                }
            }
        }

        if (!symName.empty() && hasVal) {
            uint64_t rva = 0;
            if (valIsRva) {
                rva = symVal;
            } else if (symVal >= baseAddr && symVal - baseAddr < imageSize) {
                rva = symVal - baseAddr;
            } else if (symVal < imageSize) {
                rva = symVal; // Il2CppDumper script.json "Address" is a module RVA
            }
            if (rva > 0 && rva < imageSize) {
                syms.push_back({(uint32_t)rva, std::move(symName)});
            }
        }
    }

    if (syms.empty()) {
        if (error) *error = "no valid symbols found in JSON file (expected name + rva/address fields)";
        return false;
    }
    finalize_external_table(syms);
    if (countOut) *countOut = syms.size();

    std::lock_guard<std::mutex> lk(stateMtx_);
    external_.erase(std::remove_if(external_.begin(), external_.end(),
                                   [&](const LoadedExternalSymbols& e) { return e.base == baseAddr; }),
                    external_.end());
    external_.push_back({baseAddr, imageSize, jsonPath, std::move(syms)});
    cache_.clear();
    return true;
}

bool SymbolStore::load_external_symbols(const std::wstring& path, uintptr_t baseAddr, uint32_t imageSize,
                                        size_t* countOut, std::string* error) {
    std::wstring low = path;
    for (wchar_t& c : low) c = (wchar_t)towlower(c);
    if (low.size() >= 5 && low.compare(low.size() - 5, 5, L".json") == 0)
        return load_json_symbols(path, baseAddr, imageSize, countOut, error);
    return load_map_file(path, baseAddr, imageSize, countOut, error);
}

std::vector<ExternalSymbol> SymbolStore::external_symbols_for(uintptr_t baseAddr) const {
    std::lock_guard<std::mutex> lk(stateMtx_);
    for (const auto& e : external_) {
        if (e.base == baseAddr) return e.symbols;
    }
    return {};
}

std::string SymbolStore::format(uintptr_t addr) const {
    SymbolResult r;
    return resolve(addr, r) ? r.formatted : std::string();
}

bool SymbolStore::has_loaded() const {
    std::lock_guard<std::mutex> lk(stateMtx_);
    return !loaded_.empty() || !external_.empty();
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
    external_.clear();
    cache_.clear();
}

} // namespace hx
