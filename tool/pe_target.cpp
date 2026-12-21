// pe_target.cpp — Read-only static PE file Target mode (ADR-039) + non-destructive byte patching (ADR-042).
#include "pe_target.hpp"

#include <imagehlp.h>

#include <algorithm>
#include <cstring>
#include <mutex>

namespace hx {

namespace {

DWORD section_protect(uint32_t ch) noexcept {
    const bool r = (ch & IMAGE_SCN_MEM_READ) != 0;
    const bool w = (ch & IMAGE_SCN_MEM_WRITE) != 0;
    const bool x = (ch & IMAGE_SCN_MEM_EXECUTE) != 0;
    if (x && w) return PAGE_EXECUTE_READWRITE;
    if (x && r) return PAGE_EXECUTE_READ;
    if (x)      return PAGE_EXECUTE;
    if (w)      return PAGE_READWRITE;
    if (r)      return PAGE_READONLY;
    return PAGE_NOACCESS;
}

std::wstring basename_of(const std::wstring& path) {
    size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

struct PeContext {
    std::shared_ptr<PeImageInfo> image;
    HANDLE handle = (HANDLE)(uintptr_t)0x50450001ULL;
    DWORD lastErr = ERROR_SUCCESS;
};

PeContext& ctx_of(void* c) noexcept { return *static_cast<PeContext*>(c); }

HANDLE pe_open_process(void* c, DWORD, BOOL, DWORD pid) noexcept {
    auto& ctx = ctx_of(c);
    if (pid != kPeStaticPid || !ctx.image) {
        ctx.lastErr = ERROR_INVALID_PARAMETER;
        SetLastError(ctx.lastErr);
        return nullptr;
    }
    ctx.lastErr = ERROR_SUCCESS;
    return ctx.handle;
}

BOOL pe_close_handle(void*, HANDLE) noexcept { return TRUE; }
DWORD pe_wait_process(void*, HANDLE) noexcept { return WAIT_TIMEOUT; }
DWORD pe_last_error(void* c) noexcept { return ctx_of(c).lastErr; }

void pe_system_info(void* c, SYSTEM_INFO* si) noexcept {
    *si = {};
    auto& ctx = ctx_of(c);
    si->wProcessorArchitecture = PROCESSOR_ARCHITECTURE_AMD64;
    si->dwPageSize = 4096;
    si->dwAllocationGranularity = 65536;
    if (ctx.image && ctx.image->sizeOfImage > 0) {
        si->lpMinimumApplicationAddress = (LPVOID)ctx.image->imageBase;
        si->lpMaximumApplicationAddress = (LPVOID)(ctx.image->imageBase + ctx.image->sizeOfImage - 1);
    }
}

SIZE_T pe_query_memory(void* c, HANDLE, LPCVOID address, MEMORY_BASIC_INFORMATION* out, SIZE_T len) noexcept {
    auto& ctx = ctx_of(c);
    if (!out || len < sizeof(MEMORY_BASIC_INFORMATION) || !ctx.image) {
        ctx.lastErr = ERROR_INVALID_PARAMETER;
        return 0;
    }
    const auto& img = *ctx.image;
    const uintptr_t addr = (uintptr_t)address;
    const uintptr_t imgStart = img.imageBase;
    const uintptr_t imgEnd = imgStart + img.sizeOfImage;
    if (addr < imgStart || addr >= imgEnd) {
        ctx.lastErr = ERROR_INVALID_PARAMETER;
        return 0;
    }

    *out = {};
    const uintptr_t page = addr & ~(uintptr_t)0xFFF;
    const uint32_t rva = (uint32_t)(page - imgStart);

    // Headers region: [0, firstSectionRva or sizeOfHeaders)
    uint32_t firstSecRva = img.sizeOfHeaders ? ((img.sizeOfHeaders + 0xFFFu) & ~0xFFFu) : 0x1000u;
    for (const auto& s : img.sections) {
        if (s.virtualAddress > 0 && s.virtualAddress < firstSecRva) firstSecRva = s.virtualAddress;
    }
    if (rva < firstSecRva) {
        out->BaseAddress = (PVOID)page;
        out->AllocationBase = (PVOID)imgStart;
        out->AllocationProtect = PAGE_READONLY;
        out->RegionSize = (SIZE_T)(firstSecRva - rva);
        out->State = MEM_COMMIT;
        out->Protect = PAGE_READONLY;
        out->Type = MEM_IMAGE;
        return sizeof(MEMORY_BASIC_INFORMATION);
    }

    for (const auto& s : img.sections) {
        const uint32_t sStart = s.virtualAddress;
        const uint32_t rawSpan = (std::max)(s.virtualSize, s.rawSize);
        const uint32_t sSize = (rawSpan + 0xFFFu) & ~0xFFFu;
        if (sSize == 0) continue;
        const uint32_t sEnd = sStart + sSize > img.sizeOfImage ? img.sizeOfImage : sStart + sSize;
        if (rva >= sStart && rva < sEnd) {
            out->BaseAddress = (PVOID)page;
            out->AllocationBase = (PVOID)imgStart;
            out->AllocationProtect = s.protect;
            out->RegionSize = (SIZE_T)(sEnd - rva);
            out->State = MEM_COMMIT;
            out->Protect = s.protect;
            out->Type = MEM_IMAGE;
            return sizeof(MEMORY_BASIC_INFORMATION);
        }
    }

    // Inter-section gap inside the image: report as reserved/unmapped so scanners skip it.
    uint32_t nextStart = img.sizeOfImage;
    for (const auto& s : img.sections) {
        if (s.virtualAddress > rva && s.virtualAddress < nextStart) nextStart = s.virtualAddress;
    }
    out->BaseAddress = (PVOID)page;
    out->AllocationBase = (PVOID)imgStart;
    out->RegionSize = (SIZE_T)(nextStart - rva);
    out->State = MEM_FREE;
    out->Protect = PAGE_NOACCESS;
    out->Type = 0;
    return sizeof(MEMORY_BASIC_INFORMATION);
}

BOOL pe_read_memory(void* c, HANDLE, LPCVOID address, LPVOID out, SIZE_T size, SIZE_T* readOut) noexcept {
    auto& ctx = ctx_of(c);
    if (readOut) *readOut = 0;
    if (!ctx.image || (!out && size > 0)) {
        ctx.lastErr = ERROR_INVALID_PARAMETER;
        return FALSE;
    }
    if (size == 0) return TRUE;
    const auto& img = *ctx.image;
    const uintptr_t addr = (uintptr_t)address;
    if (addr < img.imageBase || addr >= img.imageBase + img.virtualImage.size()) {
        ctx.lastErr = ERROR_PARTIAL_COPY;
        return FALSE;
    }
    const size_t off = (size_t)(addr - img.imageBase);
    if (size > img.virtualImage.size() - off) {
        ctx.lastErr = ERROR_PARTIAL_COPY;
        return FALSE;
    }
    memcpy(out, img.virtualImage.data() + off, size);
    if (readOut) *readOut = size;
    ctx.lastErr = ERROR_SUCCESS;
    return TRUE;
}

// Fail-closed write/mutation stubs: static PE mode is strictly read-only.
BOOL pe_write_denied(void* c, HANDLE, LPVOID, LPCVOID, SIZE_T, SIZE_T* written) noexcept {
    if (written) *written = 0;
    ctx_of(c).lastErr = ERROR_ACCESS_DENIED;
    SetLastError(ERROR_ACCESS_DENIED);
    return FALSE;
}

BOOL pe_protect_denied(void* c, HANDLE, LPVOID, SIZE_T, DWORD, DWORD*) noexcept {
    ctx_of(c).lastErr = ERROR_ACCESS_DENIED;
    SetLastError(ERROR_ACCESS_DENIED);
    return FALSE;
}

BOOL pe_flush_denied(void* c, HANDLE, LPCVOID, SIZE_T) noexcept {
    ctx_of(c).lastErr = ERROR_ACCESS_DENIED;
    SetLastError(ERROR_ACCESS_DENIED);
    return FALSE;
}

LPVOID pe_alloc_denied(void* c, HANDLE, LPVOID, SIZE_T, DWORD, DWORD) noexcept {
    ctx_of(c).lastErr = ERROR_ACCESS_DENIED;
    SetLastError(ERROR_ACCESS_DENIED);
    return nullptr;
}

BOOL pe_free_denied(void* c, HANDLE, LPVOID, SIZE_T, DWORD) noexcept {
    ctx_of(c).lastErr = ERROR_ACCESS_DENIED;
    SetLastError(ERROR_ACCESS_DENIED);
    return FALSE;
}

BOOL pe_is_wow64(void* c, HANDLE, BOOL* wow64) noexcept {
    auto& ctx = ctx_of(c);
    if (!wow64 || !ctx.image) return FALSE;
    *wow64 = ctx.image->is64 ? FALSE : TRUE;
    return TRUE;
}

std::vector<ModuleEntry> pe_enum_modules(void* c, HANDLE, DWORD) {
    auto& ctx = ctx_of(c);
    std::vector<ModuleEntry> out;
    if (ctx.image) {
        out.push_back({ctx.image->name, ctx.image->imageBase, ctx.image->sizeOfImage, ctx.image->path});
    }
    return out;
}

bool pe_enum_modules_checked(void* c, HANDLE h, DWORD pid, std::vector<ModuleEntry>& out, size_t) {
    out = pe_enum_modules(c, h, pid);
    return !out.empty();
}

} // namespace

bool PeImageInfo::va_to_file_offset(uintptr_t va, uint32_t& outRawOffset) const noexcept {
    if (va < imageBase || va - imageBase >= sizeOfImage) return false;
    const uint32_t rva = (uint32_t)(va - imageBase);
    if (rva < sizeOfHeaders && rva < rawFile.size()) {
        outRawOffset = rva;
        return true;
    }
    for (const auto& s : sections) {
        if (s.rawSize == 0) continue;
        if (rva >= s.virtualAddress && rva - s.virtualAddress < s.rawSize) {
            const uint32_t fileOff = s.rawOffset + (rva - s.virtualAddress);
            if (fileOff < rawFile.size()) {
                outRawOffset = fileOff;
                return true;
            }
        }
    }
    return false;
}

bool load_pe_image_bytes(const std::vector<uint8_t>& fileBytes, const std::wstring& name,
                         PeImageInfo& out, std::string* error) {
    auto fail = [&](const char* why) { if (error) *error = why; return false; };
    if (error) error->clear();
    out = PeImageInfo{};

    if (fileBytes.size() < sizeof(IMAGE_DOS_HEADER)) return fail("file is too small to be a PE image");
    if (fileBytes.size() > kPeMaxFileBytes) return fail("PE file exceeds 512 MiB limit");

    IMAGE_DOS_HEADER dos{};
    memcpy(&dos, fileBytes.data(), sizeof(dos));
    if (dos.e_magic != IMAGE_DOS_SIGNATURE) return fail("missing MZ DOS signature");
    if (dos.e_lfanew < 0 || (uint64_t)dos.e_lfanew + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER) > fileBytes.size())
        return fail("invalid e_lfanew PE header offset");

