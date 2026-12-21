// backend.cpp — Win32 implementation of the Hexforge native tool backend.
#include "backend.hpp"
#include "umf/umf_ptrmath.h"

#include <tlhelp32.h>
#include <psapi.h>
#include <cmath>
#include <charconv>
#include <cstring>
#include <algorithm>
#include <array>
#include <functional>
#include <optional>
#include <new>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <immintrin.h>
#include <intrin.h>

namespace hx {

// Bounded number of fresh reservations a caller may make after an acquisition
// failed purely on thread churn. Each attempt is a new attach: it cannot reuse a
// suspended thread set or a stale event, and it is capped so a persistent fault
// becomes an explicit refusal instead of a loop.
constexpr int kAcquireAttempts = 3;

size_t type_size(ScanType t) {
    switch (t) {
        case ScanType::I8: return 1;
        case ScanType::I16: return 2;
        case ScanType::I32: return 4;
        case ScanType::I64: return 8;
        case ScanType::F32: return 4;
        case ScanType::F64: return 8;
    }
    return 4;
}

const char* protect_name(uint32_t p) {
    uint32_t base = p & 0xFF;
    switch (base) {
        case PAGE_NOACCESS: return "---";
        case PAGE_READONLY: return "R--";
        case PAGE_READWRITE: return "RW-";
        case PAGE_WRITECOPY: return "RWC";
        case PAGE_EXECUTE: return "--X";
        case PAGE_EXECUTE_READ: return "R-X";
        case PAGE_EXECUTE_READWRITE: return "RWX";
        case PAGE_EXECUTE_WRITECOPY: return "RWCX";
        default: return "?";
    }
}

static bool is_readable(uint32_t protect) {
    if (protect & PAGE_GUARD) return false;
    uint32_t b = protect & 0xFF;
    return b == PAGE_READONLY || b == PAGE_READWRITE || b == PAGE_WRITECOPY ||
           b == PAGE_EXECUTE_READ || b == PAGE_EXECUTE_READWRITE || b == PAGE_EXECUTE_WRITECOPY;
}

static bool is_writable(uint32_t protect) {
    if (protect & PAGE_GUARD) return false;
    uint32_t b = protect & 0xFF;
    return b == PAGE_READWRITE || b == PAGE_WRITECOPY || b == PAGE_EXECUTE_READWRITE ||
           b == PAGE_EXECUTE_WRITECOPY;
}

// Code-bearing regions. A signature only makes sense against executable memory,
// and restricting to it keeps a uniqueness check from matching data that happens
// to contain the same bytes.
static bool is_executable(uint32_t protect) {
    if (protect & PAGE_GUARD) return false;
    uint32_t b = protect & 0xFF;
    return b == PAGE_EXECUTE || b == PAGE_EXECUTE_READ || b == PAGE_EXECUTE_READWRITE ||
           b == PAGE_EXECUTE_WRITECOPY;
}

std::vector<ProcEntry> list_processes() {
    std::vector<ProcEntry> out;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    PROCESSENTRY32W e;
    e.dwSize = sizeof(e);
    if (Process32FirstW(snap, &e)) {
        do {
            if (e.th32ProcessID != 0)
                out.push_back({e.th32ProcessID, e.szExeFile});
        } while (Process32NextW(snap, &e));
    }
    CloseHandle(snap);
    return out;
}

bool enable_debug_privilege() {
    HANDLE tok;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok))
        return false;
    LUID luid;
    bool ok = false;
    if (LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &luid)) {
        TOKEN_PRIVILEGES tp{};
        tp.PrivilegeCount = 1;
        tp.Privileges[0].Luid = luid;
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        SetLastError(ERROR_SUCCESS);
        ok = AdjustTokenPrivileges(tok, FALSE, &tp, sizeof(tp), nullptr, nullptr) &&
             GetLastError() == ERROR_SUCCESS;
    }
    CloseHandle(tok);
    return ok;
}