    const size_t ntOff = (size_t)dos.e_lfanew;
    DWORD sig = 0;
    memcpy(&sig, fileBytes.data() + ntOff, sizeof(sig));
    if (sig != IMAGE_NT_SIGNATURE) return fail("missing PE\\0\\0 signature");

    IMAGE_FILE_HEADER fh{};
    memcpy(&fh, fileBytes.data() + ntOff + sizeof(DWORD), sizeof(fh));
    if (fh.Machine != IMAGE_FILE_MACHINE_AMD64 && fh.Machine != IMAGE_FILE_MACHINE_I386)
        return fail("unsupported PE machine architecture (only x64 and x86 are supported)");
    const size_t optOff = ntOff + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER);
    if (fh.SizeOfOptionalHeader < sizeof(WORD) || optOff + fh.SizeOfOptionalHeader > fileBytes.size())
        return fail("truncated PE optional header");

    WORD magic = 0;
    memcpy(&magic, fileBytes.data() + optOff, sizeof(magic));

    IMAGE_DATA_DIRECTORY secDir{};
    IMAGE_DATA_DIRECTORY clrDir{};
    if (magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        if (fh.SizeOfOptionalHeader < offsetof(IMAGE_OPTIONAL_HEADER64, DataDirectory))
            return fail("truncated PE32+ optional header");
        IMAGE_OPTIONAL_HEADER64 opt{};
        const size_t copyN = (std::min)(sizeof(opt), (size_t)fh.SizeOfOptionalHeader);
        memcpy(&opt, fileBytes.data() + optOff, copyN);
        out.is64 = true;
        out.imageBase = (uintptr_t)opt.ImageBase;
        out.sizeOfImage = opt.SizeOfImage;
        out.sizeOfHeaders = opt.SizeOfHeaders;
        out.entryPointRva = opt.AddressOfEntryPoint;
        out.checkSum = opt.CheckSum;
        if (opt.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_SECURITY)
            secDir = opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_SECURITY];
        if (opt.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR)
            clrDir = opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR];
    } else if (magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
        if (fh.SizeOfOptionalHeader < offsetof(IMAGE_OPTIONAL_HEADER32, DataDirectory))
            return fail("truncated PE32 optional header");
        IMAGE_OPTIONAL_HEADER32 opt{};
        const size_t copyN = (std::min)(sizeof(opt), (size_t)fh.SizeOfOptionalHeader);
        memcpy(&opt, fileBytes.data() + optOff, copyN);
        out.is64 = false;
        out.imageBase = (uintptr_t)opt.ImageBase;
        out.sizeOfImage = opt.SizeOfImage;
        out.sizeOfHeaders = opt.SizeOfHeaders;
        out.entryPointRva = opt.AddressOfEntryPoint;
        out.checkSum = opt.CheckSum;
        if (opt.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_SECURITY)
            secDir = opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_SECURITY];
        if (opt.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR)
            clrDir = opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR];
    } else {
        return fail("unsupported PE optional header magic");
    }

    if (out.imageBase == 0) out.imageBase = out.is64 ? 0x140000000ULL : 0x00400000ULL;
    if (out.sizeOfImage < 0x1000u || out.sizeOfImage > kPeMaxImageBytes)
        return fail("PE SizeOfImage is invalid or exceeds 1 GiB limit");
    if (out.imageBase > UINTPTR_MAX - out.sizeOfImage)
        return fail("PE ImageBase + SizeOfImage overflows address space");

    out.timeDateStamp = fh.TimeDateStamp;
    out.isClr = (clrDir.VirtualAddress != 0 && clrDir.Size != 0);
    out.hasAuthenticode = (secDir.VirtualAddress != 0 && secDir.Size != 0);
    out.securityDirOffset = secDir.VirtualAddress;
    out.securityDirSize = secDir.Size;
    out.name = basename_of(name);
    out.path = name;

    const size_t secTableOff = optOff + fh.SizeOfOptionalHeader;
    if ((uint64_t)fh.NumberOfSections > 512) return fail("too many PE sections");
    if (secTableOff + (size_t)fh.NumberOfSections * sizeof(IMAGE_SECTION_HEADER) > fileBytes.size())
        return fail("truncated PE section table");

    out.virtualImage.assign(out.sizeOfImage, 0);
    const size_t hdrCopy = (std::min)((size_t)out.sizeOfHeaders, (std::min)(fileBytes.size(), (size_t)out.sizeOfImage));
    if (hdrCopy > 0) memcpy(out.virtualImage.data(), fileBytes.data(), hdrCopy);

    out.sections.reserve(fh.NumberOfSections);
    for (WORD i = 0; i < fh.NumberOfSections; ++i) {
        IMAGE_SECTION_HEADER sh{};
        memcpy(&sh, fileBytes.data() + secTableOff + i * sizeof(IMAGE_SECTION_HEADER), sizeof(sh));
        char sname[9] = {};
        memcpy(sname, sh.Name, 8);
        PeSectionInfo sec;
        sec.name = sname;
        sec.virtualAddress = sh.VirtualAddress;
        sec.virtualSize = sh.Misc.VirtualSize;
        sec.rawOffset = sh.PointerToRawData;
        sec.rawSize = sh.SizeOfRawData;
        sec.characteristics = sh.Characteristics;
        sec.protect = section_protect(sh.Characteristics);

        if (sec.rawSize > 0 && sec.virtualAddress < out.sizeOfImage) {
            if (sec.rawOffset < fileBytes.size()) {
                const size_t availFile = fileBytes.size() - sec.rawOffset;
                const size_t availImg = out.sizeOfImage - sec.virtualAddress;
                const size_t n = (std::min)((size_t)sec.rawSize, (std::min)(availFile, availImg));
                if (n > 0) memcpy(out.virtualImage.data() + sec.virtualAddress, fileBytes.data() + sec.rawOffset, n);
            }
        }
        out.sections.push_back(std::move(sec));
    }

    out.rawFile = fileBytes;
    return true;
}

namespace {

// Detect Windows catalog-signed binaries (e.g. C:\Windows\System32\notepad.exe)
// offline via wintrust.dll without adding a static link dependency.
bool has_windows_catalog_signature(HANDLE hFile) {
    if (hFile == INVALID_HANDLE_VALUE) return false;
    HMODULE wt = GetModuleHandleW(L"wintrust.dll");
    bool loadedHere = false;
    if (!wt) {
        wt = LoadLibraryW(L"wintrust.dll");
        loadedHere = (wt != nullptr);
    }
    if (!wt) return false;

    using HCATADMIN_T = HANDLE;
    using HCATINFO_T  = HANDLE;
    using FnAcquire2  = BOOL(WINAPI*)(HCATADMIN_T*, const GUID*, PCWSTR, const void*, DWORD);
    using FnHash2     = BOOL(WINAPI*)(HCATADMIN_T, HANDLE, DWORD*, BYTE*, DWORD);
    using FnEnum      = HCATINFO_T(WINAPI*)(HCATADMIN_T, BYTE*, DWORD, DWORD, HCATINFO_T*);
    using FnRelCat    = BOOL(WINAPI*)(HCATADMIN_T, HCATINFO_T, DWORD);
    using FnRelAdmin  = BOOL(WINAPI*)(HCATADMIN_T, DWORD);

    auto pAcquire2 = reinterpret_cast<FnAcquire2>(GetProcAddress(wt, "CryptCATAdminAcquireContext2"));
    auto pHash2    = reinterpret_cast<FnHash2>(GetProcAddress(wt, "CryptCATAdminCalcHashFromFileHandle2"));
    auto pEnum     = reinterpret_cast<FnEnum>(GetProcAddress(wt, "CryptCATAdminEnumCatalogFromHash"));
    auto pRelCat   = reinterpret_cast<FnRelCat>(GetProcAddress(wt, "CryptCATAdminReleaseCatalogContext"));
    auto pRelAdmin = reinterpret_cast<FnRelAdmin>(GetProcAddress(wt, "CryptCATAdminReleaseContext"));

    bool found = false;
    if (pAcquire2 && pHash2 && pEnum && pRelCat && pRelAdmin) {
        HCATADMIN_T admin = nullptr;
        if (pAcquire2(&admin, nullptr, L"SHA256", nullptr, 0) && admin) {
            DWORD hashLen = 0;
            pHash2(admin, hFile, &hashLen, nullptr, 0);
            if (hashLen > 0 && hashLen <= 128) {
                std::vector<BYTE> hash(hashLen);
                if (pHash2(admin, hFile, &hashLen, hash.data(), 0)) {
                    HCATINFO_T cat = pEnum(admin, hash.data(), hashLen, 0, nullptr);
                    if (cat) {
                        found = true;
                        pRelCat(admin, cat, 0);
                    }
                }
            }
            pRelAdmin(admin, 0);
        }
    }
    if (loadedHere) FreeLibrary(wt);
    return found;
}

} // namespace