std::vector<uint32_t> runtime_pids() {
    std::vector<uint32_t> out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(L"\\\\.\\pipe\\umf-studio-*", &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        std::wstring name = fd.cFileName;          // "umf-studio-<pid>"
        size_t dash = name.find_last_of(L'-');
        if (dash != std::wstring::npos) {
            uint32_t pid = (uint32_t)wcstoul(name.c_str() + dash + 1, nullptr, 10);
            if (pid) out.push_back(pid);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return out;
}

bool is_elevated() {
    HANDLE tok;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
    TOKEN_ELEVATION el{};
    DWORD n = 0;
    bool ok = GetTokenInformation(tok, TokenElevation, &el, sizeof(el), &n) && el.TokenIsElevated;
    CloseHandle(tok);
    return ok;
}

std::wstring runtime_dll_path() {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring p(exe);
    size_t slash = p.find_last_of(L"\\/");
    if (slash != std::wstring::npos) p.resize(slash + 1);
    p += L"umf_runtime.dll";
    return p;
}

namespace {
bool memory_admission_clean(DWORD pid, const void* realm, std::string& error);

bool native_modules_checked(void*, HANDLE process, DWORD, std::vector<ModuleEntry>& out, size_t cap) {
    constexpr size_t limit = 4096;
    if (!cap || cap > limit) {
        SetLastError(ERROR_PARTIAL_COPY);
        return false;
    }
    // This runs inside the debugger-attach path (Watch start -> reserve_debugger
    // -> modules), where deep UI/selftest call chains can leave very little
    // stack. Two 4096-entry HMODULE snapshots are 64 KiB; as stack arrays they
    // exhausted the thread before the watch could even start, so keep them on
    // the heap with the rest of the enumeration's dynamic storage.
    std::vector<HMODULE> before(cap), after(cap);
    DWORD bytes = 0, afterBytes = 0;
    if (WaitForSingleObject(process, 0) != WAIT_TIMEOUT ||
        !K32EnumProcessModulesEx(process, before.data(), static_cast<DWORD>(cap * sizeof(HMODULE)), &bytes, LIST_MODULES_ALL) ||
        !bytes || bytes > cap * sizeof(HMODULE) || bytes % sizeof(HMODULE)) {
        SetLastError(ERROR_PARTIAL_COPY);
        return false;
    }
    std::vector<ModuleEntry> result;
    const size_t count = bytes / sizeof(HMODULE);
    result.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        MODULEINFO info{};
        wchar_t name[MAX_PATH + 1]{}, path[MAX_PATH + 1]{};
        DWORD names = K32GetModuleBaseNameW(process, before[i], name, MAX_PATH + 1);
        DWORD paths = K32GetModuleFileNameExW(process, before[i], path, MAX_PATH + 1);
        if (!before[i] || !names || names >= MAX_PATH || !paths || paths >= MAX_PATH ||
            !K32GetModuleInformation(process, before[i], &info, sizeof(info)) ||
            info.lpBaseOfDll != before[i] || !info.SizeOfImage ||
            info.SizeOfImage > UINTPTR_MAX - reinterpret_cast<uintptr_t>(info.lpBaseOfDll) ||
            std::find(before.begin(), before.begin() + i, before[i]) != before.begin() + i) {
            SetLastError(ERROR_PARTIAL_COPY);
            return false;
        }
        result.push_back({std::wstring(name, names), reinterpret_cast<uintptr_t>(info.lpBaseOfDll),
                          info.SizeOfImage, std::wstring(path, paths)});
    }
    if (!K32EnumProcessModulesEx(process, after.data(), static_cast<DWORD>(cap * sizeof(HMODULE)), &afterBytes, LIST_MODULES_ALL) ||
        bytes != afterBytes || !std::equal(before.begin(), before.begin() + count, after.begin()) ||
        WaitForSingleObject(process, 0) != WAIT_TIMEOUT) {
        SetLastError(ERROR_PARTIAL_COPY);
        return false;
    }
    out = std::move(result);
    return true;
}
}

struct InjectionOwner {
    explicit InjectionOwner(InjectionOps operations)
        : ops(std::make_shared<const InjectionOps>(std::move(operations))) {}
    const std::shared_ptr<const InjectionOps> ops;
    HANDLE process = nullptr, thread = nullptr;
    LPVOID argument = nullptr;
    bool threadComplete = false, processExited = false;
    const char* failure = nullptr;
    DWORD errorCode = ERROR_SUCCESS;

    void* context() const noexcept { return ops->target.context.get(); }
    DWORD last_error() const noexcept {
        DWORD code = ops->target.last_error(context());
        return code ? code : ERROR_GEN_FAILURE;
    }
    void fail(const char* operation, DWORD code = ERROR_SUCCESS) noexcept {
        failure = operation;
        errorCode = code ? code : last_error();
    }
    std::string error() const {
        return std::string(failure ? failure : "remote execution cleanup") +
               " (error " + std::to_string(errorCode) + ")";
    }
    DWORD life() noexcept {
        if (processExited) return WAIT_OBJECT_0;
        if (!process) return WAIT_FAILED;
        DWORD result = ops->target.wait_process(context(), process);
        if (result == WAIT_OBJECT_0) processExited = true;
        if (result == WAIT_FAILED) fail("held injection process wait");
        return result;
    }
    bool finish_call() noexcept {
        if (thread && !threadComplete && !processExited) {
            DWORD result = ops->wait_thread(context(), thread, 0);
            if (result == WAIT_OBJECT_0) threadComplete = true;
            else fail("remote thread remains owned", result == WAIT_TIMEOUT ? ERROR_IO_PENDING : last_error());
        }
        bool unreachable = !thread || threadComplete || processExited;
        if (argument && unreachable) {
            if (processExited || ops->target.free_memory(context(), process, argument, 0, MEM_RELEASE)) argument = nullptr;
            else fail("VirtualFreeEx for completed remote argument");
        }
        if (thread && unreachable) {
            if (ops->target.close_handle(context(), thread)) thread = nullptr;
            else fail("CloseHandle for completed remote thread");
        }
        return !thread && !argument;
    }
    bool release(std::string& diagnostic) {
        DWORD processLife = life();
        finish_call();
        if (process && !thread && !argument && processLife != WAIT_FAILED) {
            if (ops->target.close_handle(context(), process)) process = nullptr;
            else fail("CloseHandle for held injection process");
        }
        bool complete = !process && !thread && !argument;
        diagnostic = complete ? std::string() : error();
        return complete;
    }
};

namespace {
bool injection_path(const InjectionOps& ops, const std::wstring& input, std::wstring& out) {
    std::wstring path;
    if (input.empty() || input.size() >= MAX_PATH || input.find(L'\0') != input.npos ||
        !ops.full_path(ops.target.context.get(), input, path)) return false;
    std::replace(path.begin(), path.end(), L'/', L'\\');
    if (path.compare(0, 8, L"\\\\?\\UNC\\") == 0) path = L"\\\\" + path.substr(8);
    else if (path.compare(0, 4, L"\\\\?\\") == 0) path.erase(0, 4);
    bool drive = path.size() > 3 && ((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')) &&
                 path[1] == L':' && path[2] == L'\\';
    size_t serverEnd = path.find(L'\\', 2), shareEnd = path.find(L'\\', serverEnd == path.npos ? 0 : serverEnd + 1);
    bool unc = path.size() > 3 && path[0] == L'\\' && path[1] == L'\\' && serverEnd > 2 &&
               serverEnd != path.npos && shareEnd != path.npos && shareEnd > serverEnd + 1 &&
               path.substr(2, serverEnd - 2) != L"." && path.substr(2, serverEnd - 2) != L"?";
    bool absolute = drive || unc;
    if (!absolute || path.size() >= MAX_PATH || path.find(L'\0') != path.npos) return false;
    out = std::move(path);
    return true;
}

struct InjectionImage {
    struct Read { uint32_t rva; std::vector<uint8_t> bytes; };
    ModuleEntry module;
    std::vector<Read> reads;
    size_t captured = 0;
};
struct InjectionEntry {
    uintptr_t address = 0;
    std::vector<InjectionImage> images;
};

bool injection_modules(InjectionOwner& owner, DWORD pid, std::vector<ModuleEntry>& out) {
    std::vector<ModuleEntry> modules;
    if (owner.life() != WAIT_TIMEOUT ||
        !owner.ops->target.enumerate_modules_checked(owner.context(), owner.process, pid, modules, 4096) ||
        modules.empty() || modules.size() > 4096 || owner.life() != WAIT_TIMEOUT) {
        owner.fail("complete held-process injection module snapshot", ERROR_PARTIAL_COPY);
        return false;
    }
    for (size_t i = 0; i < modules.size(); ++i) {
        auto& module = modules[i];
        std::wstring path;
        if (!module.base || !module.size || module.size > UINTPTR_MAX - module.base ||
            module.name.empty() || module.name.size() >= MAX_PATH || module.name.find(L'\0') != module.name.npos ||
            !injection_path(*owner.ops, module.path, path)) {
            owner.fail("bounded exact remote module path/image", ERROR_INVALID_DATA);
            return false;
        }
        module.path = std::move(path);
        for (size_t j = 0; j < i; ++j) if (modules[j].base == module.base) {
            owner.fail("duplicate remote module base", ERROR_INVALID_DATA);
            return false;
        }
    }
    out = std::move(modules);
    return true;
}

bool injection_module(InjectionOwner& owner, const std::vector<ModuleEntry>& modules,
                      const std::wstring& name, const std::wstring& path, ModuleEntry& out) {
    size_t matches = 0;
    for (const auto& module : modules)
        if (_wcsicmp(module.name.c_str(), name.c_str()) == 0 && _wcsicmp(module.path.c_str(), path.c_str()) == 0) {
            out = module;
            ++matches;
        }
    if (matches == 1) return true;
    owner.fail("unique exact remote module path binding", ERROR_MOD_NOT_FOUND);
    return false;
}

bool injection_read(InjectionOwner& owner, InjectionImage& image, uint32_t rva,
                    void* out, size_t size, bool capture = true) {
    constexpr size_t budget = 1u << 20;
    if (!size || rva > image.module.size || size > image.module.size - rva ||
        (capture && size > budget - image.captured)) {
        owner.fail("bounded remote PE read", ERROR_INVALID_DATA);
        return false;
    }
    uintptr_t address = image.module.base + rva, end = address + size;
    for (uintptr_t cursor = address; cursor < end;) {
        MEMORY_BASIC_INFORMATION page{};
        if (owner.ops->target.query_memory(owner.context(), owner.process, (LPCVOID)cursor, &page, sizeof(page)) != sizeof(page)) {
            owner.fail("remote image mapping query");
            return false;
        }
        uintptr_t base = reinterpret_cast<uintptr_t>(page.BaseAddress);
        if (page.State != MEM_COMMIT || page.Type != MEM_IMAGE ||
            reinterpret_cast<uintptr_t>(page.AllocationBase) != image.module.base ||
            base > cursor || !page.RegionSize || page.RegionSize > UINTPTR_MAX - base ||
            cursor - base >= page.RegionSize || !is_readable(page.Protect)) {
            owner.fail("remote PE mapping changed or unreadable", ERROR_INVALID_ADDRESS);
            return false;
        }
        cursor = (std::min)(end, base + page.RegionSize);
    }
    SIZE_T got = 0;
    if (!owner.ops->target.read_memory(owner.context(), owner.process, (LPCVOID)address, out, size, &got) || got != size) {
        owner.fail("complete remote PE read", ERROR_PARTIAL_COPY);
        return false;
    }
    if (capture) {
        InjectionImage::Read read{rva, std::vector<uint8_t>(size)};
        memcpy(read.bytes.data(), out, size);
        image.reads.push_back(std::move(read));
        image.captured += size;
    }
    return true;
}

bool injection_export(InjectionOwner& owner, InjectionImage& image, const std::string& wanted,
                      uint32_t& function, std::string& forwarder) {
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    if (!injection_read(owner, image, 0, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew < static_cast<LONG>(sizeof(dos)) || dos.e_lfanew > (1 << 20) ||
        !injection_read(owner, image, static_cast<uint32_t>(dos.e_lfanew), &nt, sizeof(nt)) ||
        nt.Signature != IMAGE_NT_SIGNATURE || nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt.FileHeader.SizeOfOptionalHeader < sizeof(IMAGE_OPTIONAL_HEADER64) || nt.FileHeader.SizeOfOptionalHeader > 4096 ||
        !(nt.FileHeader.Characteristics & IMAGE_FILE_DLL) || nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        nt.OptionalHeader.SizeOfImage != image.module.size || !nt.OptionalHeader.SizeOfHeaders ||
        nt.OptionalHeader.SizeOfHeaders > image.module.size || !nt.FileHeader.NumberOfSections ||
        nt.FileHeader.NumberOfSections > 96 || nt.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXPORT) {
        owner.fail("bounded native x64 remote DLL headers", ERROR_BAD_EXE_FORMAT);
        return false;
    }
    std::vector<IMAGE_SECTION_HEADER> sections(nt.FileHeader.NumberOfSections);
    uint32_t sectionRva = static_cast<uint32_t>(static_cast<size_t>(dos.e_lfanew) + sizeof(DWORD) +
                                               sizeof(IMAGE_FILE_HEADER) + nt.FileHeader.SizeOfOptionalHeader);
    if (!injection_read(owner, image, sectionRva, sections.data(), sections.size() * sizeof(sections[0]))) return false;
    for (size_t i = 0; i < sections.size(); ++i) {
        const auto& section = sections[i];
        size_t size = (std::max)(section.Misc.VirtualSize, section.SizeOfRawData);
        if (section.VirtualAddress > image.module.size || size > image.module.size - section.VirtualAddress) {
            owner.fail("remote DLL section coverage", ERROR_INVALID_DATA);
            return false;
        }
        for (size_t j = 0; size && j < i; ++j) {
            size_t other = (std::max)(sections[j].Misc.VirtualSize, sections[j].SizeOfRawData);
            if (other && section.VirtualAddress < sections[j].VirtualAddress + other &&
                sections[j].VirtualAddress < section.VirtualAddress + size) {
                owner.fail("overlapping remote DLL sections", ERROR_INVALID_DATA);
                return false;
            }
        }
    }
    const auto& directory = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    IMAGE_EXPORT_DIRECTORY exports{};
    if (!directory.VirtualAddress || directory.Size < sizeof(exports) || directory.VirtualAddress > image.module.size ||
        directory.Size > image.module.size - directory.VirtualAddress ||
        !injection_read(owner, image, directory.VirtualAddress, &exports, sizeof(exports)) ||
        !exports.NumberOfFunctions || exports.NumberOfFunctions > 8192 || exports.NumberOfNames > 8192 ||
        wanted.empty() || wanted.size() > 512 || wanted.find('\0') != wanted.npos) {
        owner.fail("bounded remote export directory", ERROR_INVALID_DATA);
        return false;
    }
    std::vector<uint32_t> functions(exports.NumberOfFunctions), names(exports.NumberOfNames);
    std::vector<uint16_t> ordinals(exports.NumberOfNames);
    if (!exports.AddressOfFunctions ||
        !injection_read(owner, image, exports.AddressOfFunctions, functions.data(), functions.size() * sizeof(functions[0])) ||
        (!names.empty() && (!exports.AddressOfNames || !exports.AddressOfNameOrdinals ||
         !injection_read(owner, image, exports.AddressOfNames, names.data(), names.size() * sizeof(names[0])) ||
         !injection_read(owner, image, exports.AddressOfNameOrdinals, ordinals.data(), ordinals.size() * sizeof(ordinals[0]))))) return false;
    size_t matches = 0;
    if (wanted[0] == '#') {
        uint32_t ordinal = 0;
        auto parsed = std::from_chars(wanted.data() + 1, wanted.data() + wanted.size(), ordinal);
        if (parsed.ec == std::errc() && parsed.ptr == wanted.data() + wanted.size() &&
            ordinal >= exports.Base && ordinal - exports.Base < functions.size()) {
            function = functions[ordinal - exports.Base];
            matches = 1;
        }
    } else for (size_t i = 0; i < names.size(); ++i) {
        if (!names[i] || names[i] >= image.module.size || ordinals[i] >= functions.size()) {
            owner.fail("remote export name/ordinal bounds", ERROR_INVALID_DATA);
            return false;
        }
        std::vector<char> name((std::min)(wanted.size() + 1, image.module.size - names[i]));
        if (!injection_read(owner, image, names[i], name.data(), name.size())) return false;
        if (name.size() == wanted.size() + 1 && name.back() == '\0' &&
            memcmp(name.data(), wanted.data(), wanted.size()) == 0) {
            function = functions[ordinals[i]];
            ++matches;
        }
    }
    if (matches != 1 || !function || function >= image.module.size) {
        owner.fail("unique bounded remote export", ERROR_PROC_NOT_FOUND);
        return false;
    }
    if (function >= directory.VirtualAddress && function - directory.VirtualAddress < directory.Size) {
        size_t bound = (std::min)(size_t(512), size_t(directory.Size - (function - directory.VirtualAddress)));
        for (size_t i = 0; i < bound; ++i) {
            char byte = 0;
            if (!injection_read(owner, image, function + static_cast<uint32_t>(i), &byte, 1)) return false;
            if (!byte) return !forwarder.empty();
            forwarder.push_back(byte);
        }
        owner.fail("bounded remote export forwarder", ERROR_INVALID_DATA);
        return false;
    }
    size_t codeSize = 0;
    for (const auto& section : sections) {
        size_t size = (std::max)(section.Misc.VirtualSize, section.SizeOfRawData);
        if (function >= section.VirtualAddress && function - section.VirtualAddress < size &&
            (section.Characteristics & IMAGE_SCN_MEM_EXECUTE) && !(section.Characteristics & IMAGE_SCN_MEM_DISCARDABLE))
            codeSize = (std::min)(size_t(16), size - (function - section.VirtualAddress));
    }
    MEMORY_BASIC_INFORMATION mapping{};
    uintptr_t address = image.module.base + function;
    if (!codeSize || owner.ops->target.query_memory(owner.context(), owner.process, (LPCVOID)address,
        &mapping, sizeof(mapping)) != sizeof(mapping) || (mapping.Protect & PAGE_GUARD) ||
        ((mapping.Protect & 0xFF) != PAGE_EXECUTE_READ && (mapping.Protect & 0xFF) != PAGE_EXECUTE_READWRITE &&
         (mapping.Protect & 0xFF) != PAGE_EXECUTE_WRITECOPY)) {
        owner.fail("executable remote export entry", ERROR_INVALID_ADDRESS);
        return false;
    }
    std::array<uint8_t, 16> code{};
    return injection_read(owner, image, function, code.data(), codeSize);
}

bool resolve_injection_entry(InjectionOwner& owner, DWORD pid, std::wstring moduleName, std::wstring path,
                             std::string symbol, const std::wstring& systemDirectory, bool forward,
                             InjectionEntry& out) {
    std::vector<ModuleEntry> modules;
    if (!injection_modules(owner, pid, modules)) return false;
    InjectionEntry result;
    for (size_t depth = 0; depth < 8; ++depth) {
        InjectionImage image;
        if (!injection_module(owner, modules, moduleName, path, image.module)) return false;
        for (const auto& prior : result.images) if (prior.module.base == image.module.base) {
            owner.fail("cyclic remote loader forwarder", ERROR_INVALID_DATA);
            return false;
        }
        uint32_t function = 0;
        std::string forwarding;
        if (!injection_export(owner, image, symbol, function, forwarding)) return false;
        uintptr_t address = image.module.base + function;
        result.images.push_back(std::move(image));
        if (forwarding.empty()) { result.address = address; out = std::move(result); return true; }
        size_t dot = forwarding.find_last_of('.');
        if (!forward || dot == forwarding.npos || !dot || dot + 1 == forwarding.size()) break;
        moduleName.clear();
        for (size_t i = 0; i < dot; ++i) {
            unsigned char byte = static_cast<unsigned char>(forwarding[i]);
            if (!((byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
                  (byte >= '0' && byte <= '9') || byte == '_' || byte == '-' || byte == '.')) {
                owner.fail("unbound remote loader forwarder module", ERROR_INVALID_DATA);
                return false;
            }
            moduleName.push_back(static_cast<wchar_t>(byte));
        }
        if (moduleName.size() < 4 || _wcsicmp(moduleName.c_str() + moduleName.size() - 4, L".dll") != 0)
            moduleName += L".dll";
        if (!injection_path(*owner.ops, systemDirectory + L"\\" + moduleName, path)) break;
        symbol = forwarding.substr(dot + 1);
    }
    owner.fail("unsupported or unbound remote export forwarder", ERROR_PROC_NOT_FOUND);
    return false;
}

bool verify_injection_entry(InjectionOwner& owner, DWORD pid, const InjectionEntry& entry) {
    std::vector<ModuleEntry> modules;
    if (!entry.address || entry.images.empty() || !injection_modules(owner, pid, modules)) return false;
    for (const auto& proof : entry.images) {
        InjectionImage current;
        if (!injection_module(owner, modules, proof.module.name, proof.module.path, current.module) ||
            current.module.base != proof.module.base || current.module.size != proof.module.size) {
            owner.fail("remote entry image identity changed", ERROR_INVALID_DATA);
            return false;
        }
        for (const auto& read : proof.reads) {
            std::vector<uint8_t> bytes(read.bytes.size());
            if (!injection_read(owner, current, read.rva, bytes.data(), bytes.size(), false)) return false;
            if (bytes != read.bytes) {
                owner.fail("remote entry PE/export/code bytes changed", ERROR_INVALID_DATA);
                return false;
            }
        }
    }
    MEMORY_BASIC_INFORMATION mapping{};
    if (owner.ops->target.query_memory(owner.context(), owner.process, (LPCVOID)entry.address,
        &mapping, sizeof(mapping)) != sizeof(mapping)) {
        owner.fail("remote entry mapping requery");
        return false;
    }
    uintptr_t base = reinterpret_cast<uintptr_t>(mapping.BaseAddress);
    if (mapping.State != MEM_COMMIT || mapping.Type != MEM_IMAGE || base > entry.address || !mapping.RegionSize ||
        mapping.RegionSize > UINTPTR_MAX - base || entry.address - base >= mapping.RegionSize ||
        reinterpret_cast<uintptr_t>(mapping.AllocationBase) != entry.images.back().module.base ||
        (mapping.Protect & PAGE_GUARD) ||
        ((mapping.Protect & 0xFF) != PAGE_EXECUTE_READ && (mapping.Protect & 0xFF) != PAGE_EXECUTE_READWRITE &&
         (mapping.Protect & 0xFF) != PAGE_EXECUTE_WRITECOPY)) {
        owner.fail("remote entry executable mapping changed", ERROR_INVALID_ADDRESS);
        return false;
    }
    if (owner.life() != WAIT_TIMEOUT) {
        owner.fail("exact injection process exited or became unknown", owner.processExited ? ERROR_PROCESS_ABORTED : owner.errorCode);
        return false;
    }
    return true;
}
}

static bool remote_call(InjectionOwner& owner, DWORD pid, const InjectionEntry& entry, const void* argument, SIZE_T argumentBytes,
                         DWORD waitMs, DWORD* exitCode = nullptr) {
    if (!entry.address || (argumentBytes && !argument) || argumentBytes > (1u << 20) ||
        owner.life() != WAIT_TIMEOUT || !owner.finish_call()) {
        owner.fail("remote call precondition", ERROR_INVALID_PARAMETER);
        return false;
    }
    if (!verify_injection_entry(owner, pid, entry)) return false;
    owner.threadComplete = false;
    if (argumentBytes) {
        owner.argument = owner.ops->target.alloc_memory(owner.context(), owner.process, nullptr, argumentBytes,
                                                       MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!owner.argument) { owner.fail("VirtualAllocEx for remote argument"); return false; }
        SIZE_T written = 0;
        if (!owner.ops->target.write_memory(owner.context(), owner.process, owner.argument, argument, argumentBytes, &written) ||
            written != argumentBytes) {
            owner.fail("WriteProcessMemory for complete remote argument", ERROR_PARTIAL_COPY);
            return false;
        }
    }
    if (!verify_injection_entry(owner, pid, entry)) return false;
    owner.thread = owner.ops->create_thread(owner.context(), owner.process, entry.address, owner.argument);
    if (!owner.thread) { owner.fail("CreateRemoteThread for injection"); return false; }
    DWORD waited = owner.ops->wait_thread(owner.context(), owner.thread, waitMs);
    if (waited != WAIT_OBJECT_0) {
        owner.fail("remote thread wait", waited == WAIT_TIMEOUT ? ERROR_IO_PENDING : owner.last_error());
        return false;
    }
    owner.threadComplete = true;
    DWORD result = 0;
    if (!owner.ops->thread_exit(owner.context(), owner.thread, &result)) { owner.fail("completed remote thread exit query"); return false; }
    if (exitCode) *exitCode = result;
    return owner.finish_call();
}

InjectionOps InjectionOps::win32() {
    InjectionOps ops;
    ops.target = TargetOps::win32();
    ops.create_thread = [](void*, HANDLE process, uintptr_t function, LPVOID argument) noexcept {
        return CreateRemoteThread(process, nullptr, 0, reinterpret_cast<LPTHREAD_START_ROUTINE>(function), argument, 0, nullptr);
    };
    ops.wait_thread = [](void*, HANDLE thread, DWORD wait) noexcept { return WaitForSingleObject(thread, wait); };
    ops.thread_exit = [](void*, HANDLE thread, DWORD* code) noexcept { return GetExitCodeThread(thread, code); };
    ops.file_attributes = [](void*, const wchar_t* path) noexcept { return GetFileAttributesW(path); };
    ops.full_path = [](void*, const std::wstring& input, std::wstring& out) {
        wchar_t path[MAX_PATH]{};
        DWORD count = GetFullPathNameW(input.c_str(), MAX_PATH, path, nullptr);
        if (!count || count >= MAX_PATH) return false;
        out.assign(path, count);
        return true;
    };
    ops.system_directory = [](void*, std::wstring& out) {
        wchar_t path[MAX_PATH]{};
        UINT count = GetSystemDirectoryW(path, MAX_PATH);
        if (!count || count >= MAX_PATH) return false;
        out.assign(path, count);
        return true;
    };
    return ops;
}

namespace {
bool is_runtime_dll_basename(const std::wstring& basename) {
    if (_wcsicmp(basename.c_str(), L"umf_runtime.dll") == 0) return true;
    constexpr const wchar_t* prefix = L"hexforge-runtime-";
    constexpr size_t prefixLen = 17;
    constexpr size_t suffixLen = 4;   // ".dll"
    if (basename.size() <= prefixLen + suffixLen ||
        _wcsnicmp(basename.c_str(), prefix, prefixLen) != 0 ||
        _wcsicmp(basename.c_str() + basename.size() - suffixLen, L".dll") != 0)
        return false;
    const size_t hashLen = basename.size() - prefixLen - suffixLen;
    if (hashLen == 0 || hashLen > 64) return false;
    for (size_t i = 0; i < hashLen; ++i) {
        const wchar_t c = basename[prefixLen + i];
        const bool hex = (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F');
        if (!hex) return false;
    }
    return true;
}
}

bool runtime_pipe_available(uint32_t pid) {
    if (!pid) return false;
    const std::string name = "\\\\.\\pipe\\umf-studio-" + std::to_string(pid);
    if (WaitNamedPipeA(name.c_str(), 50)) return true;
    const DWORD err = GetLastError();
    return err == ERROR_PIPE_BUSY || err == ERROR_SEM_TIMEOUT;
}

bool find_loaded_runtime_module(uint32_t pid, std::string& loadedName) {
    loadedName.clear();
    if (!pid) return false;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snap == INVALID_HANDLE_VALUE) return false;
    MODULEENTRY32W me{};
    me.dwSize = sizeof(me);
    bool found = false;
    if (Module32FirstW(snap, &me)) {
        do {
            const std::wstring mod(me.szModule);
            if (is_runtime_dll_basename(mod)) {
                int n = WideCharToMultiByte(CP_UTF8, 0, mod.c_str(), (int)mod.size(), nullptr, 0, nullptr, nullptr);
                if (n > 0) {
                    loadedName.resize((size_t)n);
                    WideCharToMultiByte(CP_UTF8, 0, mod.c_str(), (int)mod.size(), loadedName.data(), n, nullptr, nullptr);
                }
                found = true;
                break;
            }
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);
    return found;
}

bool inject_dll(uint32_t pid, const std::wstring& dll, std::string& err) {
    return inject_dll(pid, dll, err, InjectionOps::win32());
}

bool inject_dll(uint32_t pid, const std::wstring& requested, std::string& err, InjectionOps ops) {
    const auto& target = ops.target;
    if (!target.open_process || !target.close_handle || !target.wait_process || !target.last_error ||
        !target.native_system_info || !target.is_wow64 || !target.query_memory || !target.read_memory ||
        !target.write_memory || !target.alloc_memory || !target.free_memory || !target.enumerate_modules_checked ||
        !ops.create_thread || !ops.wait_thread || !ops.thread_exit || !ops.file_attributes || !ops.full_path || !ops.system_directory) {
        err = "injection requires a complete owned operation table";
        return false;
    }
    std::wstring dll;
    if (!pid || !injection_path(ops, requested, dll) ||
        !is_runtime_dll_basename(dll.substr(dll.find_last_of(L'\\') + 1))) {
        err = "injection requires a nonzero PID and complete bounded DLL path";
        return false;
    }
    DWORD attributes = ops.file_attributes(target.context.get(), dll.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
        err = "runtime DLL file was not found";
        return false;
    }
    auto owner = std::make_shared<InjectionOwner>(std::move(ops));
    ProcessActivityBinding activity;
    activity.owner = owner;
    activity.wait_process = [](void* context) noexcept { return static_cast<InjectionOwner*>(context)->life(); };
    activity.release = [](void* context, std::string& error) { return static_cast<InjectionOwner*>(context)->release(error); };
    activity.owned_handles = [](void* context) noexcept -> size_t {
        auto& o = *static_cast<InjectionOwner*>(context);
        return size_t(o.process != nullptr) + size_t(o.thread != nullptr);
    };
    activity.remote_allocations = [](void* context) noexcept -> size_t {
        return static_cast<InjectionOwner*>(context)->argument ? 1 : 0;
    };
    activity.last_error = [](void* context) noexcept { return static_cast<InjectionOwner*>(context)->errorCode; };
    DebugMutationLock mutation(pid, owner->context());
    uint64_t activityID = mutation.retain_activity(std::move(activity), err);
    if (!activityID) return false;
    bool injected = false;
    std::string operationError, admissionError;
    try {
        injected = [&] {
            if (!memory_admission_clean(pid, owner->context(), admissionError)) return false;
            owner->process = owner->ops->target.open_process(owner->context(),
                PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION |
                PROCESS_VM_WRITE | PROCESS_VM_READ | SYNCHRONIZE, FALSE, pid);
            if (!owner->process) { owner->fail("OpenProcess for injection"); return false; }
            SYSTEM_INFO system{};
            owner->ops->target.native_system_info(owner->context(), &system);
            BOOL wow64 = FALSE;
            if (!owner->ops->target.is_wow64(owner->context(), owner->process, &wow64)) { owner->fail("injection architecture query"); return false; }
            if (wow64 || system.wProcessorArchitecture != PROCESSOR_ARCHITECTURE_AMD64) {
                owner->fail("native x64 runtime target required", ERROR_BAD_EXE_FORMAT);
                return false;
            }
            std::wstring systemDirectory, kernelPath;
            if (!owner->ops->system_directory(owner->context(), systemDirectory) ||
                !injection_path(*owner->ops, systemDirectory + L"\\kernel32.dll", kernelPath)) {
                owner->fail("complete system loader path", ERROR_INVALID_DATA);
                return false;
            }
            InjectionEntry setDirectory, loadLibrary;
            if (!resolve_injection_entry(*owner, pid, L"kernel32.dll", kernelPath, "SetDllDirectoryW", systemDirectory, true, setDirectory) ||
                !resolve_injection_entry(*owner, pid, L"kernel32.dll", kernelPath, "LoadLibraryW", systemDirectory, true, loadLibrary)) return false;
            std::wstring directory = dll;
            size_t slash = directory.find_last_of(L"\\/");
            if (slash == directory.npos) { owner->fail("complete runtime DLL path", ERROR_INVALID_PARAMETER); return false; }
            directory.resize(slash);
            DWORD result = 0;
            if (!remote_call(*owner, pid, setDirectory, directory.c_str(), (directory.size() + 1) * sizeof(wchar_t), 5000, &result)) return false;
            if (!result) { owner->fail("SetDllDirectoryW in target", ERROR_DLL_INIT_FAILED); return false; }
            if (!remote_call(*owner, pid, loadLibrary, dll.c_str(), (dll.size() + 1) * sizeof(wchar_t), 15000)) return false;
            InjectionEntry bootstrap;
            // The DWORD loader exit value is not an x64 HMODULE. Only a checked
            // exact-path remote image/export binding authorizes the next call.
            if (!resolve_injection_entry(*owner, pid, dll.substr(dll.find_last_of(L'\\') + 1), dll,
                                         "umf_runtime_start", systemDirectory, false, bootstrap)) return false;
            return remote_call(*owner, pid, bootstrap, nullptr, 0, 8000);
        }();
        if (!injected) operationError = admissionError.empty() ? owner->error() : admissionError;
    } catch (...) {
        owner->fail("injection preparation/execution exception", ERROR_NOT_ENOUGH_MEMORY);
        try { complete_process_activity(activityID); } catch (...) {}
        throw;
    }
    std::string cleanupError;
    bool cleaned = complete_process_activity(activityID, &cleanupError);
    if (!cleaned) {
        err = (operationError.empty() ? std::string("injection cleanup pending") : operationError) +
              "; remote execution recovery " + std::to_string(activityID) + ": " + cleanupError;
        return false;
    }
    err = injected ? std::string() : operationError;
    return injected;
}

// ── Target ──────────────────────────────────────────────────────────────────

TargetOps TargetOps::win32() {
    TargetOps ops;
    ops.open_process = [](void*, DWORD access, BOOL inherit, DWORD pid) noexcept {
        return OpenProcess(access, inherit, pid);
    };
    ops.close_handle = [](void*, HANDLE h) noexcept { return CloseHandle(h); };
    ops.wait_process = [](void*, HANDLE h) noexcept { return WaitForSingleObject(h, 0); };
    ops.last_error = [](void*) noexcept { return GetLastError(); };
    ops.system_info = [](void*, SYSTEM_INFO* si) noexcept { GetSystemInfo(si); };
    ops.native_system_info = [](void*, SYSTEM_INFO* si) noexcept { GetNativeSystemInfo(si); };
    ops.query_memory = [](void*, HANDLE h, LPCVOID a, MEMORY_BASIC_INFORMATION* mbi, SIZE_T n) noexcept {
        return VirtualQueryEx(h, a, mbi, n);
    };
    ops.protect_memory = [](void*, HANDLE h, LPVOID a, SIZE_T n, DWORD p, DWORD* old) noexcept {
        return VirtualProtectEx(h, a, n, p, old);
    };
    ops.read_memory = [](void*, HANDLE h, LPCVOID a, LPVOID out, SIZE_T n, SIZE_T* got) noexcept {
        return ReadProcessMemory(h, a, out, n, got);
    };
    ops.write_memory = [](void*, HANDLE h, LPVOID a, LPCVOID in, SIZE_T n, SIZE_T* put) noexcept {
        return WriteProcessMemory(h, a, in, n, put);
    };
    ops.flush_cache = [](void*, HANDLE h, LPCVOID a, SIZE_T n) noexcept {
        return FlushInstructionCache(h, a, n);
    };
    ops.alloc_memory = [](void*, HANDLE h, LPVOID a, SIZE_T n, DWORD kind, DWORD p) noexcept {
        return VirtualAllocEx(h, a, n, kind, p);
    };
    ops.free_memory = [](void*, HANDLE h, LPVOID a, SIZE_T n, DWORD kind) noexcept {
        return VirtualFreeEx(h, a, n, kind);
    };
    ops.is_wow64 = [](void*, HANDLE h, BOOL* wow) noexcept { return IsWow64Process(h, wow); };
    ops.enumerate_threads = [](void*, DWORD pid, std::vector<DWORD>& tids) {
        tids.clear();
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snapshot == INVALID_HANDLE_VALUE) return false;
        THREADENTRY32 entry{};
        entry.dwSize = sizeof(entry);
        bool ok = true;
        SetLastError(ERROR_SUCCESS);
        BOOL more = Thread32First(snapshot, &entry);
        if (!more && GetLastError() != ERROR_NO_MORE_FILES) ok = false;
        try {
            while (more) {
                if (entry.dwSize >= offsetof(THREADENTRY32, th32OwnerProcessID) + sizeof(entry.th32OwnerProcessID) &&
                    entry.th32OwnerProcessID == pid)
                    tids.push_back(entry.th32ThreadID);
                entry.dwSize = sizeof(entry);
                SetLastError(ERROR_SUCCESS);
                more = Thread32Next(snapshot, &entry);
                if (!more && GetLastError() != ERROR_NO_MORE_FILES) { ok = false; break; }
            }
        } catch (...) {
            ok = false;
        }
        CloseHandle(snapshot);
        return ok;
    };
    ops.open_thread = [](void*, DWORD tid) noexcept -> HANDLE {
        return OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT |
                              THREAD_QUERY_INFORMATION | THREAD_QUERY_LIMITED_INFORMATION,
                          FALSE, tid);
    };
    ops.suspend_thread = [](void*, HANDLE h) noexcept { return SuspendThread(h); };
    ops.resume_thread = [](void*, HANDLE h) noexcept { return ResumeThread(h); };
    ops.get_thread_context = [](void*, HANDLE h, CONTEXT* c) noexcept { return GetThreadContext(h, c); };
    ops.thread_exit_code = [](void*, HANDLE h, DWORD* code) noexcept { return GetExitCodeThread(h, code); };
    ops.debugger = std::make_shared<const DebugOps>(DebugOps::win32());
    ops.enumerate_modules_checked = native_modules_checked;
    ops.enumerate_modules = [](void* context, HANDLE process, DWORD pid) {
        std::vector<ModuleEntry> out;
        native_modules_checked(context, process, pid, out, 4096);
        return out;
    };
    return ops;
}

namespace detail {
struct WritePage {
    WriteProtectionRange range;
    bool restorePending = false;
    const char* failure = nullptr;
};

struct TargetState {
    explicit TargetState(std::shared_ptr<const TargetOps> operations, uint32_t process, uint64_t id)
        : ops(std::move(operations)), pid(process), recoveryID(id) {}

    const std::shared_ptr<const TargetOps> ops;
    HANDLE handle = nullptr;
    const uint32_t pid;
    const uint64_t recoveryID;
    std::mutex write;
    std::vector<WritePage> journal;
    bool cachePending = false;
    std::atomic<bool> memoryCleanupPending{false};
    std::atomic<size_t> admissionPins{0};
    uintptr_t cacheAddress = 0;
    size_t cacheSize = 0;
    DWORD cacheError = ERROR_SUCCESS;
    const char* failure = nullptr;
    DWORD failureCode = ERROR_SUCCESS;
    uintptr_t failureAddress = 0;
    TargetState* orphanNext = nullptr;
    std::vector<ExecAllocationStatus> caves;
    TargetState* caveNext = nullptr;
    bool cavesRegistered = false;
    std::mutex debug;
    std::shared_ptr<DebugController> debugger;
    std::atomic<uint64_t> moduleGeneration{0};
};
}

namespace {
using detail::TargetState;
using detail::WritePage;

// Intrusive ownership needs neither a container allocation nor CRT teardown.
SRWLOCK orphanGate = SRWLOCK_INIT;
TargetState* orphanHead = nullptr;
std::atomic<uint64_t> nextRecoveryID{1};

// Executable ownership and sticky permission/cache debt share this gate. Readers
// never take another state's write mutex while holding it, including when an
// old attachment has moved into the allocation-free orphan journal.
SRWLOCK caveGate = SRWLOCK_INIT;
TargetState* caveHead = nullptr;

struct CaveLock {
    CaveLock() noexcept { AcquireSRWLockExclusive(&caveGate); }
    ~CaveLock() { ReleaseSRWLockExclusive(&caveGate); }
};

void register_caves(TargetState& s) noexcept {
    if (s.cavesRegistered) return;
    s.caveNext = caveHead;
    caveHead = &s;
    s.cavesRegistered = true;
}

void unregister_caves(TargetState& s) noexcept {
    if (!s.cavesRegistered || !s.caves.empty() || s.memoryCleanupPending.load()) return;
    TargetState** link = &caveHead;
    while (*link && *link != &s) link = &(*link)->caveNext;
    if (*link) *link = s.caveNext;
    s.caveNext = nullptr;
    s.cavesRegistered = false;
}

struct OrphanLock {
    explicit OrphanLock(bool exclusive) noexcept : exclusive(exclusive) {
        if (exclusive) AcquireSRWLockExclusive(&orphanGate);
        else AcquireSRWLockShared(&orphanGate);
    }
    ~OrphanLock() { unlock(); }
    void unlock() noexcept {
        if (!locked) return;
        if (exclusive) ReleaseSRWLockExclusive(&orphanGate);
        else ReleaseSRWLockShared(&orphanGate);
        locked = false;
    }
    bool exclusive;
    bool locked = true;
};

DWORD operation_error(const TargetState& s) noexcept {
    DWORD error = s.ops->last_error(s.ops->context.get());
    return error == ERROR_SUCCESS ? ERROR_GEN_FAILURE : error;
}

void state_failure(TargetState& s, const char* failure = nullptr,
                   DWORD error = ERROR_SUCCESS, uintptr_t address = 0) noexcept {
    s.failure = failure;
    s.failureCode = error;
    s.failureAddress = address;
}

TargetLife state_liveness(const TargetState& s, DWORD* error = nullptr) noexcept {
    DWORD wait = s.ops->wait_process(s.ops->context.get(), s.handle);
    if (wait == WAIT_OBJECT_0) return TargetLife::Exited;
    if (wait == WAIT_TIMEOUT) return TargetLife::Running;
    if (error) *error = wait == WAIT_FAILED ? operation_error(s) : ERROR_INVALID_DATA;
    return TargetLife::QueryFailed;
}

bool memory_admission_clean(DWORD pid, const void* realm, std::string& error) {
    std::vector<TargetState*> owners;
    {
        CaveLock lock;
        for (auto* s = caveHead; s; s = s->caveNext)
            if (s->pid == pid && s->ops->context.get() == realm && s->memoryCleanupPending.load())
                owners.push_back(s);
        // Allocate the entire snapshot before pinning. No sibling write mutex or
        // process callback is entered under the ownership/controller registries.
        for (auto* s : owners) s->admissionPins.fetch_add(1);
    }
    struct Pins {
        std::vector<TargetState*>& owners;
        ~Pins() { for (auto* s : owners) s->admissionPins.fetch_sub(1); }
    } pins{owners};
    for (auto* s : owners) {
        if (state_liveness(*s) == TargetLife::Exited) continue;
        error = "memory protection/cache recovery " + std::to_string(s->recoveryID) +
                " still owns this live/unknown process; explicitly retry that owner first";
        return false;
    }
    return true;
}

bool same_cave_process(const TargetState& s, const TargetState& owner) noexcept {
    // Native operations share one realm. Injected models have independent owned
    // contexts, so an unrelated fake using the same numeric PID is not a target.
    return s.pid == owner.pid && s.ops->context.get() == owner.ops->context.get() &&
           s.ops->open_process == owner.ops->open_process &&
           (&s == &owner || state_liveness(owner) != TargetLife::Exited);
}

bool discard_exited_caves(TargetState& s) noexcept {
    if (s.caves.empty() || state_liveness(s) != TargetLife::Exited) return false;
    s.caves.clear(); // the OS, not a best-effort RIP/stack check, released this address space
    unregister_caves(s);
    return true;
}

bool admit_cave_write(TargetState& s, uintptr_t address, size_t size, bool& publishes) noexcept {
    publishes = true;
    if (!address || !size || size > UINTPTR_MAX - address) return false;
    for (auto* owner = caveHead; owner; owner = owner->caveNext) {
        if (owner->caves.empty() || !same_cave_process(s, *owner)) continue;
        for (const auto& cave : owner->caves) {
            if (!cave.addr || cave.span < cave.size || cave.span > UINTPTR_MAX - cave.addr) {
                state_failure(s, "invalid retained executable extent", ERROR_INVALID_ADDRESS, cave.addr);
                return false;
            }
            if (address >= cave.addr + cave.span || cave.addr >= address + size) continue;
            if (owner != &s || cave.life != ExecAllocationLife::Unpublished) {
                state_failure(s, "write intersects retained executable ownership", ERROR_BUSY, address);
                return false;
            }
            if (address < cave.addr || address - cave.addr > cave.size ||
                size > cave.size - (address - cave.addr)) {
                state_failure(s, "write exceeds declared executable allocation", ERROR_INVALID_ADDRESS, address);
                return false;
            }
            publishes = false;
        }
    }
    return true;
}

void publish_caves(TargetState& s) noexcept {
    for (auto* owner = caveHead; owner; owner = owner->caveNext) {
        if (owner->caves.empty() || !same_cave_process(s, *owner)) continue;
        for (auto& cave : owner->caves)
            if (cave.life == ExecAllocationLife::Unpublished) cave.life = ExecAllocationLife::Published;
    }
}

bool release_cave(TargetState& s, uintptr_t address, bool retire) noexcept {
    if (discard_exited_caves(s)) return true;
    for (size_t i = 0; i < s.caves.size(); ++i) {
        auto& cave = s.caves[i];
        if (cave.addr != address) continue;
        if (cave.life != ExecAllocationLife::Unpublished) {
            if (!retire) {
                state_failure(s, "published executable allocation cannot be freed before target exit", ERROR_BUSY, address);
                return false;
            }
            cave.life = ExecAllocationLife::Retired;
            return true;
        }
        if (!s.ops->free_memory(s.ops->context.get(), s.handle, (LPVOID)address, 0, MEM_RELEASE)) {
            state_failure(s, "VirtualFreeEx for unpublished executable allocation", operation_error(s), address);
            return false;
        }
        s.caves.erase(s.caves.begin() + i);
        if (s.caves.empty()) unregister_caves(s);
        return true;
    }
    if (retire && state_liveness(s) == TargetLife::Exited) return true;
    state_failure(s, "executable release lacks exact allocation ownership", ERROR_INVALID_ADDRESS, address);
    return false;
}

bool release_orphan_caves(TargetState& s) noexcept {
    if (discard_exited_caves(s)) return true;
    for (size_t i = s.caves.size(); i > 0;) {
        i = (std::min)(i, s.caves.size()); // an exact exit during release can retire the whole vector
        if (!i) break;
        --i;
        if (s.caves[i].life == ExecAllocationLife::Unpublished)
            release_cave(s, s.caves[i].addr, false);
    }
    if (!s.caves.empty()) {
        state_failure(s, "executable ownership retained until confirmed target exit", ERROR_BUSY);
        return false;
    }
    return true;
}

bool permissions_pending(const TargetState& s) noexcept {
    for (const auto& page : s.journal) if (page.restorePending) return true;
    return false;
}

bool cleanup_pending(const TargetState& s) noexcept {
    return s.cachePending || permissions_pending(s);
}

bool committed_page(const MEMORY_BASIC_INFORMATION& mbi, uintptr_t address, size_t size) noexcept {
    uintptr_t base = (uintptr_t)mbi.BaseAddress;
    return size && size <= UINTPTR_MAX - address && mbi.State == MEM_COMMIT &&
           mbi.AllocationBase && (uintptr_t)mbi.AllocationBase <= base &&
           base <= address && mbi.RegionSize <= UINTPTR_MAX - base &&
           address + size <= base + mbi.RegionSize;
}

bool restore_page(TargetState& s, WritePage& page) noexcept {
    MEMORY_BASIC_INFORMATION mbi{};
    const auto& r = page.range;
    if (s.ops->query_memory(s.ops->context.get(), s.handle, (LPCVOID)r.address,
                            &mbi, sizeof(mbi)) < sizeof(mbi)) {
        page.range.error = operation_error(s);
        page.failure = "VirtualQueryEx during restoration";
        return false;
    }
    if (!committed_page(mbi, r.address, r.size) ||
        (uintptr_t)mbi.AllocationBase != r.allocationBase ||
        mbi.AllocationProtect != r.allocationProtection || mbi.Type != r.type) {
        page.range.error = ERROR_INVALID_ADDRESS;
        page.failure = "restoration mapping is unknown or changed";
        return false;
    }
    DWORD ignored = 0;
    DWORD restore = r.originalProtection;
    DWORD base = restore & 0xFF;
    if (base == PAGE_EXECUTE || base == PAGE_EXECUTE_READ ||
        base == PAGE_EXECUTE_READWRITE || base == PAGE_EXECUTE_WRITECOPY)
        restore |= PAGE_TARGETS_NO_UPDATE;
    if (!s.ops->protect_memory(s.ops->context.get(), s.handle, (LPVOID)r.address,
                               r.size, restore, &ignored)) {
        page.range.error = operation_error(s);
        page.failure = "VirtualProtectEx restoration";
        return false;
    }
    page.restorePending = false;
    page.range.error = ERROR_SUCCESS;
    page.failure = nullptr;
    return true;
}

// Allocation-free once any acquisition has succeeded. Each obligation retires
// independently; neither query failure nor a missing/remapped page erases debt.
bool cleanup_state(TargetState& s) noexcept {
    struct PublishCleanup {
        TargetState& state;
        ~PublishCleanup() {
            state.memoryCleanupPending.store(cleanup_pending(state));
            if (state.memoryCleanupPending.load()) register_caves(state);
            else unregister_caves(state);
        }
    } publication{s};
    discard_exited_caves(s);
    if (!cleanup_pending(s)) return true;
    if (state_liveness(s) == TargetLife::Exited) {
        s.journal.clear();
        s.cachePending = false;
        s.cacheAddress = 0;
        s.cacheSize = 0;
        s.cacheError = ERROR_SUCCESS;
        return true;
    }
    for (size_t i = s.journal.size(); i > 0; --i) {
        auto& page = s.journal[i - 1];
        if (page.restorePending) restore_page(s, page);
    }
    // WPM can change bytes even when it returns false and reports zero bytes.
    if (s.cachePending) {
        if (s.ops->flush_cache(s.ops->context.get(), s.handle, (LPCVOID)s.cacheAddress, s.cacheSize)) {
            s.cachePending = false;
            s.cacheError = ERROR_SUCCESS;
        } else s.cacheError = operation_error(s);
    }
    if (!permissions_pending(s)) s.journal.clear();
    if (!s.cachePending) {
        s.cacheAddress = 0;
        s.cacheSize = 0;
    }
    return !cleanup_pending(s);
}

std::string state_error_text(const TargetState& s) {
    std::string error;
    if (s.failure) {
        error = std::string(s.failure) + " failed (error " + std::to_string(s.failureCode) + ")";
        if (s.failureAddress) error += " at " + std::to_string(s.failureAddress);
    }
    size_t count = 0;
    const WritePage* first = nullptr;
    for (const auto& page : s.journal) if (page.restorePending) {
        ++count;
        if (!first) first = &page;
    }
    if (first) {
        if (!error.empty()) error += "; ";
        error += std::to_string(count) + " protection page(s) pending: ";
        error += first->failure ? first->failure : "restoration";
        error += " at " + std::to_string(first->range.address) +
                 " (error " + std::to_string(first->range.error) + ")";
    }
    if (s.cachePending) {
        if (!error.empty()) error += "; ";
        error += "FlushInstructionCache pending for " + std::to_string(s.cacheAddress) +
                 " + " + std::to_string(s.cacheSize) +
                  " (error " + std::to_string(s.cacheError) + ")";
    }
    if (!s.caves.empty() && (s.failure || cleanup_pending(s))) {
        if (!error.empty()) error += "; ";
        size_t published = 0, retired = 0;
        for (const auto& cave : s.caves) {
            published += cave.life == ExecAllocationLife::Published;
            retired += cave.life == ExecAllocationLife::Retired;
        }
        error += std::to_string(s.caves.size()) + " executable allocation(s) owned (" +
                 std::to_string(published) + " published, " + std::to_string(retired) + " retired)";
        if (published || retired) error += "; published code is retained until confirmed target exit";
    }
    return error;
}

WriteCleanupStatus cleanup_snapshot(const TargetState& s) {
    WriteCleanupStatus status;
    status.pid = s.pid;
    for (const auto& page : s.journal)
        if (page.restorePending) status.protectionRanges.push_back(page.range);
    status.cachePending = s.cachePending;
    status.cacheAddress = s.cacheAddress;
    status.cacheSize = s.cacheSize;
    status.cacheError = s.cacheError;
    status.error = state_error_text(s);
    return status;
}

// shared_ptr's control block is allocated before OpenProcess. Its deleter is
// the last-resort owner even if attach/destruction unwinds through an exception.
void release_state(TargetState* s) noexcept {
    if (!s->handle) { delete s; return; }
    if (!s->failure) state_failure(*s, "retained target handle", ERROR_BUSY);
    OrphanLock lock(true);
    s->orphanNext = orphanHead;
    orphanHead = s;
}

std::shared_ptr<TargetState> make_state(const std::shared_ptr<const TargetOps>& ops, uint32_t pid) {
    return std::shared_ptr<TargetState>(new TargetState(ops, pid, nextRecoveryID.fetch_add(1)), release_state);
}

void close_rejected_state(TargetState& s) noexcept {
    if (s.ops->close_handle(s.ops->context.get(), s.handle)) s.handle = nullptr;
    else state_failure(s, "CloseHandle for rejected replacement", operation_error(s));
}

bool prepare_write(TargetState& s, uintptr_t address, const void* in, size_t size,
                   std::vector<WritePage>& journal, bool allowExecutable) {
    if (!address || !in || !size || size > UINTPTR_MAX - address) {
        state_failure(s, "write span validation", ERROR_INVALID_PARAMETER, address);
        return false;
    }
    SYSTEM_INFO si{};
    s.ops->system_info(s.ops->context.get(), &si);
    size_t pageSize = si.dwPageSize;
    if (!pageSize) {
        state_failure(s, "system page size", ERROR_INVALID_DATA);
        return false;
    }
    uintptr_t end = address + size;
    uintptr_t first = address - address % pageSize;
    uintptr_t last = end - 1 - (end - 1) % pageSize;
    if (pageSize > UINTPTR_MAX - last || first < (uintptr_t)si.lpMinimumApplicationAddress ||
        last + pageSize - 1 > (uintptr_t)si.lpMaximumApplicationAddress) {
        state_failure(s, "write page span validation", ERROR_INVALID_PARAMETER, address);
        return false;
    }
    size_t count = (last - first) / pageSize + 1;
    if (count > journal.max_size()) {
        state_failure(s, "write journal allocation", ERROR_NOT_ENOUGH_MEMORY);
        return false;
    }
    try { journal.resize(count); }
    catch (const std::bad_alloc&) {
        state_failure(s, "write journal allocation", ERROR_NOT_ENOUGH_MEMORY);
        return false;
    }
    catch (const std::length_error&) {
        state_failure(s, "write journal allocation", ERROR_NOT_ENOUGH_MEMORY);
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        uintptr_t page = first + i * pageSize;
        MEMORY_BASIC_INFORMATION mbi{};
        if (s.ops->query_memory(s.ops->context.get(), s.handle, (LPCVOID)page,
                                &mbi, sizeof(mbi)) < sizeof(mbi)) {
            state_failure(s, "VirtualQueryEx write validation", operation_error(s), page);
            return false;
        }
        if (!committed_page(mbi, page, pageSize)) {
            state_failure(s, "committed write coverage", ERROR_INVALID_ADDRESS, page);
            return false;
        }
        const DWORD access = mbi.Protect & 0xff;
        if (!allowExecutable && (access == PAGE_EXECUTE || access == PAGE_EXECUTE_READ ||
            access == PAGE_EXECUTE_READWRITE || access == PAGE_EXECUTE_WRITECOPY)) {
            state_failure(s, "executable data-write refusal", ERROR_ACCESS_DENIED, page);
            return false;
        }
        auto& r = journal[i].range;
        r.address = page;
        r.size = pageSize;
        r.allocationBase = (uintptr_t)mbi.AllocationBase;
        r.allocationProtection = mbi.AllocationProtect;
        r.type = mbi.Type;
    }
    return true;
}

bool partial_read(const TargetState& s, uintptr_t address, void* out, size_t size, SIZE_T& got) noexcept {
    got = 0;
    return s.ops->read_memory(s.ops->context.get(), s.handle, (LPCVOID)address, out, size, &got) && got <= size;
}

bool align_up(uintptr_t value, uintptr_t alignment, uintptr_t& out) noexcept {
    uintptr_t extra = value % alignment ? alignment - value % alignment : 0;
    if (extra > UINTPTR_MAX - value) return false;
    out = value + extra;
    return true;
}
}

std::vector<OrphanTargetRecovery> orphaned_target_recoveries() {
    std::vector<OrphanTargetRecovery> statuses;
    OrphanLock lock(false);
    for (auto* s = orphanHead; s; s = s->orphanNext) {
        std::lock_guard<std::mutex> write(s->write);
        CaveLock caves;
        OrphanTargetRecovery status;
        status.recoveryID = s->recoveryID;
        status.pid = s->pid;
        status.cleanup = cleanup_snapshot(*s);
        status.execAllocations = s->caves;
        status.error = state_error_text(*s);
        statuses.push_back(std::move(status));
    }
    return statuses;
}

bool retry_orphaned_target_recovery(uint64_t recoveryID, std::string* error) {
    if (!recoveryID) {
        if (error) *error = "invalid orphan recovery ID";
        return false;
    }
    DWORD pid = 0;
    std::shared_ptr<void> context;
    bool remoteDebt = false;
    {
        OrphanLock inspect(false);
        for (auto* s = orphanHead; s; s = s->orphanNext) if (s->recoveryID == recoveryID) {
            std::lock_guard<std::mutex> write(s->write);
            pid = s->pid;
            context = s->ops->context;
            remoteDebt = (cleanup_pending(*s) || !s->caves.empty()) &&
                         state_liveness(*s) != TargetLife::Exited;
            break;
        }
    }
    // The registry precedes the orphan/write/cave gates. Re-find the stable ID
    // after acquiring it; another retry may have retired this owner meanwhile.
    std::optional<DebugMutationLock> mutation;
    if (remoteDebt) {
        mutation.emplace(pid, context.get());
        if (!*mutation) {
            if (error) *error = "debugger reservation owns retained remote cleanup; Stop/Retry it first";
            return false;
        }
    }
    OrphanLock lock(true);
    TargetState** link = &orphanHead;
    while (*link && (*link)->recoveryID != recoveryID) link = &(*link)->orphanNext;
    if (*link) {
        TargetState* s = *link;
        bool closed = false;
        {
            std::lock_guard<std::mutex> write(s->write);
            CaveLock caves;
            if (cleanup_state(*s) && release_orphan_caves(*s)) {
                DWORD code = ERROR_SUCCESS;
                if (s->admissionPins.load())
                    state_failure(*s, "orphan recovery with active cleanup admission", ERROR_BUSY);
                else if (state_liveness(*s, &code) == TargetLife::QueryFailed)
                    state_failure(*s, "WaitForSingleObject during orphan recovery", code);
                else if (!s->ops->close_handle(s->ops->context.get(), s->handle))
                    state_failure(*s, "CloseHandle during orphan recovery", operation_error(*s));
                else { s->handle = nullptr; closed = true; }
            }
            if (!closed && error) *error = state_error_text(*s);
        }
        if (closed) {
            *link = s->orphanNext;
            lock.unlock();
            mutation.reset();
            delete s;
            if (error) error->clear();
            return true;
        }
        return false;
    }
    if (error) error->clear();
    return true; // idempotent for an already-retired owner
}

Target::Target() : Target(TargetOps::win32()) {}

Target::Target(TargetOps ops) : ops_(std::make_shared<const TargetOps>(std::move(ops))) {
    if (!ops_->open_process || !ops_->close_handle || !ops_->wait_process || !ops_->last_error ||
        !ops_->system_info || !ops_->native_system_info || !ops_->query_memory || !ops_->protect_memory || !ops_->read_memory ||
        !ops_->write_memory || !ops_->flush_cache || !ops_->alloc_memory || !ops_->free_memory ||
        !ops_->is_wow64 || !ops_->enumerate_modules)
        throw std::invalid_argument("TargetOps must supply every operation");
}

Target::~Target() {
    bool closed = false;
    try { closed = detach(); }
    catch (...) {}
    if (!closed) try {
        auto s = session_lease();
        if (s) {
            std::lock_guard<std::mutex> debug(s->debug);
            if (s->debugger) s->debugger->orphan();
        }
    }
    catch (...) {} // state_'s non-allocating deleter retains any remaining owner.
}

bool Target::attach_custom(TargetOps ops, uint32_t pid, std::string& err) {
    if (!ops.open_process || !ops.close_handle || !ops.wait_process || !ops.last_error ||
        !ops.system_info || !ops.native_system_info || !ops.query_memory || !ops.protect_memory || !ops.read_memory ||
        !ops.write_memory || !ops.flush_cache || !ops.alloc_memory || !ops.free_memory ||
        !ops.is_wow64 || !ops.enumerate_modules) {
        err = "TargetOps must supply every required operation";
        return false;
    }
    if (!detach(&err)) return false;
    {
        std::unique_lock<std::shared_mutex> session(session_mtx_);
        ops_ = std::make_shared<const TargetOps>(std::move(ops));
    }
    return attach(pid, err);
}

bool Target::is_static_pe() const noexcept {
    return attached() && pid() == 0xFFFFFFFEu;
}

bool Target::attach(uint32_t pid, std::string& err) {
    if (!retry_debugger_cleanup(&err)) return false;
    std::shared_ptr<TargetState> retired;
    auto previous = session_lease();
    std::optional<DebugMutationLock> mutation;
    if (previous) {
        mutation.emplace(previous->pid, previous->ops->context.get());
        if (!*mutation && state_liveness(*previous) != TargetLife::Exited) {
            err = "another debugger owner still reserves the current process";
            return false;
        }
    }
    std::unique_lock<std::shared_mutex> session(session_mtx_);
    if (state_ != previous) { err = "concurrent session transition; retry attach"; return false; }
    previous.reset();
    std::shared_ptr<TargetState> replacement;
    try { replacement = make_state(ops_, pid); }
    catch (const std::bad_alloc&) { err = "target recovery owner allocation failed"; return false; }
    // DebugBreakProcess creates a remote break-in thread; its held process
    // handle needs this right before any debugger ownership is acquired.
    replacement->handle = ops_->open_process(ops_->context.get(),
        PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION |
        PROCESS_CREATE_THREAD | SYNCHRONIZE,
        FALSE, pid);
    if (!replacement->handle) {
        err = "OpenProcess failed (error " + std::to_string(operation_error(*replacement)) +
              "). Elevated rights may be required.";
        return false;
    }
    auto reject = [&](const std::string& reason) {
        close_rejected_state(*replacement);
        err = reason;
        if (replacement->handle) err += "; rejected replacement handle retained in orphan recovery";
        return false;
    };
    DWORD code = ERROR_SUCCESS;
    TargetLife life = state_liveness(*replacement, &code);
    if (life != TargetLife::Running)
        return reject(life == TargetLife::Exited ? "replacement process already exited" :
                      "replacement WaitForSingleObject failed (error " + std::to_string(code) + ")");
    if (state_) {
        std::unique_lock<std::mutex> write(state_->write);
        CaveLock caves;
        if (!cleanup_state(*state_)) return reject(state_error_text(*state_));
        if (!state_->caves.empty()) {
            state_failure(*state_, "session transition with owned executable allocations", ERROR_BUSY);
            return reject(state_error_text(*state_));
        }
        if (state_.use_count() != 1 || state_->admissionPins.load()) {
            state_failure(*state_, "session transition with active readers/scans", ERROR_BUSY);
            return reject(state_error_text(*state_));
        }
        code = ERROR_SUCCESS;
        if (state_liveness(*state_, &code) == TargetLife::QueryFailed) {
            state_failure(*state_, "WaitForSingleObject during attach", code);
            return reject(state_error_text(*state_));
        }
        if (!ops_->close_handle(ops_->context.get(), state_->handle)) {
            state_failure(*state_, "CloseHandle during attach", operation_error(*state_));
            return reject(state_error_text(*state_));
        }
        state_->handle = nullptr;
        write.unlock();
        retired = std::move(state_);
    }
    state_ = std::move(replacement);
    clear_scan_unlocked();
    session.unlock();
    mutation.reset();
    retired.reset();
    err.clear();
    return true;
}

bool Target::detach(std::string* error) {
    if (!retry_debugger_cleanup(error)) return false;
    std::shared_ptr<TargetState> retired;
    auto previous = session_lease();
    std::optional<DebugMutationLock> mutation;
    if (previous) {
        mutation.emplace(previous->pid, previous->ops->context.get());
        if (!*mutation && state_liveness(*previous) != TargetLife::Exited) {
            if (error) *error = "another debugger owner still reserves this process";
            return false;
        }
    }
    std::unique_lock<std::shared_mutex> session(session_mtx_);
    if (state_ != previous) {
        if (error) *error = "concurrent session transition; retry detach";
        return false;
    }
    previous.reset();
    if (state_) {
        std::unique_lock<std::mutex> write(state_->write);
        CaveLock caves;
        if (!cleanup_state(*state_)) {
            if (error) *error = state_error_text(*state_);
            return false;
        }
        if (!state_->caves.empty()) {
            state_failure(*state_, "detach with owned executable allocations", ERROR_BUSY);
            if (error) *error = state_error_text(*state_);
            return false;
        }
        if (state_.use_count() != 1 || state_->admissionPins.load()) {
            state_failure(*state_, "detach with active readers/scans", ERROR_BUSY);
            if (error) *error = state_error_text(*state_);
            return false;
        }
        DWORD code = ERROR_SUCCESS;
        if (state_liveness(*state_, &code) == TargetLife::QueryFailed) {
            state_failure(*state_, "WaitForSingleObject during detach", code);
            if (error) *error = state_error_text(*state_);
            return false;
        }
        if (!ops_->close_handle(ops_->context.get(), state_->handle)) {
            state_failure(*state_, "CloseHandle during detach", operation_error(*state_));
            if (error) *error = state_error_text(*state_);
            return false;
        }
        state_->handle = nullptr;
        write.unlock();
        retired = std::move(state_);
    }
    clear_scan_unlocked();
    session.unlock();
    mutation.reset();
    retired.reset();
    if (error) error->clear();
    return true;
}

std::shared_ptr<TargetState> Target::session_lease() const {
    std::shared_lock<std::shared_mutex> session(session_mtx_);
    return state_;
}

uint64_t TargetSessionPin::identity() const noexcept { return state_ ? state_->recoveryID : 0; }
uint32_t TargetSessionPin::pid() const noexcept { return state_ ? state_->pid : 0; }
TargetLife TargetSessionPin::liveness(std::string* error) const {
    if (error) error->clear();
    if (!state_) return TargetLife::Detached;
    DWORD code = ERROR_SUCCESS;
    TargetLife life = state_liveness(*state_, &code);
    if (life == TargetLife::QueryFailed && error) *error = "held process wait failed (Windows error " + std::to_string(code) + ")";
    return life;
}
bool TargetSessionPin::read(uintptr_t address, void* out, size_t size) const {
    if (!state_ || !address || (size && !out) || size > UINTPTR_MAX - address ||
        state_liveness(*state_) != TargetLife::Running) return false;
    SIZE_T got = 0;
    return partial_read(*state_, address, out, size, got) && got == size &&
           state_liveness(*state_) == TargetLife::Running;
}
bool TargetSessionPin::query(uintptr_t address, MEMORY_BASIC_INFORMATION& out) const {
    if (!state_ || state_liveness(*state_) != TargetLife::Running) return false;
    MEMORY_BASIC_INFORMATION result{};
    if (state_->ops->query_memory(state_->ops->context.get(), state_->handle, (LPCVOID)address,
                                  &result, sizeof(result)) != sizeof(result)) return false;
    uintptr_t base = reinterpret_cast<uintptr_t>(result.BaseAddress);
    if (base > address || !result.RegionSize || result.RegionSize > UINTPTR_MAX - base ||
        address - base >= result.RegionSize || state_liveness(*state_) != TargetLife::Running) return false;
    out = result;
    return true;
}
bool TargetSessionPin::modules(std::vector<ModuleEntry>& out, std::string* error, size_t cap) const {
    if (!cap || cap > 4096 || !state_ || !state_->ops->enumerate_modules_checked || state_liveness(*state_) != TargetLife::Running) {
        if (error) *error = "verified module enumeration requires a live exact pin and checked callback";
        return false;
    }
    std::vector<ModuleEntry> result;
    if (!state_->ops->enumerate_modules_checked(state_->ops->context.get(), state_->handle, state_->pid, result, cap) ||
        result.empty() || result.size() > cap || state_liveness(*state_) != TargetLife::Running) {
        if (error) *error = "complete held-process module enumeration failed";
        return false;
    }
    for (size_t i = 0; i < result.size(); ++i) {
        const auto& module = result[i];
        if (!module.base || !module.size || module.size > UINTPTR_MAX - module.base ||
            module.name.empty() || module.name.size() >= MAX_PATH || module.name.find(L'\0') != module.name.npos ||
            module.path.size() >= MAX_PATH || module.path.find(L'\0') != module.path.npos) {
            if (error) *error = "invalid bounded module snapshot";
            return false;
        }
        for (size_t j = 0; j < i; ++j) if (result[j].base == module.base) {
            if (error) *error = "duplicate module base in checked snapshot";
            return false;
        }
    }
    out = std::move(result);
    if (error) error->clear();
    return true;
}
TargetSessionPin Target::pin_session() const { return TargetSessionPin(session_lease()); }

std::shared_ptr<DebugController> Target::reserve_debugger(std::string& error) const {
    auto s = session_lease();
    if (!s || state_liveness(*s) != TargetLife::Running) {
        error = "debugger requires a confirmed live held process";
        return {};
    }
    if (s->pid == GetCurrentProcessId()) {
        error = "native self-debugging is unsupported; use an external target";
        return {};
    }
    if (architecture(&error) != TargetArchitecture::X64) {
        if (error.empty()) error = "external debugger supports native x64 targets only";
        return {};
    }
    std::unique_lock<std::mutex> debug(s->debug);
    if (s->debugger && s->debugger->status().pending()) {
        error = "Find Writes or a debugger transaction still owns this process; stop/retry it first";
        return {};
    }
    if (!s->ops->debugger || (s->ops->context && s->ops->debugger->native)) {
        error = "target operation model has no matching debugger controller";
        return {};
    }
    DebugProcessBinding binding;
    {
        std::lock_guard<std::mutex> write(s->write);
        if (cleanup_pending(*s)) {
            error = "drain memory protection/cache recovery before debugger acquisition";
            return {};
        }
    }
    binding.sessionOwner = s;
    binding.processContext = s->ops->context;
    binding.ops = s->ops->debugger;
    binding.process = s->handle;
    binding.pid = s->pid;
    binding.sessionID = s->recoveryID;
    binding.realm = s->ops->context.get();
    binding.wait_process = s->ops->wait_process;
    binding.process_error = s->ops->last_error;
    binding.moduleContext = s.get();
    binding.module_changed = [](void* context) noexcept {
        static_cast<TargetState*>(context)->moduleGeneration.fetch_add(1);
    };
    debug.unlock();
    // Resolve the actual target's exports, not a guessed local ntdll address or
    // an arbitrary first-chance breakpoint. The controller also binds the TID.
    ModuleEntry ntdll;
    size_t modulesFound = 0, startsFound = 0, trapsFound = 0;
    std::vector<ModuleEntry> checkedModules;
    if (!TargetSessionPin(s).modules(checkedModules, &error)) return {};
    for (const auto& module : checkedModules) if (_wcsicmp(module.name.c_str(), L"ntdll.dll") == 0) {
        ntdll = module;
        ++modulesFound;
    }
    if (modulesFound == 1) for (const auto& entry : module_exports(ntdll.base)) {
        if (entry.name == "DbgUiRemoteBreakin") { binding.bootstrapStart = entry.addr; ++startsFound; }
        if (entry.name == "DbgBreakPoint") { binding.bootstrapTrap = entry.addr; ++trapsFound; }
    }
    auto executable_export = [&](uintptr_t address) {
        if (!address || address < ntdll.base || address - ntdll.base >= ntdll.size) return false;
        MEMORY_BASIC_INFORMATION page{};
        if (s->ops->query_memory(s->ops->context.get(), s->handle, (LPCVOID)address, &page, sizeof(page)) < sizeof(page) ||
            page.State != MEM_COMMIT || page.Type != MEM_IMAGE || (uintptr_t)page.AllocationBase != ntdll.base ||
            (page.Protect & PAGE_GUARD)) return false;
        DWORD protection = page.Protect & 0xFF;
        return protection == PAGE_EXECUTE_READ || protection == PAGE_EXECUTE_READWRITE ||
               protection == PAGE_EXECUTE_WRITECOPY;
    };
    uint8_t trap = 0;
    if (modulesFound != 1 || startsFound != 1 || trapsFound != 1 ||
        !executable_export(binding.bootstrapStart) || !executable_export(binding.bootstrapTrap) ||
        !read_unlocked(*s, binding.bootstrapTrap, &trap, sizeof(trap)) || trap != 0xCC) {
        error = "cannot independently identify the target's debugger bootstrap entry/trap";
        return {};
    }
    const uintptr_t bootstrapStart = binding.bootstrapStart, bootstrapTrap = binding.bootstrapTrap;
    auto controller = DebugController::reserve(std::move(binding), error);
    if (controller) {
        { std::lock_guard<std::mutex> lock(s->debug); s->debugger = controller; }
        bool memoryPending = false;
        std::string memoryError;
        try { memoryPending = !memory_admission_clean(s->pid, s->ops->context.get(), memoryError); }
        catch (...) {
            try { if (!controller->stop()) controller->orphan(); }
            catch (...) { controller->orphan(); }
            throw;
        }
        uint8_t currentTrap = 0;
        bool bootstrapCurrent = !memoryPending && executable_export(bootstrapStart) && executable_export(bootstrapTrap);
        // The claim closes the writer race. No other attachment may create new
        // debt between this final validation and the worker's acquisition.
        bootstrapCurrent = bootstrapCurrent && read_unlocked(*s, bootstrapTrap, &currentTrap, sizeof(currentTrap)) &&
                           currentTrap == 0xCC;
        if (memoryPending || !bootstrapCurrent) {
            std::string cleanupError;
            bool released = controller->stop(&cleanupError);
            if (!released) controller->orphan();
            error = memoryPending ? "memory cleanup changed during debugger admission; drain it before starting" :
                                    "debugger bootstrap mapping/bytes changed during admission";
            if (memoryPending && !memoryError.empty()) error += "; " + memoryError;
            if (!released) error += "; reservation cleanup retained: " + cleanupError;
            return {};
        }
    }
    return controller;
}

DebugControllerStatus Target::debugger_status() const {
    auto s = session_lease();
    if (!s) return {};
    std::shared_ptr<DebugController> controller;
    { std::lock_guard<std::mutex> debug(s->debug); controller = s->debugger; }
    return controller ? controller->status() : DebugControllerStatus{};
}

bool Target::retry_debugger_cleanup(std::string* error) const {
    auto s = session_lease();
    if (!s) { if (error) error->clear(); return true; }
    std::shared_ptr<DebugController> controller;
    { std::lock_guard<std::mutex> debug(s->debug); controller = s->debugger; }
    if (!controller || !controller->status().pending()) {
        if (error) error->clear();
        return true;
    }
    return controller->retry(error);
}

bool Target::run_stopped(DebugStoppedWork work, DebugStoppedWork recovery, std::string& error) const {
    auto s = session_lease();
    if (!s) { error = "attach to a target before a stopped transaction"; return false; }
    // A reservation whose acquisition failed on thread churn never invoked the
    // work callback (acquire_initial returns before work). Releasing it and taking
    // a fresh reservation is therefore a safe, bounded retry; any other failure
    // (including a conflict such as an already-enabled DR0) is returned at once.
    for (int attempt = 0; attempt < kAcquireAttempts; ++attempt) {
        auto controller = reserve_debugger(error);
        if (!controller) return false;
        if (controller->run_stopped(work, recovery, error)) return true;
        if (!controller->status().retryableAcquire || attempt + 1 >= kAcquireAttempts) return false;
        std::string cleanup;
        if (!controller->stop(&cleanup)) {
            controller->orphan();
            error += "; churn retry could not release its reservation: " + cleanup;
            return false;
        }
    }
    return false;
}

bool Target::attached() const {
    std::shared_lock<std::shared_mutex> session(session_mtx_);
    return state_ && state_->handle;
}

uint32_t Target::pid() const {
    std::shared_lock<std::shared_mutex> session(session_mtx_);
    return state_ ? state_->pid : 0;
}

TargetLife Target::liveness(std::string* error) const {
    std::shared_lock<std::shared_mutex> session(session_mtx_);
    if (error) error->clear();
    if (!state_) return TargetLife::Detached;
    DWORD code = ERROR_SUCCESS;
    TargetLife life = state_liveness(*state_, &code);
    if (life == TargetLife::QueryFailed && error)
        *error = "WaitForSingleObject failed (error " + std::to_string(code) + ")";
    return life;
}

bool Target::alive() const { return liveness() == TargetLife::Running; }

std::vector<ModuleEntry> Target::modules_unlocked(const TargetState& s) {
    if (state_liveness(s) != TargetLife::Running) return {};
    auto modules = s.ops->enumerate_modules(s.ops->context.get(), s.handle, s.pid);
    // Toolhelp enumerates a PID, not a handle. Do not publish a reused PID's modules.
    if (state_liveness(s) != TargetLife::Running) modules.clear();
    return modules;
}

std::vector<ModuleEntry> Target::modules() const {
    auto s = session_lease();
    return s ? modules_unlocked(*s) : std::vector<ModuleEntry>();
}

std::vector<RegionEntry> Target::regions_unlocked(const TargetState& s) {
    std::vector<RegionEntry> regions;
    SYSTEM_INFO si{};
    s.ops->system_info(s.ops->context.get(), &si);
    uintptr_t addr = (uintptr_t)si.lpMinimumApplicationAddress;
    uintptr_t limit = (uintptr_t)si.lpMaximumApplicationAddress;
    while (addr < limit) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (s.ops->query_memory(s.ops->context.get(), s.handle, (LPCVOID)addr,
                                &mbi, sizeof(mbi)) < sizeof(mbi)) break;
        uintptr_t base = (uintptr_t)mbi.BaseAddress;
        if (base > addr || mbi.RegionSize > UINTPTR_MAX - base) break;
        if (mbi.State == MEM_COMMIT) {
            regions.push_back({base, mbi.RegionSize, mbi.Protect, mbi.State, mbi.Type});
        }
        uintptr_t next = base + mbi.RegionSize;
        if (next <= addr) break;
        addr = next;
    }
    return regions;
}

std::vector<RegionEntry> Target::regions() const {
    auto s = session_lease();
    return s ? regions_unlocked(*s) : std::vector<RegionEntry>();
}

bool Target::read_unlocked(const TargetState& s, uintptr_t addr, void* out, size_t n) {
    if ((n && !out) || n > UINTPTR_MAX - addr) return false;
    SIZE_T got = 0;
    return partial_read(s, addr, out, n, got) && got == n;
}

bool Target::read(uintptr_t addr, void* out, size_t n) const {
    auto s = session_lease();
    return s && read_unlocked(*s, addr, out, n);
}

bool Target::write(uintptr_t addr, const void* in, size_t n) const {
    return TargetSessionPin(session_lease()).write(addr, in, n);
}

bool Target::write_data(uintptr_t addr, const void* in, size_t n) const {
    return TargetSessionPin(session_lease()).write(addr, in, n, false);
}

bool Target::can_write_code() const noexcept {
    auto s = session_lease();
    return s && s->ops->enumerate_threads && s->ops->open_thread && s->ops->suspend_thread &&
           s->ops->resume_thread && s->ops->get_thread_context;
}

// Thread-stopped executable write.
//
// A raw WriteProcessMemory can be observed by a thread that is executing the
// bytes being replaced: the CPU may fetch a partially updated instruction and
// fault, killing the game. This suspends every other thread, proves none is
// parked inside the range unless it is exactly on a boundary we are replacing
// whole instructions at, performs the ordinary journaled write, and resumes.
//
// Ordering rules kept from the rest of the backend: no lock is held while the
// target is suspended (a suspended thread cannot hold our locks, but holding
// ours across a potentially long suspend is still wrong), and every thread we
// suspend is resumed exactly once even on failure.
bool Target::write_code(uintptr_t addr, const void* in, size_t n,
                        const std::vector<uint32_t>& instructionOffsets,
                        std::string* error) const {
    auto lease = session_lease();
    if (!lease) { if (error) *error = "attach to a target before patching code"; return false; }
    auto& s = *lease;
    if (!n) { if (error) *error = "empty code patch"; return false; }
    if (!can_write_code()) {
        if (error) *error = "this target model has no thread control, so a safe code patch is unavailable";
        return false;
    }

    struct Held {
        HANDLE handle = nullptr;
        DWORD tid = 0;
    };
    std::vector<Held> held;
    held.reserve(256);

    auto release_all = [&]() noexcept {
        for (auto& h : held) {
            if (!h.handle) continue;
            s.ops->resume_thread(s.ops->context.get(), h.handle);
            s.ops->close_handle(s.ops->context.get(), h.handle);
            h.handle = nullptr;
        }
        held.clear();
    };

    // A thread set can change while we suspend it. Retry a bounded number of
    // times; a stable pass means every thread we suspended is still every live
    // thread.
    constexpr int kStableAttempts = 4;
    for (int attempt = 0; attempt < kStableAttempts; ++attempt) {
        std::vector<DWORD> tids;
        if (!s.ops->enumerate_threads(s.ops->context.get(), s.pid, tids)) {
            if (error) *error = "could not enumerate the target's threads";
            release_all();
            return false;
        }

        held.clear();
        bool suspendedAll = true;
        for (DWORD tid : tids) {
            if (tid == GetCurrentThreadId()) continue;
            HANDLE thread = s.ops->open_thread(s.ops->context.get(), tid);
            if (!thread) {
                // ERROR_INVALID_PARAMETER means the thread is gone between the
                // snapshot and the open, which is benign.
                if (s.ops->last_error(s.ops->context.get()) == ERROR_INVALID_PARAMETER) continue;
                suspendedAll = false;
                break;
            }
            if (s.ops->suspend_thread(s.ops->context.get(), thread) == (DWORD)-1) {
                DWORD code = STILL_ACTIVE;
                const bool dead = s.ops->thread_exit_code && s.ops->thread_exit_code(s.ops->context.get(), thread, &code) &&
                                  code != STILL_ACTIVE;
                s.ops->close_handle(s.ops->context.get(), thread);
                if (dead) continue;      // exited under us; cannot execute anything
                suspendedAll = false;
                break;
            }
            held.push_back({thread, tid});
        }
        if (!suspendedAll) {
            release_all();
            if (error) *error = "a live thread could not be suspended; no bytes were written";
            return false;
        }

        // Re-enumerate: if the set grew, a new thread could run through the patch.
        std::vector<DWORD> after;
        if (!s.ops->enumerate_threads(s.ops->context.get(), s.pid, after)) {
            release_all();
            if (error) *error = "could not re-enumerate threads; no bytes were written";
            return false;
        }
        bool stable = true;
        for (DWORD tid : after) {
            if (tid == GetCurrentThreadId()) continue;
            const bool have = std::any_of(held.begin(), held.end(),
                                          [tid](const Held& h) { return h.tid == tid; });
            if (!have) { stable = false; break; }
        }
        if (!stable) {
            release_all();
            continue;                    // churn; try again
        }

        // Prove no suspended thread is inside the range at an unsafe offset.
        for (auto& h : held) {
            CONTEXT context{};
            context.ContextFlags = CONTEXT_CONTROL;
            if (!s.ops->get_thread_context(s.ops->context.get(), h.handle, &context)) {
                release_all();
                if (error) *error = "could not read a suspended thread's context; no bytes were written";
                return false;
            }
            const uintptr_t rip = static_cast<uintptr_t>(context.Rip);
            if (rip < addr || rip >= addr + n) continue;
            const uint32_t offset = static_cast<uint32_t>(rip - addr);
            const bool boundary = std::find(instructionOffsets.begin(), instructionOffsets.end(), offset) !=
                                  instructionOffsets.end();
            if (!boundary) {
                release_all();
                if (error)
                    *error = "a thread is executing inside the bytes being replaced (offset +" +
                             std::to_string(offset) + "); no bytes were written";
                return false;
            }
            // On a boundary it will execute the new bytes from their start, which
            // is safe: whole instructions were replaced.
        }

        // Write while everything else is stopped. Target::write takes its own
        // locks, so none are held here.
        const bool ok = Target::write(addr, in, n);
        release_all();
        if (!ok && error) {
            *error = "the write failed; the original bytes were restored";
        }
        return ok;
    }

    release_all();
    if (error) *error = "the target's thread set did not stabilise; no bytes were written";
    return false;
}

bool TargetSessionPin::write(uintptr_t addr, const void* in, size_t n, bool allowExecutable) const {
    auto lease = state_;
    if (!lease) return false;
    auto& s = *lease;
    DebugMutationLock mutation(s.pid, s.ops->context.get());
    if (!mutation) return false;
    std::lock_guard<std::mutex> write(s.write);
    CaveLock caves;
    if (!cleanup_state(s)) return false;
    state_failure(s);
    bool publishes = false;
    if (!admit_cave_write(s, addr, n, publishes)) return false;
    std::vector<WritePage> journal;
    if (!prepare_write(s, addr, in, n, journal, allowExecutable)) return false;
    s.journal = std::move(journal);
    s.memoryCleanupPending.store(true);
    register_caves(s); // sticky ownership is visible before any permission acquisition
    for (auto& page : s.journal) {
        DWORD old = 0;
        if (!s.ops->protect_memory(s.ops->context.get(), s.handle, (LPVOID)page.range.address,
                                  page.range.size, allowExecutable ? PAGE_EXECUTE_READWRITE | PAGE_TARGETS_NO_UPDATE : PAGE_READWRITE, &old)) {
            state_failure(s, "VirtualProtectEx acquisition", operation_error(s), page.range.address);
            cleanup_state(s);
            return false;
        }
        page.range.originalProtection = old; // actual full DWORD, not queried Protect
        page.restorePending = true;         // arming cannot allocate
        const DWORD access = old & 0xff;
        if (!allowExecutable && ((old & (PAGE_GUARD | PAGE_NOACCESS)) || access == PAGE_EXECUTE ||
            access == PAGE_EXECUTE_READ || access == PAGE_EXECUTE_READWRITE || access == PAGE_EXECUTE_WRITECOPY)) {
            state_failure(s, "data mapping changed during write admission", ERROR_ACCESS_DENIED, page.range.address);
            cleanup_state(s);
            return false;
        }
    }
    s.cacheAddress = addr;
    s.cacheSize = n;
    s.cacheError = ERROR_SUCCESS;
    s.cachePending = true; // before every attempted WPM, including false/zero transfers
    if (publishes) publish_caves(s); // no allocation can fail after publication becomes possible
    SIZE_T put = 0;
    BOOL written = s.ops->write_memory(s.ops->context.get(), s.handle, (LPVOID)addr, in, n, &put);
    if (!written || put != n)
        state_failure(s, "WriteProcessMemory", written ? ERROR_PARTIAL_COPY : operation_error(s), addr);
    bool cleaned = cleanup_state(s);
    return written && put == n && cleaned;
}

bool Target::retry_write_cleanup(std::string* error) const {
    return TargetSessionPin(session_lease()).retry_write_cleanup(error);
}

bool TargetSessionPin::retry_write_cleanup(std::string* error) const {
    auto s = state_;
    if (!s) { if (error) error->clear(); return true; }
    DebugMutationLock mutation(s->pid, s->ops->context.get());
    if (!mutation && state_liveness(*s) != TargetLife::Exited) {
        if (error) *error = "debugger reservation owns memory recovery; Stop/Retry that owner first";
        return false;
    }
    std::lock_guard<std::mutex> write(s->write);
    CaveLock caves;
    bool cleaned = cleanup_state(*s);
    if (cleaned) state_failure(*s);
    if (error) *error = cleaned ? std::string() : state_error_text(*s);
    return cleaned;
}

WriteCleanupStatus Target::write_cleanup_status() const {
    std::shared_lock<std::shared_mutex> session(session_mtx_);
    if (!state_) return {};
    std::lock_guard<std::mutex> write(state_->write);
    CaveLock caves;
    return cleanup_snapshot(*state_);
}

TargetArchitecture Target::architecture(std::string* error) const {
    if (error) error->clear();
    auto s = session_lease();
    if (!s) {
        if (error) *error = "attach to a target process first";
        return TargetArchitecture::Unknown;
    }
    DWORD code = ERROR_SUCCESS;
    const auto life = state_liveness(*s, &code);
    if (life != TargetLife::Running) {
        if (error) *error = life == TargetLife::Exited ? "target process exited" :
                            "cannot confirm a live target for architecture detection (Windows error " +
                            std::to_string(code) + ")";
        return TargetArchitecture::Unknown;
    }
    BOOL wow = FALSE;
    if (!s->ops->is_wow64(s->ops->context.get(), s->handle, &wow)) {
        if (error) *error = "could not determine target architecture (IsWow64Process error " +
                            std::to_string(operation_error(*s)) + ")";
        return TargetArchitecture::Unknown;
    }
    SYSTEM_INFO native{};
    s->ops->native_system_info(s->ops->context.get(), &native);
    if (native.wProcessorArchitecture != PROCESSOR_ARCHITECTURE_AMD64) {
        if (error) *error = "x64 code generation requires a native AMD64 Windows host";
        return TargetArchitecture::Unknown;
    }
    return wow ? TargetArchitecture::X86 : TargetArchitecture::X64;
}

// Allocate RWX memory in the target, preferring a block within +-2GB of
// `prefer` so a 5-byte E9 detour can reach it. Probes free regions outward from
// `prefer` (up first, then down) on the 64 KB allocation granularity, then falls
// back to letting the OS pick any address.
uintptr_t Target::alloc_exec(uintptr_t prefer, size_t size) {
    auto lease = session_lease();
    if (!lease) return 0;
    auto& s = *lease;
    DebugMutationLock mutation(s.pid, s.ops->context.get());
    if (!mutation) return 0;
    std::lock_guard<std::mutex> write(s.write);
    CaveLock caves;
    if (!cleanup_state(s) || !size) return 0;
    const uintptr_t GRAN = 0x10000;                 // VirtualAlloc granularity
    const uintptr_t SPAN = 0x7FFF0000ULL;           // stay inside +-2GB
    SYSTEM_INFO si{};
    ops_->system_info(ops_->context.get(), &si);
    uintptr_t minA = (uintptr_t)si.lpMinimumApplicationAddress;
    uintptr_t maxA = (uintptr_t)si.lpMaximumApplicationAddress;
    if (maxA < minA || size > maxA - minA || (prefer && (prefer < minA || prefer > maxA))) return 0;
    uintptr_t span = 0;
    if (!si.dwPageSize || !align_up(size, si.dwPageSize, span)) return 0;
    try { s.caves.reserve(s.caves.size() + 1); }
    catch (const std::bad_alloc&) {
        state_failure(s, "executable lifetime owner allocation", ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    catch (const std::length_error&) {
        state_failure(s, "executable lifetime owner allocation", ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    const auto own = [&](LPVOID p) {
        if (!p) return uintptr_t{0};
        s.caves.push_back({(uintptr_t)p, size, (size_t)span, s.recoveryID, ExecAllocationLife::Unpublished});
        register_caves(s); // reserved before VirtualAllocEx; insertion cannot allocate
        if (span > UINTPTR_MAX - (uintptr_t)p) {
            state_failure(s, "executable allocation extent overflow", ERROR_INVALID_ADDRESS, (uintptr_t)p);
            return uintptr_t{0}; // backend ownership survives an invalid injected allocator result
        }
        return (uintptr_t)p;
    };

    if (prefer) {
        uintptr_t lo = (prefer > SPAN) ? prefer - SPAN : minA;
        uintptr_t hi = SPAN < maxA - prefer ? prefer + SPAN : maxA;
        if (lo < minA) lo = minA;

        // Walk up from `prefer`, then down, taking the first free hole that fits.
        for (int dir = 0; dir < 2; ++dir) {
            uintptr_t probe = prefer & ~(GRAN - 1);
            if (dir == 0 && !align_up(prefer, GRAN, probe)) continue;
            while (probe >= lo && probe <= hi) {
                MEMORY_BASIC_INFORMATION mbi{};
                if (ops_->query_memory(ops_->context.get(), s.handle, (LPCVOID)probe,
                                       &mbi, sizeof(mbi)) < sizeof(mbi)) break;
                uintptr_t rbase = (uintptr_t)mbi.BaseAddress;
                if (rbase > probe || !mbi.RegionSize || mbi.RegionSize > UINTPTR_MAX - rbase) break;
                if (mbi.State == MEM_FREE) {
                    // align the candidate up to granularity inside this hole
                    uintptr_t cand = 0;
                    if (!align_up(rbase, GRAN, cand)) break;
                    uintptr_t rend = rbase + mbi.RegionSize;
                    if (cand <= rend && size <= rend - cand && cand >= lo && cand <= hi) {
                        void* p = ops_->alloc_memory(ops_->context.get(), s.handle, (LPVOID)cand, size,
                                                    MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
                        if (p) return own(p);
                    }
                }
                if (dir == 0) {
                    uintptr_t next = rbase + mbi.RegionSize;
                    if (next <= probe) break;
                    if (!align_up(next, GRAN, probe)) break;
                } else {
                    if (rbase < GRAN) break;
                    uintptr_t prev = rbase - GRAN;
                    if (prev >= probe) break;
                    probe = prev & ~(GRAN - 1);
                }
            }
        }
    }
    // A far allocation is not permission for an inline-data entry detour. The
    // caller must reject unreachable rel32 publication rather than fall back.
    void* p = ops_->alloc_memory(ops_->context.get(), s.handle, nullptr, size,
                                MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    return own(p);
}

bool Target::free_exec(uintptr_t addr) {
    auto s = session_lease();
    if (!s) return false;
    DebugMutationLock mutation(s->pid, s->ops->context.get());
    if (!mutation && state_liveness(*s) != TargetLife::Exited) return false;
    std::lock_guard<std::mutex> write(s->write);
    CaveLock caves;
    if (!cleanup_state(*s) || !addr) return false;
    state_failure(*s);
    return release_cave(*s, addr, false);
}

bool Target::release_exec(uintptr_t addr) {
    auto s = session_lease();
    if (!s) return false;
    DebugMutationLock mutation(s->pid, s->ops->context.get());
    if (!mutation && state_liveness(*s) != TargetLife::Exited) return false;
    std::lock_guard<std::mutex> write(s->write);
    CaveLock caves;
    if (!cleanup_state(*s) || !addr) return false;
    state_failure(*s);
    return release_cave(*s, addr, true);
}

std::vector<ExecAllocationStatus> Target::exec_allocations() const {
    return TargetSessionPin(session_lease()).exec_allocations();
}

std::vector<ExecAllocationStatus> TargetSessionPin::exec_allocations() const {
    auto s = state_;
    if (!s) return {};
    std::lock_guard<std::mutex> write(s->write);
    CaveLock caves;
    if (state_liveness(*s) == TargetLife::Exited) return {};
    std::vector<ExecAllocationStatus> status;
    for (auto* owner = caveHead; owner; owner = owner->caveNext)
        if (!owner->caves.empty() && same_cave_process(*s, *owner))
            status.insert(status.end(), owner->caves.begin(), owner->caves.end());
    return status;
}

uintptr_t Target::module_base(const std::wstring& name) const {
    auto s = session_lease();
    if (!s) return 0;
    std::wstring want = name;
    for (auto& c : want) c = (wchar_t)towlower(c);
    for (const auto& m : modules_unlocked(*s)) {
        std::wstring n = m.name;
        for (auto& c : n) c = (wchar_t)towlower(c);
        if (n == want) return m.base;
    }
    return 0;
}

void Target::clear_scan_unlocked() {
    std::lock_guard<std::mutex> lk(mtx_);
    ++scan_generation_;
    results_.clear();
    last_.clear();
}

void Target::clear_scan() {
    std::shared_lock<std::shared_mutex> session(session_mtx_);
    clear_scan_unlocked();
}

ScanType Target::scan_type() const {
    std::shared_lock<std::shared_mutex> session(session_mtx_);
    std::lock_guard<std::mutex> lk(mtx_);
    return stype_;
}

size_t Target::result_count() const {
    std::shared_lock<std::shared_mutex> session(session_mtx_);
    std::lock_guard<std::mutex> lk(mtx_);
    return results_.size();
}

std::vector<uintptr_t> Target::results_snapshot(size_t max) const {
    std::shared_lock<std::shared_mutex> session(session_mtx_);
    std::lock_guard<std::mutex> lk(mtx_);
    size_t n = results_.size() < max ? results_.size() : max;
    return std::vector<uintptr_t>(results_.begin(), results_.begin() + n);
}

std::vector<uintptr_t> Target::results_page(size_t offset, size_t count) const {
    std::shared_lock<std::shared_mutex> session(session_mtx_);
    std::lock_guard<std::mutex> lk(mtx_);
    if (offset >= results_.size()) return {};
    size_t end = offset + (std::min)(count, results_.size() - offset);
    return std::vector<uintptr_t>(results_.begin() + offset, results_.begin() + end);
}

template<class T>
static T scan_scalar_at(const uint8_t* p) {
    T value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static ScanValue read_scan_value(const uint8_t* p, ScanType t) {
    switch (t) {
        case ScanType::I8: return int64_t{scan_scalar_at<int8_t>(p)};
        case ScanType::I16: return int64_t{scan_scalar_at<int16_t>(p)};
        case ScanType::I32: return int64_t{scan_scalar_at<int32_t>(p)};
        case ScanType::I64: return scan_scalar_at<int64_t>(p);
        case ScanType::F32: return double{scan_scalar_at<float>(p)};
        case ScanType::F64: return scan_scalar_at<double>(p);
    }
    return int64_t{0};
}

bool prepare_scan_value(ScanType t, ScanValue& value) {
    if (t < ScanType::I8 || t > ScanType::F64) return false;
    if (t == ScanType::F32 || t == ScanType::F64) {
        if (const auto* integer = std::get_if<int64_t>(&value)) value = static_cast<double>(*integer);
        const double number = std::get<double>(value);
        if (!std::isfinite(number)) return false;
        if (t == ScanType::F32) {
            // Validate native conversion without an out-of-range float cast,
            // while retaining the double query used by the tolerance predicate.
            char token[64];
            const auto written = std::to_chars(token, token + sizeof(token), number,
                std::chars_format::general, std::numeric_limits<double>::max_digits10);
            if (written.ec != std::errc()) return false;
            float native = 0;
            const auto parsed = std::from_chars(token, written.ptr, native, std::chars_format::general);
            return parsed.ec == std::errc() && parsed.ptr == written.ptr && std::isfinite(native);
        }
        return true;
    }
    if (const auto* floating = std::get_if<double>(&value)) {
        const double number = *floating;
        // INT64_MAX rounds to +2^63 as a double, so the upper bound is exclusive.
        if (!std::isfinite(number) || number != std::trunc(number) ||
            number < -0x1p63 || number >= 0x1p63) return false;
        value = static_cast<int64_t>(number);
    }
    const int64_t integer = std::get<int64_t>(value);
    switch (t) {
        case ScanType::I8: return integer >= INT8_MIN && integer <= INT8_MAX;
        case ScanType::I16: return integer >= INT16_MIN && integer <= INT16_MAX;
        case ScanType::I32: return integer >= INT32_MIN && integer <= INT32_MAX;
        case ScanType::I64: return true;
        default: return false;
    }
}

static bool approx(const ScanValue& a, const ScanValue& b, ScanType t) {
    if (t != ScanType::F32 && t != ScanType::F64)
        return std::get<int64_t>(a) == std::get<int64_t>(b);
    const double current = std::get<double>(a), reference = std::get<double>(b);
    return std::fabs(current - reference) <=
           0.01 * (std::fabs(reference) > 1.0 ? std::fabs(reference) : 1.0);
}

static const size_t kScanCap = 2'000'000;
// Each unknown-scan entry costs ~24 bytes (address + ScanValue) and the Debug
// heap adds overhead, so 12M was ~300 MB per worker before any growth. 4M keeps
// a full unknown scan inside a few hundred MB and is still far more candidates
// than a narrowing loop needs; exceeding it is reported as 'capped'.
static const size_t kUnknownCap = 4'000'000;

// ── Parallel region scanning ─────────────────────────────────────────────────
// The target's usable regions are split into fixed-size jobs and consumed by a
// pool of worker threads (one per core). Each worker reads a job with a single
// large ReadProcessMemory and appends matches to its own thread-local vectors,
// so there is no shared-state contention in the hot loop; results merge at the
// end. This turns multi-minute scans on big 64-bit games into a few seconds.
namespace {
struct ScanJob { uintptr_t base; size_t size; };
struct LocalOut {
    std::vector<uintptr_t> a;
    std::vector<ScanValue> v;
    // Hard per-worker ceiling. The old design applied `cap` only when merging
    // results, so an unknown scan (which matches every slot) allocated until the
    // process died: a worker thread threw bad_alloc, nothing caught it, and
    // std::terminate aborted the tool. Each chunk callback must stop at this.
    size_t cap = (std::numeric_limits<size_t>::max)();
    bool full() const noexcept { return a.size() >= cap; }
};
// per-chunk callback: inspect [buf,buf+len) that lives at `base`, append hits.
using ChunkFn = std::function<void(const uint8_t*, size_t, uintptr_t, LocalOut&)>;
}

static bool run_parallel(const TargetState& state, const std::vector<RegionEntry>& regs, bool writable_only,
                         size_t overlap, size_t cap,
                         std::atomic<bool>* cancel, std::atomic<float>* progress,
                         const ChunkFn& fn,
                         std::vector<uintptr_t>& outA, std::vector<ScanValue>& outV) {
    const size_t CHUNK = 16u << 20;   // 16 MB reads amortise RPM overhead
    std::vector<ScanJob> jobs;
    for (const auto& r : regs) {
        bool usable = writable_only ? is_writable(r.protect) : is_readable(r.protect);
        if (!usable) continue;
        size_t step = (overlap < CHUNK) ? (CHUNK - overlap) : CHUNK;
        for (size_t off = 0; off < r.size; off += step) {
            size_t len = r.size - off;
            if (len > CHUNK) len = CHUNK;
            jobs.push_back({r.base + off, len});
            if (len < CHUNK) break;
        }
    }
    uint64_t total = 0;
    for (const auto& j : jobs) total += j.size;
    if (!total) total = 1;

    unsigned nthreads = std::thread::hardware_concurrency();
    if (!nthreads) nthreads = 4;
    if ((size_t)nthreads > jobs.size()) nthreads = (unsigned)(jobs.empty() ? 1 : jobs.size());

    std::atomic<size_t> nextJob{0};
    std::atomic<uint64_t> done{0};
    std::atomic<bool> overflow{false};
    std::vector<LocalOut> locals(nthreads);
    // Bound each worker's growth so the total stays near `cap`. Without this the
    // cap was only enforced after the whole scan had already been materialised.
    const size_t perWorker = (nthreads && cap / nthreads > 1024) ? (cap / nthreads) : cap;
    for (auto& l : locals) {
        l.cap = perWorker;
        l.a.reserve(perWorker < 65536 ? perWorker : 65536);
        l.v.reserve(l.a.capacity());
    }

    auto worker = [&](unsigned tid) {
        std::vector<uint8_t> buf;
        LocalOut& out = locals[tid];
        for (;;) {
            if (cancel && cancel->load()) break;
            if (overflow.load(std::memory_order_relaxed)) break;
            size_t i = nextJob.fetch_add(1);
            if (i >= jobs.size()) break;
            const ScanJob& job = jobs[i];
            if (out.full()) break;                 // this worker has its share
            try {
                buf.resize(job.size);
                SIZE_T got = 0;
                if (partial_read(state, job.base, buf.data(), job.size, got) && got > 0)
                    fn(buf.data(), (size_t)got, job.base, out);
            } catch (const std::bad_alloc&) {
                // An out-of-memory worker must not take the process down.
                overflow.store(true, std::memory_order_relaxed);
                break;
            } catch (...) {
                overflow.store(true, std::memory_order_relaxed);
                break;
            }
            uint64_t d = done.fetch_add(job.size) + job.size;
            if (progress) progress->store((float)((double)d / (double)total));
        }
    };

    std::vector<std::thread> pool;
    pool.reserve(nthreads - 1);
    try {
        for (unsigned t = 1; t < nthreads; ++t) pool.emplace_back(worker, t);
        worker(0);                   // run one worker on this thread too
    } catch (...) {
        for (auto& th : pool) th.join();
        throw;
    }
    for (auto& th : pool) th.join();
    if (progress) progress->store(1.0f);

    size_t tot = 0;
    for (auto& l : locals) tot += l.a.size();
    outA.reserve(tot < cap ? tot : cap);
    outV.reserve(tot < cap ? tot : cap);
    for (auto& l : locals) {
        for (size_t i = 0; i < l.a.size() && outA.size() < cap; ++i) {
            outA.push_back(l.a[i]);
            // A caller that only needs addresses (pattern_match_count) leaves
            // `v` empty. Never index past it: a size mismatch is a caller bug,
            // not a reason to abort the process.
            outV.push_back(i < l.v.size() ? l.v[i] : ScanValue{});
        }
        if (outA.size() >= cap) break;
    }
    // Report truncation when either the global cap was reached or a worker had
    // to stop early (including an allocation failure it survived).
    bool truncated = overflow.load(std::memory_order_relaxed) || tot > cap;
    for (const auto& l : locals) if (l.full()) truncated = true;
    return truncated;
}

// ── Exact-value chunk scanning (scalar + AVX2) ───────────────────────────────

// The reference implementation. Everything else must agree with this exactly.
static void scan_chunk_scalar(const uint8_t* buf, size_t len, uintptr_t base,
                              ScanType t, ScanValue value, LocalOut& out) {
    if (!prepare_scan_value(t, value)) return;
    const size_t ts = type_size(t);
    for (size_t o = 0; o + ts <= len; o += ts) {
        ScanValue current = read_scan_value(buf + o, t);
        if (approx(current, value, t)) { out.a.push_back(base + o); out.v.push_back(current); }
    }
}

// Runtime AVX2 detection (CPU bit + OS having enabled YMM state).
static bool cpu_has_avx2() {
    static const bool cached = [] {
        bool ok = false;
        int info[4] = { 0, 0, 0, 0 };
        __cpuid(info, 0);
        if (info[0] >= 7) {
            int i1[4] = { 0, 0, 0, 0 };
            __cpuid(i1, 1);
            const bool osxsave = (i1[2] & (1 << 27)) != 0;
            const bool avx = (i1[2] & (1 << 28)) != 0;
            int i7[4] = { 0, 0, 0, 0 };
            __cpuidex(i7, 7, 0);
            const bool avx2 = (i7[1] & (1 << 5)) != 0;
            if (osxsave && avx && avx2)
                ok = (_xgetbv(0) & 0x6) == 0x6; // XMM + YMM state enabled by the OS
        }
        return ok;
    }();
    return cached;
}

// AVX2-accelerated exact scan for the two types that dominate real use (int32
// and float): 8 elements are tested per instruction.
//
// The vector compare is only ever used as a *prefilter* - every lane it accepts
// is re-checked with `approx()`, the same predicate the scalar path uses. That
// makes the output identical to the scalar path by construction (float rounding
// in the band maths can only ever admit extra candidates, never drop a real
// match), while rejecting the overwhelming majority of memory ~8x faster.
// `scan_paths_agree()` proves the equivalence on every build.
static void scan_chunk_exact(const uint8_t* buf, size_t len, uintptr_t base,
                             ScanType t, ScanValue value, LocalOut& out) {
    if (!prepare_scan_value(t, value)) return;
    const size_t ts = type_size(t);

    if (cpu_has_avx2() && t == ScanType::I32 && len >= 32) {
        const __m256i want = _mm256_set1_epi32(static_cast<int32_t>(std::get<int64_t>(value)));
        size_t o = 0;
        for (; o + 32 <= len; o += 32) {
            __m256i v = _mm256_loadu_si256((const __m256i*)(buf + o));
            unsigned m = (unsigned)_mm256_movemask_ps(
                _mm256_castsi256_ps(_mm256_cmpeq_epi32(v, want)));
            while (m) {
                unsigned long i = 0;
                _BitScanForward(&i, m);
                m &= m - 1;
                size_t off = o + (size_t)i * 4;
                ScanValue current = read_scan_value(buf + off, t);
                if (approx(current, value, t)) { out.a.push_back(base + off); out.v.push_back(current); }
            }
        }
        for (; o + ts <= len; o += ts) {
            ScanValue current = read_scan_value(buf + o, t);
            if (approx(current, value, t)) { out.a.push_back(base + o); out.v.push_back(current); }
        }
        return;
    }

    if (cpu_has_avx2() && t == ScanType::F32 && len >= 32) {
        // approx() accepts a relative band around `value`; widen it a touch so
        // float rounding can never exclude something the scalar path accepts.
        const double number = std::get<double>(value);
        const double tol = 0.01 * (std::fabs(number) > 1.0 ? std::fabs(number) : 1.0);
        const auto float_bound = [](double bound) {
            const double maximum = std::numeric_limits<float>::max();
            if (bound > maximum) return std::numeric_limits<float>::infinity();
            if (bound < -maximum) return -std::numeric_limits<float>::infinity();
            return static_cast<float>(bound);
        };
        const float lo = float_bound(number - tol * 1.001 - 1e-6);
        const float hi = float_bound(number + tol * 1.001 + 1e-6);
        const __m256 vlo = _mm256_set1_ps(lo), vhi = _mm256_set1_ps(hi);
        size_t o = 0;
        for (; o + 32 <= len; o += 32) {
            __m256 v = _mm256_loadu_ps((const float*)(buf + o));
            unsigned m = (unsigned)_mm256_movemask_ps(
                _mm256_and_ps(_mm256_cmp_ps(v, vlo, _CMP_GE_OQ),
                              _mm256_cmp_ps(v, vhi, _CMP_LE_OQ)));
            while (m) {
                unsigned long i = 0;
                _BitScanForward(&i, m);
                m &= m - 1;
                size_t off = o + (size_t)i * 4;
                ScanValue current = read_scan_value(buf + off, t);
                if (approx(current, value, t)) { out.a.push_back(base + off); out.v.push_back(current); }
            }
        }
        for (; o + ts <= len; o += ts) {
            ScanValue current = read_scan_value(buf + o, t);
            if (approx(current, value, t)) { out.a.push_back(base + o); out.v.push_back(current); }
        }
        return;
    }

    scan_chunk_scalar(buf, len, base, t, value, out);
}

// Differential self-test: run both paths over the same synthetic memory and
// require byte-identical results. This is what makes shipping a hand-written
// SIMD fast path safe - a divergence fails the build's self-test instead of
// silently losing scan hits.
bool scan_paths_agree(std::string& detail) {
    detail.clear();
    std::vector<uint8_t> buf(64 * 1024);
    uint32_t s = 12345;
    auto rnd = [&]() { s = s * 1664525u + 1013904223u; return s; };
    for (size_t i = 0; i < buf.size(); ++i) buf[i] = (uint8_t)(rnd() >> 16);

    // plant exact hits (aligned and deliberately misaligned-by-stride)
    for (int k = 0; k < 64; ++k) {
        size_t off = (size_t)(rnd() % (unsigned)(buf.size() - 8)) & ~(size_t)3;
        int32_t iv = 999;
        memcpy(buf.data() + off, &iv, 4);
    }
    for (int k = 0; k < 64; ++k) {
        size_t off = (size_t)(rnd() % (unsigned)(buf.size() - 8)) & ~(size_t)3;
        float fv = 100.0f;
        memcpy(buf.data() + off, &fv, 4);
    }
    for (int k = 0; k < 16; ++k) {
        size_t off = (size_t)(rnd() % (unsigned)(buf.size() - 8)) & ~(size_t)3;
        float fv = 100.4f;                 // inside the 1% band of 100
        memcpy(buf.data() + off, &fv, 4);
    }

    const int64_t exactIntegers[] = {INT64_MIN, INT64_MIN + 1, INT64_MAX - 1, INT64_MAX,
                                    9007199254740992LL, 9007199254740993LL,
                                    -9007199254740992LL, -9007199254740993LL};
    memcpy(buf.data() + 0x100, exactIntegers, sizeof(exactIntegers));
    const float boundaryFloats[] = {99.0f, std::nextafter(99.0f, 0.0f), std::nextafter(99.0f, 100.0f),
                                   101.0f, std::nextafter(101.0f, 100.0f), std::nextafter(101.0f, 102.0f),
                                   0.0f, 0.01f, -0.01f, INFINITY, -INFINITY, NAN,
                                   std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(),
                                   std::numeric_limits<float>::denorm_min()};
    memcpy(buf.data() + 0x200, boundaryFloats, sizeof(boundaryFloats));

    struct Case { ScanType t; ScanValue v; };
    static const Case cases[] = {
        { ScanType::I32, 0.0 }, { ScanType::I32, 1.0 }, { ScanType::I32, -1.0 },
        { ScanType::I32, 999.0 }, { ScanType::I32, 999.5 }, { ScanType::I32, 4e9 },
        { ScanType::I32, int64_t{INT32_MIN} }, { ScanType::I32, int64_t{INT32_MAX} },
        { ScanType::F32, 0.0 }, { ScanType::F32, 1.0 }, { ScanType::F32, 100.0 },
        { ScanType::F32, -2.5 }, { ScanType::F32, 1e10 },
        { ScanType::F32, static_cast<double>(std::numeric_limits<float>::max()) },
        { ScanType::F32, -static_cast<double>(std::numeric_limits<float>::max()) },
        { ScanType::F32, static_cast<double>(std::numeric_limits<float>::denorm_min()) },
        { ScanType::F32, 1e100 },
        { ScanType::I8, 7.0 }, { ScanType::I16, 1234.0 },
        { ScanType::I8, int64_t{INT8_MIN} }, { ScanType::I8, int64_t{INT8_MAX} },
        { ScanType::I16, int64_t{INT16_MIN} }, { ScanType::I16, int64_t{INT16_MAX} },
        { ScanType::I64, 999.0 }, { ScanType::F64, 100.0 },
        { ScanType::I64, int64_t{INT64_MIN} }, { ScanType::I64, int64_t{INT64_MIN + 1} },
        { ScanType::I64, int64_t{INT64_MAX - 1} }, { ScanType::I64, int64_t{INT64_MAX} },
        { ScanType::I64, int64_t{9007199254740992LL} }, { ScanType::I64, int64_t{9007199254740993LL} },
        { ScanType::I64, int64_t{-9007199254740992LL} }, { ScanType::I64, int64_t{-9007199254740993LL} },
    };

    size_t totalHits = 0;
    for (const auto& c : cases) {
        // vary the length so the SIMD tail path is exercised too
        for (size_t len : { buf.size(), buf.size() - 1, buf.size() - 13, (size_t)31 }) {
            LocalOut fast, ref;
            scan_chunk_exact(buf.data(), len, 0x10000, c.t, c.v, fast);
            scan_chunk_scalar(buf.data(), len, 0x10000, c.t, c.v, ref);
            if (fast.a != ref.a || fast.v != ref.v) {
                char value[64];
                if (const auto* integer = std::get_if<int64_t>(&c.v))
                    snprintf(value, sizeof(value), "%lld", (long long)*integer);
                else snprintf(value, sizeof(value), "%.17g", std::get<double>(c.v));
                char m[220];
                snprintf(m, sizeof(m),
                         "mismatch: type=%d value=%s len=%zu -> fast %zu hits, scalar %zu hits",
                         (int)c.t, value, len, fast.a.size(), ref.a.size());
                detail = m;
                return false;
            }
            totalHits += ref.a.size();
        }
    }
    char m[160];
    snprintf(m, sizeof(m), "avx2=%s, %zu cases x 4 lengths identical (%zu hits compared)",
             cpu_has_avx2() ? "yes" : "no", sizeof(cases) / sizeof(cases[0]), totalHits);
    detail = m;
    return true;
}

size_t Target::first_scan(ScanType t, double value, bool writable_only,
                          std::atomic<bool>* cancel, std::atomic<float>* progress) {
    return first_scan(t, ScanValue{value}, writable_only, cancel, progress);
}

size_t Target::first_scan(ScanType t, ScanValue value, bool writable_only,
                          std::atomic<bool>* cancel, std::atomic<float>* progress) {
    if (!prepare_scan_value(t, value)) return 0;
    auto s = session_lease();
    uint64_t generation;
    {
        std::shared_lock<std::shared_mutex> session(session_mtx_);
        std::lock_guard<std::mutex> lk(mtx_);
        if (state_ != s) return 0;
        generation = ++scan_generation_;
        results_.clear();
        last_.clear();
        stype_ = t;
    }
    if (!s) return 0;
    auto regs = regions_unlocked(*s);
    std::vector<uintptr_t> rr;
    std::vector<ScanValue> ll;
    bool truncated = run_parallel(*s, regs, writable_only, 0, kScanCap, cancel, progress,
        [t, value](const uint8_t* buf, size_t len, uintptr_t base, LocalOut& out) {
            scan_chunk_exact(buf, len, base, t, value, out);
        }, rr, ll);
    std::shared_lock<std::shared_mutex> session(session_mtx_);
    std::lock_guard<std::mutex> lk(mtx_);
    if (state_ != s || scan_generation_ != generation) return 0;
    scanTruncated_.store(truncated);
    results_.swap(rr);
    last_.swap(ll);
    return results_.size();
}

size_t Target::first_scan_unknown(ScanType t, bool writable_only,
                                  std::atomic<bool>* cancel, std::atomic<float>* progress,
                                  size_t capOverride, uintptr_t rangeLo, uintptr_t rangeHi) {
    if (t < ScanType::I8 || t > ScanType::F64) return 0;
    auto s = session_lease();
    uint64_t generation;
    {
        std::shared_lock<std::shared_mutex> session(session_mtx_);
        std::lock_guard<std::mutex> lk(mtx_);
        if (state_ != s) return 0;
        generation = ++scan_generation_;
        results_.clear();
        last_.clear();
        stype_ = t;
    }
    if (!s) return 0;
    size_t ts = type_size(t);
    auto regs = regions_unlocked(*s);
    if (rangeHi > rangeLo) {
        // Keep only regions overlapping the requested range. A caller scoping to
        // the main module gets a COMPLETE scan of a small area instead of an
        // incomplete scan of the whole process.
        std::vector<RegionEntry> filtered;
        filtered.reserve(regs.size());
        for (const auto& r : regs) {
            if (r.base >= rangeHi) continue;
            if (r.size && rangeLo >= r.base + r.size) continue;
            filtered.push_back(r);
        }
        regs.swap(filtered);
    }
    std::vector<uintptr_t> rr;
    std::vector<ScanValue> ll;
    // An unknown scan matches every slot, so the cap is a memory budget, not a
    // result limit. Size it to the machine: ~16 bytes per candidate, use at most
    // a quarter of free physical memory, clamped to a sane range. A fixed 4M cap
    // silently dropped most of a modern game's heap, which is where the value the
    // user is tracking actually lives.
    size_t cap = capOverride;
    if (!cap) {
        MEMORYSTATUSEX mem{};
        mem.dwLength = sizeof(mem);
        size_t budget = 0;
        if (GlobalMemoryStatusEx(&mem)) budget = (size_t)(mem.ullAvailPhys / 4);
        if (budget < (size_t)128 << 20) budget = (size_t)128 << 20;
        if (budget > (size_t)1536 << 20) budget = (size_t)1536 << 20;
        cap = budget / 16;
        if (cap < 4'000'000u) cap = 4'000'000u;
        if (cap > 96'000'000u) cap = 96'000'000u;
    }
    if (rangeHi <= rangeLo) {
        // Whole-process unknown scans: look at private (heap/stack) memory first,
        // then writable image data, then mapped files. Values live in private
        // memory, so if the cap is hit the dropped tail is the least likely to
        // hold the target and the user still sees a useful candidate set.
        auto priority = [](const RegionEntry& r) {
            if (r.type == MEM_PRIVATE) return 0;
            if (r.type == MEM_IMAGE) return 1;
            if (r.type == MEM_MAPPED) return 2;
            return 3;
        };
        std::stable_sort(regs.begin(), regs.end(), [&](const RegionEntry& a, const RegionEntry& b) {
            const int pa = priority(a), pb = priority(b);
            if (pa != pb) return pa < pb;
            return a.base < b.base;
        });
    }
    bool truncated = run_parallel(*s, regs, writable_only, 0, cap, cancel, progress,
        [ts, t](const uint8_t* buf, size_t len, uintptr_t base, LocalOut& out) {
            // Stop at this worker's share. An unknown scan matches EVERY slot, so
            // without this check it allocates the whole address space and dies.
            for (size_t o = 0; o + ts <= len; o += ts) {
                if (out.full()) return;
                out.a.push_back(base + o);
                out.v.push_back(read_scan_value(buf + o, t));
            }
        }, rr, ll);
    std::shared_lock<std::shared_mutex> session(session_mtx_);
    std::lock_guard<std::mutex> lk(mtx_);
    if (state_ != s || scan_generation_ != generation) return 0;
    scanTruncated_.store(truncated);
    results_.swap(rr);
    last_.swap(ll);
    return results_.size();
}

size_t Target::next_scan(ScanCompare c, double value,
                         std::atomic<bool>* cancel, std::atomic<float>* progress) {
    return next_scan(c, ScanValue{value}, cancel, progress);
}

size_t Target::next_scan(ScanCompare c, ScanValue value,
                         std::atomic<bool>* cancel, std::atomic<float>* progress) {
    if (c < ScanCompare::Exact || c > ScanCompare::Decreased) return 0;
    auto s = session_lease();
    if (!s) return 0;

    // Snapshot the current set under lock, then work on the copy with no lock
    // held (the long memory-read loop must not block the UI's snapshot reads).
    std::vector<uintptr_t> rr;
    std::vector<ScanValue> ll;
    ScanType type;
    uint64_t generation;
    {
        std::shared_lock<std::shared_mutex> session(session_mtx_);
        std::lock_guard<std::mutex> lk(mtx_);
        if (state_ != s) return 0;
        type = stype_;
        if (c == ScanCompare::Exact && !prepare_scan_value(type, value)) return 0;
        rr = results_;
        ll = last_;
        generation = ++scan_generation_;
    }

    size_t ts = type_size(type);
    std::vector<uintptr_t> keep;
    std::vector<ScanValue> keepLast;
    keep.reserve(rr.size());
    keepLast.reserve(rr.size());

    // A next scan touches candidate addresses one at a time. Reading each with
    // its own ReadProcessMemory makes the pass syscall-bound: measured 2.96 s for
    // 5.6M candidates, almost independent of optimisation (see appendix C.29).
    // Cache recently read pages instead, so a run of candidates inside one page
    // costs one system call. Direct-mapped, fixed size, and it degrades to the
    // original per-candidate read on a miss, so it cannot change a result.
    SYSTEM_INFO si{};
    s->ops->system_info(s->ops->context.get(), &si);
    size_t pageSize = si.dwPageSize ? si.dwPageSize : 4096;
    constexpr size_t kPageSlots = 16;
    struct PageCache {
        uintptr_t base = 0;
        SIZE_T got = 0;
        bool valid = false;
        std::vector<uint8_t> bytes;
    };
    std::array<PageCache, kPageSlots> pages;
    for (auto& p : pages) p.bytes.resize(pageSize);

    auto value_at = [&](uintptr_t address, ScanValue& out) -> bool {
        const uintptr_t base = address & ~(static_cast<uintptr_t>(pageSize) - 1);
        const size_t slot = (base / pageSize) % kPageSlots;
        PageCache& page = pages[slot];
        const size_t offset = static_cast<size_t>(address - base);
        if (!page.valid || page.base != base) {
            page.got = 0;
            page.valid = true;
            page.base = base;
            if (!partial_read(*s, base, page.bytes.data(), pageSize, page.got)) page.got = 0;
        }
        if (offset + ts <= page.got) {
            out = read_scan_value(page.bytes.data() + offset, type);
            return true;
        }
        uint8_t tmp[8];
        SIZE_T got = 0;
        if (!partial_read(*s, address, tmp, ts, got) || got != ts) return false;
        out = read_scan_value(tmp, type);
        return true;
    };

    size_t n = (std::min)(rr.size(), ll.size());
    for (size_t i = 0; i < n; ++i) {
        if (cancel && (i & 0xFFFF) == 0 && cancel->load()) break;
        if (progress && (i & 0xFFFF) == 0 && n) progress->store((float)((double)i / (double)n));
        ScanValue cur;
        if (!value_at(rr[i], cur)) continue;
        const ScanValue& prev = ll[i];
        bool ok = false;
        switch (c) {
            case ScanCompare::Exact: ok = approx(cur, value, type); break;
            case ScanCompare::Changed: ok = !approx(cur, prev, type); break;
            case ScanCompare::Unchanged: ok = approx(cur, prev, type); break;
            case ScanCompare::Increased:
                ok = type == ScanType::F32 || type == ScanType::F64
                    ? std::get<double>(cur) > std::get<double>(prev)
                    : std::get<int64_t>(cur) > std::get<int64_t>(prev);
                break;
            case ScanCompare::Decreased:
                ok = type == ScanType::F32 || type == ScanType::F64
                    ? std::get<double>(cur) < std::get<double>(prev)
                    : std::get<int64_t>(cur) < std::get<int64_t>(prev);
                break;
        }
        if (ok) {
            keep.push_back(rr[i]);
            keepLast.push_back(cur);
        }
    }
    if (progress) progress->store(1.0f);
    std::shared_lock<std::shared_mutex> session(session_mtx_);
    std::lock_guard<std::mutex> lk(mtx_);
    if (state_ != s || scan_generation_ != generation) {
        // Another scan superseded this one. Do NOT report 0: that made a race
        // look like "the value vanished" and dropped the Auto-Track count to
        // zero while the real set was intact. Report the set that is actually
        // published; the caller's next scan still starts from it.
        return results_.size();
    }
    scanTruncated_.store(false);   // a next scan can only shrink the set
    results_.swap(keep);
    last_.swap(keepLast);
    return results_.size();
}

bool parse_aob(const std::string& text, std::vector<uint8_t>& pattern, std::vector<bool>& mask) {
    pattern.clear();
    mask.clear();
    size_t i = 0;
    auto hexval = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    while (i < text.size()) {
        while (i < text.size() && (text[i] == ' ' || text[i] == '\t')) ++i;
        if (i >= text.size()) break;
        if (text[i] == '?') {
            pattern.push_back(0);
            mask.push_back(false);
            ++i;
            if (i < text.size() && text[i] == '?') ++i;   // allow "??"
        } else {
            int hi = hexval(text[i]);
            if (hi < 0) return false;
            int lo = (i + 1 < text.size()) ? hexval(text[i + 1]) : -1;
            if (lo < 0) { pattern.push_back((uint8_t)hi); i += 1; }
            else { pattern.push_back((uint8_t)(hi * 16 + lo)); i += 2; }
            mask.push_back(true);
        }
    }
    return !pattern.empty();
}

size_t Target::aob_scan(const std::vector<uint8_t>& pattern, const std::vector<bool>& mask,
                        bool writable_only, std::atomic<bool>* cancel, std::atomic<float>* progress) {
    auto s = session_lease();
    uint64_t generation;
    ScanValue zero;
    {
        std::shared_lock<std::shared_mutex> session(session_mtx_);
        std::lock_guard<std::mutex> lk(mtx_);
        if (state_ != s) return 0;
        generation = ++scan_generation_;
        results_.clear();
        last_.clear();
        zero = stype_ == ScanType::F32 || stype_ == ScanType::F64
            ? ScanValue{0.0} : ScanValue{int64_t{0}};
    }
    if (!s || pattern.empty() || mask.size() != pattern.size()) return 0;
    size_t plen = pattern.size();

    // Index of the first non-wildcard byte: we memchr for it to skip the vast
    // majority of positions instead of comparing the full pattern everywhere.
    int firstFixed = -1;
    for (size_t k = 0; k < plen; ++k)
        if (mask[k]) { firstFixed = (int)k; break; }

    auto regs = regions_unlocked(*s);
    std::vector<uintptr_t> rr;
    std::vector<ScanValue> ll;
    bool truncated = run_parallel(*s, regs, writable_only, plen - 1, kScanCap, cancel, progress,
        [&pattern, &mask, plen, firstFixed, zero](const uint8_t* buf, size_t len, uintptr_t base, LocalOut& out) {
            if (len < plen) return;
            size_t limit = len - plen;   // last valid start offset
            auto full_match = [&](size_t s) {
                for (size_t k = 0; k < plen; ++k)
                    if (mask[k] && buf[s + k] != pattern[k]) return false;
                return true;
            };
            if (firstFixed < 0) {   // all wildcards: every position matches
                for (size_t s = 0; s <= limit; ++s) {
                    if (out.full()) return;
                    out.a.push_back(base + s); out.v.push_back(zero);
                }
                return;
            }
            uint8_t fb = pattern[firstFixed];
            size_t searchFrom = (size_t)firstFixed;
            while (searchFrom < len) {
                if (out.full()) return;
                const uint8_t* found = (const uint8_t*)memchr(buf + searchFrom, fb, len - searchFrom);
                if (!found) break;
                size_t j = (size_t)(found - buf);
                size_t start = j - (size_t)firstFixed;
                if (j >= (size_t)firstFixed && start <= limit && full_match(start)) {
                    out.a.push_back(base + start);
                    out.v.push_back(zero);
                }
                searchFrom = j + 1;
            }
        }, rr, ll);

    // Chunks overlap by plen-1, so a match on a boundary can be reported twice;
    // de-duplicate.
    std::sort(rr.begin(), rr.end());
    rr.erase(std::unique(rr.begin(), rr.end()), rr.end());
    ll.assign(rr.size(), zero);

    std::shared_lock<std::shared_mutex> session(session_mtx_);
    std::lock_guard<std::mutex> lk(mtx_);
    if (state_ != s || scan_generation_ != generation) return 0;
    scanTruncated_.store(truncated);
    results_.swap(rr);
    last_.swap(ll);
    return results_.size();
}

size_t Target::string_scan(const std::string& needle, bool utf16, bool writable_only,
                           std::atomic<bool>* cancel, std::atomic<float>* progress) {
    std::vector<uint8_t> pat;
    std::vector<bool> mask;
    if (utf16) {
        for (char c : needle) { pat.push_back((uint8_t)c); mask.push_back(true);
                                pat.push_back(0); mask.push_back(true); }
    } else {
        for (char c : needle) { pat.push_back((uint8_t)c); mask.push_back(true); }
    }
    return aob_scan(pat, mask, writable_only, cancel, progress);
}

size_t Target::pattern_match_count(const std::vector<uint8_t>& pattern,
                                   const std::vector<bool>& mask,
                                   size_t cap, bool executable_only,
                                   std::atomic<bool>* cancel) const {
    auto s = session_lease();
    if (!s || pattern.empty() || pattern.size() != mask.size() || cap == 0) return 0;

    // Count-only: never touches results_, last_ or scan_generation_, so a
    // uniqueness check cannot disturb an in-progress scan the user is watching.
    auto all = regions_unlocked(*s);
    std::vector<RegionEntry> regs;
    regs.reserve(all.size());
    for (const auto& r : all) {
        if (!is_readable(r.protect)) continue;
        if (executable_only && !is_executable(r.protect)) continue;
        regs.push_back(r);
    }
    if (regs.empty()) return 0;

    std::vector<uintptr_t> hits;
    std::vector<ScanValue> dummy;
    const size_t plen = pattern.size();
    std::atomic<size_t> total{0};

    (void)run_parallel(*s, regs, /*writable_only=*/false, plen - 1, cap, cancel, nullptr,
        [&pattern, &mask, plen, cap, &total](const uint8_t* buf, size_t len, uintptr_t base, LocalOut& out) {
            if (len < plen) return;
            size_t firstFixed = plen;
            for (size_t k = 0; k < plen; ++k) if (mask[k]) { firstFixed = k; break; }
            auto at = [&](size_t s0) {
                for (size_t k = 0; k < plen; ++k)
                    if (mask[k] && buf[s0 + k] != pattern[k]) return false;
                return true;
            };
            if (firstFixed == plen) {
                // All wildcards: every position matches. Count up to the cap
                // without materialising addresses (a caller only wants a count).
                const size_t cur = total.load();
                if (cur >= cap) return;
                const size_t positions = len - plen + 1;
                const size_t add = positions < (cap - cur) ? positions : (cap - cur);
                total.fetch_add(add);
                return;
            }
            const uint8_t needle = pattern[firstFixed];
            size_t from = firstFixed;
            while (from < len && total.load() < cap) {
                const uint8_t* f = (const uint8_t*)std::memchr(buf + from, needle, len - from);
                if (!f) break;
                size_t j = (size_t)(f - buf);
                size_t start = j - firstFixed;
                if (j >= firstFixed && start + plen <= len && at(start)) {
                    out.a.push_back(base + start);
                    out.v.push_back(ScanValue{});   // keep a/v parallel
                    total.fetch_add(1);
                }
                from = j + 1;
            }
        }, hits, dummy);

    // Report the capped count. `hits` is only an address side-channel; the
    // all-wildcard path intentionally does not fill it, so it must not be used
    // to decide the result.
    const size_t found = total.load();
    return found < cap ? found : cap;
}

uintptr_t Target::pattern_find(const std::vector<uint8_t>& pattern,
                               const std::vector<bool>& mask,
                               uintptr_t lo, uintptr_t hi,
                               size_t cap, bool executable_only,
                               size_t* countOut, std::atomic<bool>* cancel) const {
    if (countOut) *countOut = 0;
    auto s = session_lease();
    if (!s || pattern.empty() || pattern.size() != mask.size() || cap == 0) return 0;

    auto all = regions_unlocked(*s);
    std::vector<RegionEntry> regs;
    regs.reserve(all.size());
    for (const auto& r : all) {
        if (!is_readable(r.protect)) continue;
        if (executable_only && !is_executable(r.protect)) continue;
        if (hi > lo && (r.base >= hi || (r.size && lo >= r.base + r.size))) continue;
        regs.push_back(r);
    }
    if (regs.empty()) return 0;

    std::vector<uintptr_t> hits;
    std::vector<ScanValue> dummy;
    const size_t plen = pattern.size();
    std::atomic<size_t> total{0};
    (void)run_parallel(*s, regs, /*writable_only=*/false, plen - 1, cap, cancel, nullptr,
        [&pattern, &mask, plen, cap, &total](const uint8_t* buf, size_t len, uintptr_t base, LocalOut& out) {
            if (len < plen) return;
            size_t firstFixed = plen;
            for (size_t k = 0; k < plen; ++k) if (mask[k]) { firstFixed = k; break; }
            auto at = [&](size_t s0) {
                for (size_t k = 0; k < plen; ++k)
                    if (mask[k] && buf[s0 + k] != pattern[k]) return false;
                return true;
            };
            if (firstFixed == plen) return;   // all-wildcard cannot identify an address
            const uint8_t needle = pattern[firstFixed];
            size_t from = firstFixed;
            while (from < len && total.load() < cap) {
                const uint8_t* f = (const uint8_t*)std::memchr(buf + from, needle, len - from);
                if (!f) break;
                size_t j = (size_t)(f - buf);
                size_t start = j - firstFixed;
                if (j >= firstFixed && start + plen <= len && at(start)) {
                    out.a.push_back(base + start);
                    out.v.push_back(ScanValue{});
                    total.fetch_add(1);
                }
                from = j + 1;
            }
        }, hits, dummy);

    if (countOut) *countOut = total.load();
    return hits.empty() ? 0 : hits.front();
}

std::vector<Target::ExportEntry> Target::module_exports(uintptr_t base) const {
    auto s = session_lease();
    std::vector<ExportEntry> out;
    if (!s || !base) return out;
    size_t imageSize = 0;
    for (const auto& module : modules_unlocked(*s))
        if (module.base == base) { imageSize = module.size; break; }
    if (!imageSize || imageSize > UINTPTR_MAX - base) return out;
    auto read_rva = [&](uint32_t rva, void* bytes, size_t size) {
        return rva <= imageSize && size <= imageSize - rva && read_unlocked(*s, base + rva, bytes, size);
    };
    IMAGE_DOS_HEADER dos{};
    if (!read_rva(0, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew < static_cast<LONG>(sizeof(dos)) || dos.e_lfanew > (1 << 20)) return out;
    IMAGE_NT_HEADERS64 nt{};
    if (!read_rva(static_cast<uint32_t>(dos.e_lfanew), &nt, sizeof(nt)) ||
        nt.Signature != IMAGE_NT_SIGNATURE || nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt.FileHeader.SizeOfOptionalHeader < sizeof(IMAGE_OPTIONAL_HEADER64) ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        nt.OptionalHeader.SizeOfImage != imageSize ||
        nt.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXPORT) return out;
    IMAGE_DATA_DIRECTORY dir = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!dir.VirtualAddress || dir.Size < sizeof(IMAGE_EXPORT_DIRECTORY) ||
        dir.VirtualAddress > imageSize || dir.Size > imageSize - dir.VirtualAddress) return out;
    IMAGE_EXPORT_DIRECTORY exp{};
    if (!read_rva(dir.VirtualAddress, &exp, sizeof(exp))) return out;

    uint32_t nNames = exp.NumberOfNames;
    uint32_t nFuncs = exp.NumberOfFunctions;
    if (nNames > 65535 || nFuncs > 65535) return out;
    std::vector<uint32_t> nameRvas(nNames), funcRvas(nFuncs);
    std::vector<uint16_t> ords(nNames);
    if (nNames && (!exp.AddressOfNames || !exp.AddressOfNameOrdinals ||
        !read_rva(exp.AddressOfNames, nameRvas.data(), nNames * sizeof(uint32_t)) ||
        !read_rva(exp.AddressOfNameOrdinals, ords.data(), nNames * sizeof(uint16_t)))) return out;
    if (nFuncs && (!exp.AddressOfFunctions ||
        !read_rva(exp.AddressOfFunctions, funcRvas.data(), nFuncs * sizeof(uint32_t)))) return out;

    auto read_name = [&](uint32_t rva, std::string& name) {
        if (!rva || rva >= imageSize) return false;
        name.clear();
        while (name.size() < 1024 && rva < imageSize) {
            char bytes[64];
            size_t count = (std::min)({sizeof(bytes), imageSize - rva, size_t(1024) - name.size()});
            if (!read_rva(rva, bytes, count)) return false;
            const char* end = static_cast<const char*>(memchr(bytes, 0, count));
            name.append(bytes, end ? static_cast<size_t>(end - bytes) : count);
            if (end) return !name.empty();
            rva += static_cast<uint32_t>(count);
        }
        return false;
    };
    out.reserve(nNames);
    for (uint32_t i = 0; i < nNames; ++i) {
        uint16_t ord = ords[i];
        if (ord >= funcRvas.size()) return {};
        uint32_t frva = funcRvas[ord];
        if (!frva || frva >= imageSize) return {};
        ExportEntry entry;
        entry.rva = frva;
        if (!read_name(nameRvas[i], entry.name)) return {};
        if (frva >= dir.VirtualAddress && frva - dir.VirtualAddress < dir.Size) {
            if (!read_name(frva, entry.forwarder)) return {};
        } else entry.addr = base + frva;
        out.push_back(std::move(entry));
    }
    if (state_liveness(*s) != TargetLife::Running) return {};
    return out;
}

uintptr_t Target::aob_find_first(const std::vector<uint8_t>& pattern, const std::vector<bool>& mask,
                                 bool writable_only) const {
    auto s = session_lease();
    if (!s || pattern.empty() || mask.size() != pattern.size()) return 0;
    size_t plen = pattern.size();
    int firstFixed = -1;
    for (size_t k = 0; k < plen; ++k)
        if (mask[k]) { firstFixed = (int)k; break; }
    std::vector<uint8_t> buf;
    const size_t CHUNK = 4u << 20;
    for (const auto& r : regions_unlocked(*s)) {
        bool usable = writable_only ? is_writable(r.protect) : is_readable(r.protect);
        if (!usable) continue;
        size_t step = (plen - 1 < CHUNK) ? (CHUNK - (plen - 1)) : CHUNK;
        for (size_t off = 0; off < r.size; off += step) {
            size_t len = r.size - off;
            if (len > CHUNK) len = CHUNK;
            if (len < plen) break;
            buf.resize(len);
            SIZE_T got = 0;
            if (partial_read(*s, r.base + off, buf.data(), len, got) && got >= plen) {
                size_t n = (size_t)got, limit = n - plen;
                auto full = [&](size_t s) {
                    for (size_t k = 0; k < plen; ++k)
                        if (mask[k] && buf[s + k] != pattern[k]) return false;
                    return true;
                };
                if (firstFixed < 0) return r.base + off;   // all wildcards
                uint8_t fb = pattern[firstFixed];
                size_t from = (size_t)firstFixed;
                while (from < n) {
                    const uint8_t* f = (const uint8_t*)memchr(buf.data() + from, fb, n - from);
                    if (!f) break;
                    size_t j = (size_t)(f - buf.data());
                    size_t start = j - (size_t)firstFixed;
                    if (j >= (size_t)firstFixed && start <= limit && full(start))
                        return r.base + off + start;
                    from = j + 1;
                }
            }
            if (len < CHUNK) break;
        }
    }
    return 0;
}

// Locate a unique code-patch site in executable memory. A code patch must be
// unambiguous: if a signature matches twice (or matches only in data), patching
// the "first hit" would corrupt something unrelated, so this refuses instead.
uintptr_t Target::aob_find_code_site(const std::vector<uint8_t>& pattern,
                                     const std::vector<bool>& mask, std::string& err) const {
    err.clear();
    auto s = session_lease();
    if (!s || pattern.empty() || mask.size() != pattern.size()) { err = "no valid pattern"; return 0; }

    size_t fixed = 0;
    for (size_t i = 0; i < mask.size(); ++i) if (mask[i]) ++fixed;
    if (fixed < 4) {
        err = "signature has only " + std::to_string(fixed) +
              " fixed byte(s) - too generic for a code patch (use at least 4)";
        return 0;
    }

    size_t plen = pattern.size();
    int firstFixed = -1;
    for (size_t k = 0; k < plen; ++k) if (mask[k]) { firstFixed = (int)k; break; }

    uintptr_t hit = 0;
    size_t hits = 0;
    std::vector<uint8_t> buf;
    const size_t CHUNK = 4u << 20;
    for (const auto& r : regions_unlocked(*s)) {
        // executable pages only: that is where code patches belong
        uint32_t b = r.protect & 0xFF;
        bool exec = !(r.protect & PAGE_GUARD) &&
                    (b == PAGE_EXECUTE || b == PAGE_EXECUTE_READ ||
                     b == PAGE_EXECUTE_READWRITE || b == PAGE_EXECUTE_WRITECOPY);
        if (!exec) continue;
        size_t step = (plen - 1 < CHUNK) ? (CHUNK - (plen - 1)) : CHUNK;
        for (size_t off = 0; off < r.size; off += step) {
            size_t len = r.size - off;
            if (len > CHUNK) len = CHUNK;
            if (len < plen) break;
            buf.resize(len);
            SIZE_T got = 0;
            if (partial_read(*s, r.base + off, buf.data(), len, got) && got >= plen) {
                size_t n = (size_t)got, limit = n - plen;
                auto full = [&](size_t s) {
                    for (size_t k = 0; k < plen; ++k)
                        if (mask[k] && buf[s + k] != pattern[k]) return false;
                    return true;
                };
                uint8_t fb = pattern[firstFixed];
                size_t from = (size_t)firstFixed;
                while (from < n) {
                    const uint8_t* f = (const uint8_t*)memchr(buf.data() + from, fb, n - from);
                    if (!f) break;
                    size_t j = (size_t)(f - buf.data());
                    size_t start = j - (size_t)firstFixed;
                    if (j >= (size_t)firstFixed && start <= limit && full(start)) {
                        if (!hits) hit = r.base + off + start;
                        if (++hits > 1) {
                            err = "signature is ambiguous - it matches more than one place in "
                                  "executable memory; add more bytes to make it unique";
                            return 0;
                        }
                    }
                    from = j + 1;
                }
            }
            if (len < CHUNK) break;
        }
    }
    if (!hits) {
        err = "signature not found in executable memory (if you pasted an address, "
              "this field wants a byte pattern from Find Writes -> Make AOB)";
        return 0;
    }
    return hit;
}

std::vector<PtrChain> Target::pointer_scan(uintptr_t target, int max_level,
                                           int64_t max_offset, int max_results,
                                           std::atomic<bool>* cancel,
                                           std::atomic<float>* progress) {
    std::vector<PtrChain> chains;
    auto s = session_lease();
    if (!s) return chains;
    if (max_level < 1) max_level = 1;
    if (max_level > 6) max_level = 6;
    auto cancelled = [&] { return cancel && cancel->load(); };
    auto report = [&](float f) { if (progress) progress->store(f); };

    // 1. Build an index of real pointer slots: (value -> slot addr). We only
    //    keep values that actually point into a committed region, so the index
    //    stays small enough to cover module space (the old "any 48-bit value"
    //    rule exhausted a 4M cap in the first heaps and returned 0 chains on
    //    64-bit games).
    const uintptr_t kLo = 0x10000, kHi = 0x00007FFFFFFFFFFFULL;
    auto regs_all = regions_unlocked(*s);

    std::vector<std::pair<uintptr_t, uintptr_t>> ranges;   // (base, end), sorted by base
    ranges.reserve(regs_all.size());
    for (const auto& r : regs_all) ranges.push_back({r.base, r.base + r.size});
    std::sort(ranges.begin(), ranges.end());
    auto in_committed = [&](uintptr_t v) -> bool {
        size_t lo = 0, hi = ranges.size();
        while (lo < hi) { size_t mid = (lo + hi) / 2; if (ranges[mid].first <= v) lo = mid + 1; else hi = mid; }
        if (lo == 0) return false;
        return v >= ranges[lo - 1].first && v < ranges[lo - 1].second;
    };

    const size_t kIdxCap = 8u << 20;   // 8M real pointers (~128 MB)
    std::vector<std::pair<uintptr_t, uintptr_t>> idx;   // (value, slot)
    idx.reserve(1 << 20);

    std::vector<uint8_t> buf;
    // Building the pointer index is the long part of the scan: report 0..70%
    // across it so the UI can show real progress instead of freezing.
    size_t regTotal = 0, regDone = 0;
    for (const auto& r : regs_all) if (is_readable(r.protect)) regTotal += r.size;
    if (!regTotal) regTotal = 1;

    for (const auto& r : regs_all) {
        if (!is_readable(r.protect)) continue;
        if (cancelled()) return chains;
        const size_t CHUNK = 4u << 20;
        for (size_t off = 0; off < r.size; off += CHUNK) {
            if (cancelled()) return chains;
            size_t len = r.size - off;
            if (len > CHUNK) len = CHUNK;
            if (len < 8) break;
            buf.resize(len);
            SIZE_T got = 0;
            if (!partial_read(*s, r.base + off, buf.data(), len, got) || got < 8) {
                regDone += len;
                continue;
            }
            size_t n = (size_t)got;
            for (size_t o = 0; o + 8 <= n; o += 8) {
                uintptr_t v = *(uintptr_t*)(buf.data() + o);
                if (v >= kLo && v < kHi && in_committed(v))
                    idx.push_back({v, r.base + off + o});
                if (idx.size() >= kIdxCap) break;
            }
            regDone += len;
            report(0.70f * (float)((double)regDone / (double)regTotal));
            if (idx.size() >= kIdxCap) break;
        }
        if (idx.size() >= kIdxCap) break;
    }
    if (cancelled()) return chains;
    report(0.75f);
    std::sort(idx.begin(), idx.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    report(0.80f);

    auto modules_now = modules_unlocked(*s);
    auto in_module = [&](uintptr_t addr, std::wstring& name, size_t& moff) -> bool {
        for (const auto& m : modules_now) {
            if (addr >= m.base && addr < m.base + m.size) {
                name = m.name;
                moff = addr - m.base;
                return true;
            }
        }
        return false;
    };

    // 2. Reverse BFS: level 0 is the target; expand outward through pointer
    //    slots whose value is within `max_offset` below a known node.
    std::unordered_map<uintptr_t, std::pair<uintptr_t, int64_t>> parent;
    std::unordered_set<uintptr_t> visited;
    std::vector<uintptr_t> frontier{target};

    for (int depth = 1; depth <= max_level && chains.size() < (size_t)max_results; ++depth) {
        if (cancelled()) break;
        report(0.80f + 0.20f * ((float)depth / (float)max_level));
        std::vector<uintptr_t> next;
        for (uintptr_t node : frontier) {
            if (cancelled()) break;
            uintptr_t lo = (node > (uintptr_t)max_offset) ? node - (uintptr_t)max_offset : kLo;
            auto it = std::lower_bound(
                idx.begin(), idx.end(), std::make_pair((uintptr_t)lo, (uintptr_t)0),
                [](const auto& a, const auto& b) { return a.first < b.first; });
            for (; it != idx.end() && it->first <= node; ++it) {
                uintptr_t V = it->first;
                uintptr_t S = it->second;
                if (visited.count(S)) continue;
                visited.insert(S);
                parent[S] = {node, (int64_t)(node - V)};

                std::wstring mod;
                size_t moff = 0;
                if (in_module(S, mod, moff)) {
                    if (chains.size() < (size_t)max_results) {
                        PtrChain c;
                        c.module = mod;
                        c.module_offset = moff;
                        uintptr_t cur = S;
                        while (cur != target) {
                            auto pit = parent.find(cur);
                            if (pit == parent.end()) break;
                            c.offsets.push_back(pit->second.second);
                            cur = pit->second.first;
                            if (c.offsets.size() > 16) break;
                        }
                        if (cur == target && !c.offsets.empty())
                            chains.push_back(std::move(c));
                    }
                }
                next.push_back(S);
            }
        }
        frontier.swap(next);
        if (frontier.empty()) break;
    }
    report(1.0f);
    return chains;
}

namespace {
/* Single source of truth for the target's pointer width (0 = unknown/failure). */
size_t detect_pointer_width(const TargetState& s) {
    BOOL wow64 = FALSE;
    if (!s.ops->is_wow64 || !s.ops->is_wow64(s.ops->context.get(), s.handle, &wow64)) return 0;
    return wow64 ? 4 : 8;
}

/* Case-insensitive module lookup over an already-enumerated snapshot. */
const ModuleEntry* find_module_by_name(const std::vector<ModuleEntry>& modules,
                                       const std::wstring& name) {
    for (const auto& m : modules)
        if (_wcsicmp(m.name.c_str(), name.c_str()) == 0) return &m;
    return nullptr;
}
} // namespace

uintptr_t Target::resolve_chain(const PtrChain& c) const {
    auto s = session_lease();
    if (!s || c.module.empty() || c.offsets.empty() || c.offsets.size() > 16) return 0;
    const size_t width = detect_pointer_width(*s);
    if (!width) return 0;
    const std::vector<ModuleEntry> modules = modules_unlocked(*s);
    const ModuleEntry* module = find_module_by_name(modules, c.module);
    if (!module || module->size < width || c.module_offset > module->size - width) return 0;
    if (c.module_offset > UINTPTR_MAX - module->base) return 0;
    uintptr_t cursor = module->base + c.module_offset;
    for (int64_t off : c.offsets) {
        uint64_t p = 0;
        if (!read_unlocked(*s, cursor, &p, width) || !p) return 0;
        uintptr_t next = 0;
        if (!umf_ptr_add_signed((uintptr_t)p, off, &next) || !next) return 0;
        cursor = next;
    }
    uint8_t probe;
    return read_unlocked(*s, cursor, &probe, 1) ? cursor : 0;
}

const char* revalidate_reason_name(RevalidateReason reason) noexcept {
    switch (reason) {
        case RevalidateReason::Complete: return "complete";
        case RevalidateReason::Cancelled: return "cancelled";
        case RevalidateReason::Truncated: return "truncated";
        case RevalidateReason::Error: return "error";
    }
    return "error";
}

std::string RevalidateReport::status() const {
    std::string text = std::to_string(chains) + " chains, " + std::to_string(resolved) + " resolve";
    if (reason == RevalidateReason::Truncated)
        text += " (truncated after " + std::to_string(attempted) + ")";
    text += reason == RevalidateReason::Complete ? "" : std::string(" [") + revalidate_reason_name(reason) + "]";
    if (!error.empty()) text += ": " + error;
    return text;
}

RevalidateReport Target::revalidate_chains(const std::vector<PtrChain>& chains, std::vector<uintptr_t>& resolved,
                                           size_t max_resolve, std::atomic<bool>* cancel,
                                           std::atomic<float>* progress) const {
    RevalidateReport report;
    report.chains = chains.size();
    auto s = session_lease();
    if (!s) {
        report.reason = RevalidateReason::Error;
        report.error = "attach to a target before revalidating pointer chains";
        return report;
    }
    report.pid = s->pid;
    report.sessionID = s->recoveryID;

    const size_t width = detect_pointer_width(*s);
    if (!width) {
        report.reason = RevalidateReason::Error;
        report.error = "could not determine the target pointer width";
        return report;
    }

    // One module snapshot for the whole job: resolving each chain separately
    // would re-enumerate every module per chain.
    const std::vector<ModuleEntry> modules = modules_unlocked(*s);

    if (modules.empty()) {
        report.reason = RevalidateReason::Error;
        report.error = "could not enumerate the held session's modules";
        return report;
    }

    const size_t limit = (max_resolve == 0 || max_resolve > chains.size()) ? chains.size() : max_resolve;
    std::vector<uintptr_t> next(chains.size(), 0);
    for (size_t i = 0; i < limit; ++i) {
        if (cancel && cancel->load()) {
            report.reason = RevalidateReason::Cancelled;
            report.attempted = i;
            return report; // publish nothing: the caller keeps its prior results
        }
        if (progress && chains.size()) progress->store(static_cast<float>((double)i / (double)chains.size()));

        const PtrChain& c = chains[i];
        uintptr_t value = 0;
        if (!c.module.empty() && !c.offsets.empty() && c.offsets.size() <= 16) {
            uintptr_t base = 0;
            if (const ModuleEntry* module = find_module_by_name(modules, c.module))
                if (module->size >= width && c.module_offset <= module->size - width)
                    base = module->base;
            if (base && c.module_offset <= UINTPTR_MAX - base) {
                uintptr_t cursor = base + c.module_offset;
                bool ok = true;
                for (int64_t off : c.offsets) {
                    uint64_t pointer = 0;
                    if (!read_unlocked(*s, cursor, &pointer, width) || !pointer) { ok = false; break; }
                    uintptr_t next = 0;
                    if (!umf_ptr_add_signed((uintptr_t)pointer, off, &next) || !next) { ok = false; break; }
                    cursor = next;
                }
                if (ok) {
                    uint8_t probe = 0;
                    if (read_unlocked(*s, cursor, &probe, 1)) value = cursor;
                }
            }
        }
        next[i] = value;
        if (value) ++report.resolved;
    }
    if (progress) progress->store(1.0f);
    report.attempted = limit;
    report.reason = limit < chains.size() ? RevalidateReason::Truncated : RevalidateReason::Complete;

    // A worker that started on one session must not publish into another. The
    // pin keeps the old state alive, but if the live session identity changed the
    // result describes a process the UI is no longer looking at.
    auto current = session_lease();
    if (!current || current->recoveryID != report.sessionID || current->pid != report.pid) {
        report.reason = RevalidateReason::Error;
        report.resolved = 0;
        report.error = "the held session changed during revalidation";
        return report;
    }
    resolved = std::move(next);
    return report;
}
// ── DebugWatch: find what writes/accesses an address ────────────────────────────────────────────────

DebugWatch::~DebugWatch() {
    try { if (!stop() && controller_) controller_->orphan(); }
    catch (...) { if (controller_) controller_->orphan(); }
}

bool DebugWatch::start(const Target& target, uintptr_t addr, int size, bool on_write, std::string& err) {
    if (!addr || (size != 1 && size != 2 && size != 4 && size != 8) ||
        addr % static_cast<uintptr_t>(size) || static_cast<size_t>(size) > UINTPTR_MAX - addr) {
        err = "watch requires a nonzero address aligned to an exact 1/2/4/8-byte width";
        return false;
    }
    std::shared_ptr<DebugController> previous;
    uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> lifecycle(lifecycle_mtx_);
        if (controller_ && controller_->status().pending()) {
            err = "a watch or failed debugger cleanup is still owned";
            return false;
        }
        previous = controller_;
        generation = cancellation_generation_;
    }
    for (int attempt = 0; attempt < kAcquireAttempts; ++attempt) {
        std::string reserveError;
        auto controller = target.reserve_debugger(reserveError);
        if (!controller) {
            std::lock_guard<std::mutex> lifecycle(lifecycle_mtx_);
            if (cancellation_generation_ == generation) status_ = reserveError;
            err = reserveError;
            return false;
        }
        bool installed = false;
        {
            std::lock_guard<std::mutex> lifecycle(lifecycle_mtx_);
            // First attempt may replace the previous released controller; a retry
            // only installs into the slot it just cleared itself.
            const bool slotFree = attempt == 0 ? controller_ == previous : controller_ == nullptr;
            if (slotFree && cancellation_generation_ == generation) {
                controller_ = controller;
                status_ = "starting...";
                installed = true;
            }
        }
        if (!installed) {
            std::string cleanupError;
            bool released = controller->stop(&cleanupError);
            if (!released) controller->orphan();
            err = "watch admission was cancelled or a concurrent start selected another owner";
            if (!released) err += "; separate reservation recovery retained: " + cleanupError;
            return false;
        }
        std::string startError;
        const bool started = controller->start_watch({addr, size, on_write}, startError);
        {
            std::lock_guard<std::mutex> lifecycle(lifecycle_mtx_);
            if (controller_ == controller) status_ = started ? "starting..." : startError;
        }
        if (started) return true;
        if (startError.empty()) startError = "the debugger worker rejected the watch before acknowledging";
        if (!controller->status().retryableAcquire || attempt + 1 >= kAcquireAttempts) {
            err = startError;
            return false;
        }
        // Acquisition failed on thread churn before any watch was armed. Release
        // this reservation and take a fresh one; bounded by kAcquireAttempts.
        {
            std::lock_guard<std::mutex> lifecycle(lifecycle_mtx_);
            if (controller_ == controller) controller_.reset();
        }
        std::string cleanupError;
        if (!controller->stop(&cleanupError)) {
            controller->orphan();
            err = startError + "; churn retry could not release its reservation: " + cleanupError;
            std::lock_guard<std::mutex> lifecycle(lifecycle_mtx_);
            if (cancellation_generation_ == generation) status_ = err;
            return false;
        }
        previous = controller;
        err = startError;
    }
    return false;
}

bool DebugWatch::stop(std::string* error) {
    std::shared_ptr<DebugController> controller;
    {
        std::lock_guard<std::mutex> lifecycle(lifecycle_mtx_);
        ++cancellation_generation_;
        controller = controller_;
        if (!controller) status_ = "stopped";
    }
    if (!controller) { if (error) error->clear(); return true; }
    bool stopped = controller->stop(error);
    if (stopped) {
        std::lock_guard<std::mutex> lifecycle(lifecycle_mtx_);
        if (controller_ == controller) status_ = "stopped";
    }
    return stopped;
}

bool DebugWatch::running() const {
    std::lock_guard<std::mutex> lifecycle(lifecycle_mtx_);
    if (!controller_) return false;
    auto phase = controller_->status().phase;
    return phase == DebugPhase::Starting || phase == DebugPhase::Watching;
}

bool DebugWatch::pending() const {
    std::lock_guard<std::mutex> lifecycle(lifecycle_mtx_);
    return controller_ && controller_->status().pending();
}

std::vector<WriteHit> DebugWatch::hits() const {
    std::lock_guard<std::mutex> lifecycle(lifecycle_mtx_);
    return controller_ ? controller_->hits() : std::vector<WriteHit>{};
}

std::string DebugWatch::status() const {
    std::lock_guard<std::mutex> lifecycle(lifecycle_mtx_);
    if (!controller_) return status_;
    auto state = controller_->status();
    if (!state.error.empty()) return state.error;
    switch (state.phase) {
        case DebugPhase::Starting: return "starting...";
        case DebugPhase::Watching: return "watching... change the value in-game to catch the writer";
        case DebugPhase::Stopped: return "stopped transaction owns the debugger barrier";
        case DebugPhase::RecoveryPending: return "debugger cleanup pending - retry Stop";
        case DebugPhase::Released: return state.processExited ? "target exited" : "stopped";
    }
    return "unknown debugger state";
}

} // namespace hx