bool load_pe_image(const std::wstring& path, PeImageInfo& out, std::string* error) {
    if (error) error->clear();
    if (path.empty()) { if (error) *error = "empty PE file path"; return false; }
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (error) *error = "could not open PE file (Windows error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || (uint64_t)sz.QuadPart > kPeMaxFileBytes) {
        CloseHandle(h);
        if (error) *error = "PE file size is invalid or exceeds 512 MiB limit";
        return false;
    }
    std::vector<uint8_t> bytes((size_t)sz.QuadPart);
    size_t done = 0;
    while (done < bytes.size()) {
        DWORD chunk = (DWORD)(std::min)((size_t)(4u << 20), bytes.size() - done), got = 0;
        if (!ReadFile(h, bytes.data() + done, chunk, &got, nullptr) || got == 0) {
            CloseHandle(h);
            if (error) *error = "incomplete PE file read";
            return false;
        }
        done += got;
    }
    const bool parsed = load_pe_image_bytes(bytes, path, out, error);
    if (parsed && !out.hasAuthenticode) {
        // Also detect Windows catalog signatures (e.g. inbox system binaries).
        LARGE_INTEGER zero{};
        SetFilePointerEx(h, zero, nullptr, FILE_BEGIN);
        if (has_windows_catalog_signature(h)) out.hasAuthenticode = true;
    }
    CloseHandle(h);
    return parsed;
}

TargetOps make_pe_target_ops(std::shared_ptr<PeImageInfo> image) {
    auto ctx = std::make_shared<PeContext>();
    ctx->image = std::move(image);

    TargetOps ops{};
    ops.context = ctx;
    ops.open_process = &pe_open_process;
    ops.close_handle = &pe_close_handle;
    ops.wait_process = &pe_wait_process;
    ops.last_error = &pe_last_error;
    ops.system_info = &pe_system_info;
    ops.native_system_info = &pe_system_info;
    ops.query_memory = &pe_query_memory;
    ops.protect_memory = &pe_protect_denied;
    ops.read_memory = &pe_read_memory;
    ops.write_memory = &pe_write_denied;
    ops.flush_cache = &pe_flush_denied;
    ops.alloc_memory = &pe_alloc_denied;
    ops.free_memory = &pe_free_denied;
    ops.is_wow64 = &pe_is_wow64;
    // Thread control and debugger are intentionally nullptr: static PE mode
    // cannot execute thread-stopped writes, Find Writes, or runtime injection.
    ops.enumerate_threads = nullptr;
    ops.open_thread = nullptr;
    ops.suspend_thread = nullptr;
    ops.resume_thread = nullptr;
    ops.get_thread_context = nullptr;
    ops.thread_exit_code = nullptr;
    ops.enumerate_modules = &pe_enum_modules;
    ops.enumerate_modules_checked = &pe_enum_modules_checked;
    ops.debugger = nullptr;
    return ops;
}

namespace {
std::mutex g_imagehlpMtx;

std::wstring canonical_full_path(const std::wstring& p) {
    if (p.empty()) return {};
    wchar_t buf[MAX_PATH * 4] = {};
    DWORD n = GetFullPathNameW(p.c_str(), (DWORD)(sizeof(buf) / sizeof(buf[0])), buf, nullptr);
    if (!n || n >= sizeof(buf) / sizeof(buf[0])) return p;
    std::wstring out(buf, n);
    for (wchar_t& ch : out) ch = (wchar_t)towlower(ch);
    return out;
}
} // namespace

bool stage_pe_patch(PeImageInfo& img, uintptr_t va, const std::vector<uint8_t>& newBytes,
                    const std::string& note, std::string* error) {
    if (error) error->clear();
    if (newBytes.empty()) { if (error) *error = "patch bytes cannot be empty"; return false; }
    if (va < img.imageBase || va - img.imageBase > img.virtualImage.size() ||
        newBytes.size() > img.virtualImage.size() - (size_t)(va - img.imageBase)) {
        if (error) *error = "patch range lies outside PE virtual image";
        return false;
    }
    uint32_t startFileOff = 0;
    if (!img.va_to_file_offset(va, startFileOff)) {
        if (error) *error = "address is in unbacked BSS or outside file-backed PE sections";
        return false;
    }
    // Verify every byte in the patch maps contiguously in rawFile.
    for (size_t i = 0; i < newBytes.size(); ++i) {
        uint32_t foff = 0;
        if (!img.va_to_file_offset(va + i, foff) || foff != startFileOff + i || foff >= img.rawFile.size()) {
            if (error) *error = "patch spans non-contiguous or unbacked PE section bytes";
            return false;
        }
    }
    const size_t imgOff = (size_t)(va - img.imageBase);
    PeStagedPatch rec;
    rec.va = va;
    rec.fileOffset = startFileOff;
    rec.original.assign(img.virtualImage.begin() + imgOff,
                        img.virtualImage.begin() + imgOff + newBytes.size());
    rec.patched = newBytes;
    rec.note = note;
    memcpy(img.virtualImage.data() + imgOff, newBytes.data(), newBytes.size());
    img.stagedPatches.push_back(std::move(rec));
    return true;
}

bool undo_last_pe_patch(PeImageInfo& img, std::string* error) {
    if (error) error->clear();
    if (img.stagedPatches.empty()) {
        if (error) *error = "no staged PE patches to undo";
        return false;
    }
    const PeStagedPatch rec = std::move(img.stagedPatches.back());
    img.stagedPatches.pop_back();
    const size_t imgOff = (size_t)(rec.va - img.imageBase);
    if (imgOff + rec.original.size() <= img.virtualImage.size())
        memcpy(img.virtualImage.data() + imgOff, rec.original.data(), rec.original.size());
    return true;
}

void undo_all_pe_patches(PeImageInfo& img) {
    while (!img.stagedPatches.empty()) {
        undo_last_pe_patch(img, nullptr);
    }
}

bool save_patched_pe_copy(const PeImageInfo& img, const std::wstring& destPath,
                          uint32_t* outOldChecksum, uint32_t* outNewChecksum,
                          bool* outSignedWarning, std::string* error) {
    if (error) error->clear();
    if (outOldChecksum) *outOldChecksum = img.checkSum;
    if (outNewChecksum) *outNewChecksum = img.checkSum;
    if (outSignedWarning) *outSignedWarning = img.hasAuthenticode;

    if (destPath.empty()) { if (error) *error = "destination path is empty"; return false; }
    if (img.rawFile.empty()) { if (error) *error = "no source PE bytes loaded"; return false; }
    if (!img.path.empty() && canonical_full_path(destPath) == canonical_full_path(img.path)) {
        if (error) *error = "refused: cannot overwrite the source PE file in place - choose a new filename";
        return false;
    }

    std::vector<uint8_t> out = img.rawFile;
    for (const auto& p : img.stagedPatches) {
        if ((uint64_t)p.fileOffset + p.patched.size() > out.size()) {
            if (error) *error = "staged patch offset exceeds file bounds";
            return false;
        }
        memcpy(out.data() + p.fileOffset, p.patched.data(), p.patched.size());
    }

    // Recompute OptionalHeader.CheckSum via imagehlp CheckSumMappedFile (single-threaded).
    DWORD headerSum = 0, computedSum = 0;
    {
        std::lock_guard<std::mutex> lk(g_imagehlpMtx);
        PIMAGE_NT_HEADERS nt = CheckSumMappedFile(out.data(), (DWORD)out.size(), &headerSum, &computedSum);
        if (!nt) {
            if (error) *error = "CheckSumMappedFile failed (Windows error " + std::to_string(GetLastError()) + ")";
            return false;
        }
        if (nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC)
            reinterpret_cast<PIMAGE_NT_HEADERS64>(nt)->OptionalHeader.CheckSum = computedSum;
        else if (nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC)
            reinterpret_cast<PIMAGE_NT_HEADERS32>(nt)->OptionalHeader.CheckSum = computedSum;
    }
    if (outOldChecksum) *outOldChecksum = headerSum;
    if (outNewChecksum) *outNewChecksum = computedSum;

    // Atomic write: <destPath>.tmp -> FlushFileBuffers -> MoveFileExW.
    const std::wstring tempPath = destPath + L".tmp";
    HANDLE h = CreateFileW(tempPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (error) *error = "could not create output file (Windows error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    size_t done = 0;
    bool ok = true;
    while (done < out.size()) {
        DWORD chunk = (DWORD)(std::min)((size_t)(4u << 20), out.size() - done), put = 0;
        if (!WriteFile(h, out.data() + done, chunk, &put, nullptr) || put != chunk) { ok = false; break; }
        done += put;
    }
    if (ok) FlushFileBuffers(h);
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(tempPath.c_str());
        if (error) *error = "write failed while saving patched PE copy";
        return false;
    }
    if (!MoveFileExW(tempPath.c_str(), destPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DWORD code = GetLastError();
        DeleteFileW(tempPath.c_str());
        if (error) *error = "atomic rename failed (Windows error " + std::to_string(code) + ")";
        return false;
    }
    return true;
}

} // namespace hx
