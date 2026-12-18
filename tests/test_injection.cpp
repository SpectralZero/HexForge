#include "test_injection.hpp"
#include "test_backend.hpp"
#include "../tool/backend.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <new>

namespace {
using Check = std::function<void(bool, const std::string&)>;
constexpr uint32_t kDirectory = 0x1010, kLoader = 0x1040, kBootstrap = 0x1080;
constexpr size_t kImageSize = 0x4000;
constexpr uintptr_t kArgument = 0x500000;
const std::wstring kRuntimePath = L"C:\\tools\\umf_runtime.dll";
const std::wstring kSystemDirectory = L"C:\\Windows\\System32";

enum class Change { None, Header, Export, Code, Protection, Path, Base };
enum class Kind { Process, Thread };

struct Image {
    hx::ModuleEntry module;
    std::vector<uint8_t> bytes;
    DWORD protection = PAGE_EXECUTE_READ;
    bool loaded = true;
    bool changedPath = false;
};

void put(Image& image, size_t offset, const void* data, size_t size) {
    if (offset <= image.bytes.size() && size <= image.bytes.size() - offset)
        memcpy(image.bytes.data() + offset, data, size);
}

Image image(std::wstring name, std::wstring path, uintptr_t base,
            const std::vector<std::pair<std::string, std::string>>& exports,
            const std::vector<uint32_t>& addresses) {
    Image result{{std::move(name), base, kImageSize, std::move(path)}, std::vector<uint8_t>(kImageSize)};
    IMAGE_DOS_HEADER dos{};
    dos.e_magic = IMAGE_DOS_SIGNATURE; dos.e_lfanew = 0x200;
    IMAGE_NT_HEADERS64 nt{};
    nt.Signature = IMAGE_NT_SIGNATURE;
    nt.FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
    nt.FileHeader.Characteristics = IMAGE_FILE_DLL;
    nt.FileHeader.TimeDateStamp = 42;
    nt.FileHeader.NumberOfSections = 2;
    nt.FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER64);
    nt.OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    nt.OptionalHeader.SizeOfImage = static_cast<DWORD>(kImageSize);
    nt.OptionalHeader.SizeOfHeaders = 0x1000;
    nt.OptionalHeader.NumberOfRvaAndSizes = IMAGE_NUMBEROF_DIRECTORY_ENTRIES;
    nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT] = {0x2000, 0x1000};
    std::array<IMAGE_SECTION_HEADER, 2> sections{};
    sections[0].VirtualAddress = 0x1000;
    sections[0].Misc.VirtualSize = sections[0].SizeOfRawData = 0x1000;
    sections[0].Characteristics = IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_EXECUTE;
    sections[1].VirtualAddress = 0x2000;
    sections[1].Misc.VirtualSize = sections[1].SizeOfRawData = 0x1000;
    sections[1].Characteristics = IMAGE_SCN_MEM_READ;
    IMAGE_EXPORT_DIRECTORY directory{};
    directory.Base = 1;
    directory.NumberOfFunctions = directory.NumberOfNames = static_cast<DWORD>(exports.size());
    directory.AddressOfFunctions = 0x2200;
    directory.AddressOfNames = 0x2300;
    directory.AddressOfNameOrdinals = 0x2400;
    put(result, 0, &dos, sizeof(dos)); put(result, 0x200, &nt, sizeof(nt));
    put(result, 0x200 + sizeof(nt), sections.data(), sizeof(sections));
    put(result, 0x2000, &directory, sizeof(directory));
    for (size_t i = 0; i < exports.size(); ++i) {
        uint32_t nameRva = 0x2500 + static_cast<uint32_t>(i) * 128;
        uint32_t function = addresses[i];
        uint16_t ordinal = static_cast<uint16_t>(i);
        if (!exports[i].second.empty()) {
            function = 0x2800 + static_cast<uint32_t>(i) * 128;
            put(result, function, exports[i].second.c_str(), exports[i].second.size() + 1);
        }
        put(result, 0x2200 + i * sizeof(function), &function, sizeof(function));
        put(result, 0x2300 + i * sizeof(nameRva), &nameRva, sizeof(nameRva));
        put(result, 0x2400 + i * sizeof(ordinal), &ordinal, sizeof(ordinal));
        put(result, nameRva, exports[i].first.c_str(), exports[i].first.size() + 1);
        std::array<uint8_t, 16> code{}; code.fill(0x90); code.back() = 0xC3;
        put(result, addresses[i], code.data(), code.size());
    }
    return result;
}

struct Process {
    std::array<Image, 4> images;
    DWORD wait = WAIT_TIMEOUT;
    BOOL wow64 = FALSE;
    std::array<uint8_t, 1024> argument{};
    size_t argumentSize = 0;
    bool allocated = false;
};
struct Handle {
    HANDLE value = nullptr;
    Kind kind = Kind::Process;
    size_t process = 0, stage = 0;
    LPVOID argument = nullptr;
    bool open = false, signaled = false;
    DWORD exitCode = 0;
};

struct Model : std::enable_shared_from_this<Model> {
    Model() : pid(nextPID.fetch_add(1)) {
        for (size_t i = 0; i < processes.size(); ++i) {
            uintptr_t offset = i * 0x1000000;
            processes[i].images = {
                image(L"kernel32.dll", kSystemDirectory + L"\\kernel32.dll", 0x00007FF100000000ULL + offset,
                      {{"SetDllDirectoryW", "KERNELBASE.SetDllDirectoryW"}, {"LoadLibraryW", "KERNELBASE.LoadLibraryW"}},
                      {kDirectory, kLoader}),
                image(L"KernelBase.dll", kSystemDirectory + L"\\KernelBase.dll", 0x00007FF200000000ULL + offset,
                      {{"SetDllDirectoryW", ""}, {"LoadLibraryW", ""}}, {kDirectory, kLoader}),
                image(L"umf_runtime.dll", kRuntimePath, 0x00007FF300000000ULL + offset,
                      {{"umf_runtime_start", ""}}, {kBootstrap}),
                image(L"umf_runtime.dll", L"C:\\old\\umf_runtime.dll", 0x00007FF400000000ULL + offset,
                      {{"umf_runtime_start", ""}}, {0x1100})
            };
            processes[i].images[2].loaded = processes[i].images[3].loaded = false;
        }
    }
    ~Model() {
        if (onDestroy) try { onDestroy(); } catch (...) {}
    }
    static std::atomic<DWORD> nextPID;
    const DWORD pid;
    std::array<Process, 2> processes;
    std::array<Handle, 32> handles{};
    size_t current = 0, nextHandle = 0;
    DWORD error = ERROR_SUCCESS;
    std::array<DWORD, 3> waits{WAIT_OBJECT_0, WAIT_OBJECT_0, WAIT_OBJECT_0};
    std::array<size_t, 3> created{}, completed{};
    std::array<bool, 2> failProcessClose{}, failThreadClose{};
    bool failProcessWait = false, failThreadPoll = false, failFree = false;
    bool failOpen = false, failAlloc = false, failWrite = false, shortWrite = false;
    bool failCreate = false, failExitQuery = false, failModules = false, failRead = false, failQuery = false;
    bool loadSucceeds = true, directorySucceeds = true, throwAtBootstrapSnapshot = false;
    bool falseZeroWrite = false, badProtocol = false, badEntry = false;
    bool unknownBootstrapOwner = false;
    WORD architecture = PROCESSOR_ARCHITECTURE_AMD64;
    Change change = Change::None;
    std::wstring runtimePath = kRuntimePath;
    size_t opens = 0, reads = 0, queries = 0, writes = 0, allocations = 0, frees = 0;
    size_t processWaits = 0, threadWaits = 0, moduleSnapshots = 0, closes = 0;
    std::array<size_t, 2> processCloses{}, threadCloses{}, processFrees{};
    std::function<void(Model&)> onModules;
    std::function<void()> onDestroy;

    static Model& self(void* context) noexcept { return *static_cast<Model*>(context); }
    Handle* handle(HANDLE value) noexcept {
        for (auto& h : handles) if (h.value == value && h.open) return &h;
        return nullptr;
    }
    Handle* process_handle(HANDLE value) noexcept {
        auto* h = handle(value);
        if (!h || h->kind != Kind::Process) { error = ERROR_INVALID_HANDLE; badProtocol = true; return nullptr; }
        return h;
    }
    HANDLE own(Kind kind, size_t process, size_t stage = 0, LPVOID argument = nullptr) noexcept {
        if (nextHandle == handles.size()) { error = ERROR_NOT_ENOUGH_MEMORY; return nullptr; }
        auto& h = handles[nextHandle];
        h = {reinterpret_cast<HANDLE>(uintptr_t(0x90000 + nextHandle * 16)), kind, process, stage, argument, true};
        ++nextHandle;
        return h.value;
    }
    size_t open_handles() const noexcept {
        size_t count = 0;
        for (const auto& h : handles) count += h.open;
        return count;
    }
    Image* at(size_t process, uintptr_t address, size_t size) noexcept {
        for (auto& img : processes[process].images)
            if (img.loaded && address >= img.module.base && address - img.module.base <= img.bytes.size() &&
                size <= img.bytes.size() - (address - img.module.base)) return &img;
        return nullptr;
    }
    void finish(Handle& h) noexcept {
        if (h.signaled) return;
        auto& p = processes[h.process];
        if (h.stage < 2) {
            const auto& expected = h.stage == 0 ? directory : runtimePath;
            if (!p.allocated || h.argument != reinterpret_cast<LPVOID>(kArgument + h.process * 0x10000) ||
                p.argumentSize != (expected.size() + 1) * sizeof(wchar_t) ||
                memcmp(p.argument.data(), expected.c_str(), p.argumentSize) != 0) badProtocol = true;
        } else if (h.argument) badProtocol = true;
        if (h.stage == 0) h.exitCode = directorySucceeds ? 1 : 0;
        if (h.stage == 1) {
            if (loadSucceeds) p.images[2].loaded = true;
            h.exitCode = loadSucceeds ? static_cast<DWORD>(p.images[2].module.base) : 0;
        }
        ++completed[h.stage];
        h.signaled = true;
    }
    void signal_threads() noexcept {
        for (auto& h : handles) if (h.open && h.kind == Kind::Thread) finish(h);
    }
    void exit(size_t process) noexcept {
        processes[process].wait = WAIT_OBJECT_0;
        processes[process].allocated = false;
        for (auto& h : handles) if (h.open && h.process == process && h.kind == Kind::Thread) h.signaled = true;
    }
    void change_image(size_t process) noexcept {
        auto& img = processes[process].images[1];
        switch (change) {
            case Change::Header: img.bytes[0x200 + offsetof(IMAGE_NT_HEADERS64, FileHeader) + offsetof(IMAGE_FILE_HEADER, TimeDateStamp)] ^= 1; break;
            case Change::Export: img.bytes[0x2200] ^= 1; break;
            case Change::Code: img.bytes[kDirectory] ^= 1; break;
            case Change::Protection: img.protection = PAGE_READONLY; break;
            case Change::Path: img.changedPath = true; break;
            case Change::Base: img.module.base += 0x100000; break;
            case Change::None: break;
        }
        change = Change::None;
    }
    const std::wstring directory = L"C:\\tools";

    hx::InjectionOps operations() {
        hx::InjectionOps ops;
        auto& t = ops.target;
        t.context = shared_from_this();
        t.open_process = [](void* context, DWORD access, BOOL inherit, DWORD pid) noexcept -> HANDLE {
            auto& m = self(context); ++m.opens;
            constexpr DWORD required = PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION |
                                       PROCESS_VM_WRITE | PROCESS_VM_READ | SYNCHRONIZE;
            if (m.failOpen || pid != m.pid || inherit || (access & required) != required) {
                m.error = ERROR_ACCESS_DENIED; return nullptr;
            }
            return m.own(Kind::Process, m.current);
        };
        t.close_handle = [](void* context, HANDLE value) noexcept {
            auto& m = self(context); ++m.closes;
            auto* h = m.handle(value);
            if (!h) { m.error = ERROR_INVALID_HANDLE; m.badProtocol = true; return FALSE; }
            if (h->kind == Kind::Thread) {
                ++m.threadCloses[h->process];
                if (!h->signaled && m.processes[h->process].wait != WAIT_OBJECT_0) m.badProtocol = true;
                if (m.failThreadClose[h->process]) { m.error = ERROR_ACCESS_DENIED; return FALSE; }
            } else {
                ++m.processCloses[h->process];
                if (m.processes[h->process].allocated) m.badProtocol = true;
                if (m.failProcessClose[h->process]) { m.error = ERROR_ACCESS_DENIED; return FALSE; }
            }
            h->open = false;
            return TRUE;
        };
        t.wait_process = [](void* context, HANDLE value) noexcept -> DWORD {
            auto& m = self(context); ++m.processWaits;
            auto* h = m.process_handle(value);
            if (!h || m.failProcessWait) { m.error = ERROR_ACCESS_DENIED; return WAIT_FAILED; }
            return m.processes[h->process].wait;
        };
        t.last_error = [](void* context) noexcept { return self(context).error; };
        t.system_info = [](void*, SYSTEM_INFO* info) noexcept {
            *info = {}; info->dwPageSize = 4096; info->dwAllocationGranularity = 65536;
        };
        t.native_system_info = [](void* context, SYSTEM_INFO* info) noexcept {
            *info = {}; info->wProcessorArchitecture = self(context).architecture;
        };
        t.is_wow64 = [](void* context, HANDLE value, BOOL* wow64) noexcept {
            auto& m = self(context); auto* h = m.process_handle(value);
            if (!h) return FALSE;
            *wow64 = m.processes[h->process].wow64; return TRUE;
        };
        t.query_memory = [](void* context, HANDLE value, LPCVOID address, MEMORY_BASIC_INFORMATION* info, SIZE_T size) noexcept -> SIZE_T {
            auto& m = self(context); ++m.queries;
            auto* h = m.process_handle(value);
            auto* img = h ? m.at(h->process, reinterpret_cast<uintptr_t>(address), 1) : nullptr;
            if (!h || !img || m.failQuery || size < sizeof(*info) || m.processes[h->process].wait != WAIT_TIMEOUT) {
                m.error = ERROR_INVALID_ADDRESS; return 0;
            }
            *info = {}; info->BaseAddress = info->AllocationBase = reinterpret_cast<LPVOID>(img->module.base);
            info->RegionSize = img->bytes.size(); info->State = MEM_COMMIT; info->Type = MEM_IMAGE;
            info->Protect = info->AllocationProtect = img->protection;
            return sizeof(*info);
        };
        t.read_memory = [](void* context, HANDLE value, LPCVOID address, LPVOID out, SIZE_T size, SIZE_T* got) noexcept {
            auto& m = self(context); ++m.reads; *got = 0;
            auto* h = m.process_handle(value);
            auto* img = h ? m.at(h->process, reinterpret_cast<uintptr_t>(address), size) : nullptr;
            if (!h || !img || m.failRead || m.processes[h->process].wait != WAIT_TIMEOUT) {
                m.error = ERROR_PARTIAL_COPY; return FALSE;
            }
            memcpy(out, img->bytes.data() + (reinterpret_cast<uintptr_t>(address) - img->module.base), size);
            *got = size; return TRUE;
        };
        t.alloc_memory = [](void* context, HANDLE value, LPVOID, SIZE_T size, DWORD kind, DWORD protection) noexcept -> LPVOID {
            auto& m = self(context); ++m.allocations;
            auto* h = m.process_handle(value);
            if (!h || m.failAlloc || size > m.processes[h->process].argument.size()) {
                m.error = ERROR_NOT_ENOUGH_MEMORY; return nullptr;
            }
            auto& p = m.processes[h->process];
            if (p.allocated || kind != (MEM_COMMIT | MEM_RESERVE) || protection != PAGE_READWRITE) m.badProtocol = true;
            p.allocated = true; p.argumentSize = size;
            return reinterpret_cast<LPVOID>(kArgument + h->process * 0x10000);
        };
        t.write_memory = [](void* context, HANDLE value, LPVOID address, LPCVOID data, SIZE_T size, SIZE_T* put) noexcept {
            auto& m = self(context); ++m.writes; *put = 0;
            auto* h = m.process_handle(value);
            if (!h || !m.processes[h->process].allocated || size > m.processes[h->process].argumentSize ||
                address != reinterpret_cast<LPVOID>(kArgument + h->process * 0x10000)) {
                m.error = ERROR_INVALID_ADDRESS; m.badProtocol = true; return FALSE;
            }
            auto& p = m.processes[h->process];
            if (m.falseZeroWrite) { memcpy(p.argument.data(), data, (std::min)(size, size_t(2))); m.error = ERROR_PARTIAL_COPY; return FALSE; }
            if (m.failWrite) { m.error = ERROR_PARTIAL_COPY; return FALSE; }
            *put = m.shortWrite && size ? size - 1 : size;
            memcpy(p.argument.data(), data, *put);
            m.change_image(h->process);
            return TRUE;
        };
        t.free_memory = [](void* context, HANDLE value, LPVOID address, SIZE_T size, DWORD kind) noexcept {
            auto& m = self(context); ++m.frees;
            auto* h = m.process_handle(value);
            if (!h) return FALSE;
            ++m.processFrees[h->process];
            auto& p = m.processes[h->process];
            if (!p.allocated || address != reinterpret_cast<LPVOID>(kArgument + h->process * 0x10000) || size || kind != MEM_RELEASE)
                m.badProtocol = true;
            for (const auto& thread : m.handles)
                if (thread.open && thread.kind == Kind::Thread && thread.process == h->process && !thread.signaled) m.badProtocol = true;
            if (m.failFree) { m.error = ERROR_ACCESS_DENIED; return FALSE; }
            p.allocated = false; return TRUE;
        };
        t.protect_memory = [](void*, HANDLE, LPVOID, SIZE_T, DWORD, DWORD*) noexcept { return FALSE; };
        t.flush_cache = [](void*, HANDLE, LPCVOID, SIZE_T) noexcept { return TRUE; };
        t.enumerate_modules_checked = [](void* context, HANDLE value, DWORD pid, std::vector<hx::ModuleEntry>& out, size_t cap) {
            auto& m = self(context); ++m.moduleSnapshots;
            auto* h = m.process_handle(value);
            if (!h || pid != m.pid || m.failModules || !cap) { m.error = ERROR_PARTIAL_COPY; return false; }
            if (m.onModules) m.onModules(m);
            if (m.throwAtBootstrapSnapshot && m.processes[h->process].images[2].loaded) throw std::bad_alloc();
            size_t count = 0;
            for (const auto& img : m.processes[h->process].images) count += img.loaded;
            if (count > cap) { m.error = ERROR_PARTIAL_COPY; return false; }
            std::vector<hx::ModuleEntry> result;
            for (const auto& img : m.processes[h->process].images) if (img.loaded) {
                result.push_back(img.module);
                if (img.changedPath) result.back().path = L"C:\\changed\\KernelBase.dll";
            }
            out = std::move(result); return true;
        };
        t.enumerate_modules = [](void* context, HANDLE value, DWORD pid) {
            auto ops = self(context).operations();
            std::vector<hx::ModuleEntry> out;
            ops.target.enumerate_modules_checked(context, value, pid, out, 4096);
            return out;
        };
        ops.create_thread = [](void* context, HANDLE value, uintptr_t address, LPVOID argument) noexcept -> HANDLE {
            auto& m = self(context); auto* h = m.process_handle(value);
            if (!h) return nullptr;
            auto& p = m.processes[h->process];
            size_t stage = 3;
            if (address == p.images[1].module.base + kDirectory) stage = 0;
            if (address == p.images[1].module.base + kLoader) stage = 1;
            if (p.images[2].loaded && address == p.images[2].module.base + kBootstrap) stage = 2;
            if (stage == 3) { m.badEntry = true; m.error = ERROR_INVALID_ADDRESS; return nullptr; }
            ++m.created[stage];
            if (m.failCreate) { m.error = ERROR_ACCESS_DENIED; return nullptr; }
            return m.own(Kind::Thread, h->process, stage, argument);
        };
        ops.wait_thread = [](void* context, HANDLE value, DWORD wait) noexcept -> DWORD {
            auto& m = self(context); ++m.threadWaits;
            auto* h = m.handle(value);
            if (!h || h->kind != Kind::Thread || (!wait && m.failThreadPoll)) {
                m.error = ERROR_ACCESS_DENIED; return WAIT_FAILED;
            }
            if (h->signaled) return WAIT_OBJECT_0;
            DWORD result = wait ? m.waits[h->stage] : WAIT_TIMEOUT;
            if (result == WAIT_OBJECT_0) m.finish(*h);
            if (result == WAIT_FAILED) m.error = ERROR_ACCESS_DENIED;
            return result;
        };
        ops.thread_exit = [](void* context, HANDLE value, DWORD* code) noexcept {
            auto& m = self(context); auto* h = m.handle(value);
            if (!h || !h->signaled || m.failExitQuery) { m.error = ERROR_ACCESS_DENIED; return FALSE; }
            *code = h->exitCode; return TRUE;
        };
        ops.file_attributes = [](void*, const wchar_t*) noexcept -> DWORD { return FILE_ATTRIBUTE_NORMAL; };
        ops.full_path = [](void*, const std::wstring& path, std::wstring& out) { out = path; return true; };
        ops.system_directory = [](void*, std::wstring& out) { out = kSystemDirectory; return true; };
        return ops;
    }
};
std::atomic<DWORD> Model::nextPID{48100};

uint64_t pending_id(DWORD pid) {
    for (const auto& status : hx::process_activity_recoveries()) if (status.pid == pid) return status.recoveryID;
    return 0;
}
hx::ProcessActivityStatus status(uint64_t id) {
    for (const auto& value : hx::process_activity_recoveries()) if (value.recoveryID == id) return value;
    return {};
}

struct Fixture {
    std::shared_ptr<Model> model = std::make_shared<Model>();
    std::string error;
    bool inject() { return hx::inject_dll(model->pid, kRuntimePath, error, model->operations()); }
    ~Fixture() {
        model->failProcessClose.fill(false); model->failThreadClose.fill(false);
        model->failFree = model->failProcessWait = model->failThreadPoll = false;
        model->exit(0); model->exit(1);
        while (auto id = pending_id(model->pid)) if (!hx::retry_process_activity(id)) break;
    }
};

void test_binding(const Check& check) {
    {
        Fixture f;
        check(f.inject() && f.error.empty() && f.model->created == std::array<size_t, 3>{1, 1, 1} &&
              f.model->completed == f.model->created && f.model->opens == 1 && f.model->frees == 2 &&
              f.model->open_handles() == 0 && !f.model->badEntry && !f.model->badProtocol,
              "injection: actual owner resolves forwarded loader exports at distinct remote module bases and remote bootstrap");
        check(static_cast<DWORD>(f.model->processes[0].images[2].module.base) == 0 && !pending_id(f.model->pid),
              "injection: a zero truncated loader HMODULE is not mistaken for failure or used as a remote address");
    }
    {
        Fixture f;
        f.model->loadSucceeds = false;
        f.model->processes[0].images[3].loaded = true;
        check(!f.inject() && f.model->created == std::array<size_t, 3>{1, 1, 0} && f.model->open_handles() == 0 &&
              !f.model->badEntry && f.error.find("path binding") != f.error.npos,
              "injection: failed LoadLibrary plus an older same-basename DLL never authorizes its bootstrap RVA");
    }
    {
        Fixture f;
        f.model->processes[0].images[2].module.path = L"C:\\redirected\\umf_runtime.dll";
        check(!f.inject() && f.model->created[2] == 0 && f.model->open_handles() == 0,
              "injection: redirected runtime image path is refused before bootstrap creation");
    }
    {
        Fixture f;
        size_t runtimeSnapshots = 0;
        f.model->onModules = [&](Model& model) {
            if (model.processes[0].images[2].loaded && ++runtimeSnapshots == 2)
                model.processes[0].images[2].bytes[kBootstrap] ^= 1;
        };
        check(!f.inject() && f.model->created == std::array<size_t, 3>{1, 1, 0} && f.model->open_handles() == 0 &&
              f.error.find("bytes changed") != f.error.npos,
              "injection: runtime entry changed after remote export resolution is refused before bootstrap execution");
    }
    for (Change change : {Change::Header, Change::Export, Change::Code, Change::Protection, Change::Path, Change::Base}) {
        Fixture f; f.model->change = change;
        check(!f.inject() && f.model->created == std::array<size_t, 3>{} && f.model->frees == 1 &&
              f.model->open_handles() == 0 && !f.model->badProtocol,
              "injection: changed remote image/header/export/code/path/mapping refuses before thread creation (" +
              std::to_string(static_cast<int>(change)) + ")");
    }
    {
        Fixture f;
        auto& image = f.model->processes[0].images[0];
        const char forward[] = "KERNELBASE.#1";
        put(image, 0x2800, forward, sizeof(forward));
        check(f.inject() && !f.model->badEntry, "injection: bounded ordinal-forwarded loader entry is resolved in its actual remote image");
    }
    {
        Fixture f;
        auto& image = f.model->processes[0].images[0];
        const char forward[] = "MISSING.SetDllDirectoryW";
        put(image, 0x2800, forward, sizeof(forward));
        check(!f.inject() && f.model->created == std::array<size_t, 3>{} && f.model->open_handles() == 0,
              "injection: missing/unbound forwarded system loader module fails closed without local-pointer fallback");
    }
    {
        Fixture f; f.model->failModules = true;
        check(!f.inject() && f.model->created == std::array<size_t, 3>{} && f.model->open_handles() == 0,
              "injection: incomplete checked held-process module snapshot refuses before remote execution");
    }
    for (bool query : {false, true}) {
        Fixture f; f.model->failQuery = query; f.model->failRead = !query;
        check(!f.inject() && f.model->created == std::array<size_t, 3>{} && f.model->open_handles() == 0,
              "injection: incomplete PE read or failed mapping query refuses before remote execution");
    }
    {
        Fixture f;
        auto ops = f.model->operations(); ops.target.enumerate_modules_checked = nullptr;
        check(!hx::inject_dll(f.model->pid, kRuntimePath, f.error, std::move(ops)) && f.model->opens == 0,
              "injection: legacy-only enumeration cannot silently stand in for a checked exact snapshot");
    }
    {
        Fixture f; f.model->processes[0].wow64 = TRUE;
        check(!f.inject() && f.model->moduleSnapshots == 0 && f.model->open_handles() == 0,
              "injection: exact held architecture rejects WOW64 before loader preparation");
    }
    // ADR-035: the embedded trainer extracts the runtime as
    // %TEMP%\hexforge-runtime-<hash>.dll. The injection contract accepts that
    // bounded hex-suffixed basename while still rejecting arbitrary DLL names.
    {
        const std::wstring extracted = L"C:\\tools\\hexforge-runtime-3f2a9c1b0d4e5f68.dll";
        Fixture f;
        auto& p = f.model->processes[0];
        p.images[2].module.name = L"hexforge-runtime-3f2a9c1b0d4e5f68.dll";
        p.images[2].module.path = extracted;
        p.images[3].module.name = p.images[2].module.name;
        p.images[3].module.path = L"C:\\old\\hexforge-runtime-3f2a9c1b0d4e5f68.dll";
        f.model->runtimePath = extracted;
        std::string error;
        check(hx::inject_dll(f.model->pid, extracted, error, f.model->operations()) &&
              f.model->processes[0].images[2].loaded && !f.model->badProtocol && f.model->created[2] == 1,
              "injection: extracted hexforge-runtime-<hash>.dll basename is accepted for the embedded trainer runtime");
    }
    {
        Fixture f;
        check(!hx::inject_dll(f.model->pid, L"C:\\tools\\not_the_runtime.dll", f.error, f.model->operations()) &&
              f.model->opens == 0,
              "injection: an arbitrary DLL basename is still refused for the embedded runtime path");
        check(!hx::inject_dll(f.model->pid, L"C:\\tools\\hexforge-runtime-xyz.dll", f.error, f.model->operations()) &&
              f.model->opens == 0,
              "injection: a non-hex hexforge-runtime- suffix is refused for the embedded runtime path");
        check(!hx::inject_dll(f.model->pid, L"C:\\tools\\hexforge-runtime-.dll", f.error, f.model->operations()) &&
              f.model->opens == 0,
              "injection: an empty hexforge-runtime- hash is refused for the embedded runtime path");
    }
}

void test_timeout_ownership(const Check& check) {
    for (size_t stage = 0; stage < 3; ++stage) {
        Fixture f; f.model->waits[stage] = WAIT_TIMEOUT;
        check(!f.inject(), "injection timeout: original stage returns failure while retaining its exact native owner");
        uint64_t id = pending_id(f.model->pid);
        auto debt = status(id);
        check(id && debt.countsKnown && debt.ownedHandles == 2 && debt.remoteAllocations == (stage < 2 ? 1 : 0) &&
              !debt.processExited && !f.model->badProtocol,
              "injection timeout: thread, live process and any argument remain counted after initial completion");
        auto created = f.model->created;
        size_t opens = f.model->opens, frees = f.model->frees;
        check(id && !hx::retry_process_activity(id, &f.error) && f.model->created == created && f.model->opens == opens &&
              f.model->frees == frees && !f.model->badProtocol,
              "injection timeout: retry of a still-running thread neither frees its argument nor reopens/replays work");
        check(!f.inject() && f.model->opens == opens,
              "injection timeout: another raw operation is blocked before held-process acquisition");
        {
            hx::DebugMutationLock mutation(f.model->pid, f.model.get());
            check(!mutation, "injection timeout: live activity excludes debugger/ordinary mutation admission");
        }
        f.model->signal_threads();
        check(id && hx::retry_process_activity(id, &f.error) && !status(id).pending() &&
              f.model->created == created && f.model->opens == opens && f.model->open_handles() == 0 && !f.model->badProtocol,
              "injection timeout: late completion releases exact resources without proceeding to later injection stages");
    }
    {
        Fixture f; f.model->waits[0] = WAIT_FAILED; f.model->failThreadPoll = true;
        check(!f.inject(), "injection waits: initial thread wait and zero-time query can both fail");
        uint64_t id = pending_id(f.model->pid);
        check(id && status(id).remoteAllocations == 1 && f.model->frees == 0 && !hx::retry_process_activity(id, &f.error),
              "injection waits: failed thread waits never establish completion or permission to free the argument");
        f.model->failThreadPoll = false; f.model->failProcessWait = true;
        f.model->signal_threads();
        check(!hx::retry_process_activity(id, &f.error) && status(id).ownedHandles == 1 && status(id).remoteAllocations == 0 &&
              f.model->processCloses[0] == 0,
              "injection waits: known thread completion can release argument/thread while unknown process liveness retains held identity");
        f.model->failProcessWait = false;
        check(hx::retry_process_activity(id, &f.error) && f.model->open_handles() == 0 && !f.model->badProtocol,
              "injection waits: recovered exact process query permits only final handle close");
    }
}

void test_independent_cleanup(const Check& check) {
    {
        Fixture f; f.model->failFree = true; f.model->failThreadClose[0] = true; f.model->failProcessClose[0] = true;
        check(!f.inject(), "injection cleanup: successful remote call can leave independent free/thread/process close failures");
        uint64_t id = pending_id(f.model->pid);
        check(id && status(id).ownedHandles == 2 && status(id).remoteAllocations == 1 && f.model->processCloses[0] == 0,
              "injection cleanup: late failed free/close keeps process identity until every separate obligation retires");
        auto created = f.model->created;
        f.model->failFree = false;
        check(!hx::retry_process_activity(id, &f.error) && status(id).remoteAllocations == 0 && status(id).ownedHandles == 2,
              "injection cleanup: argument retirement does not erase a failed thread close");
        size_t frees = f.model->frees;
        f.model->failThreadClose[0] = false;
        check(!hx::retry_process_activity(id, &f.error) && status(id).ownedHandles == 1 && f.model->frees == frees,
              "injection cleanup: thread close retirement does not erase failed process close or repeat an already retired free");
        f.model->failProcessClose[0] = false;
        check(hx::retry_process_activity(id, &f.error) && hx::retry_process_activity(id, &f.error) &&
              f.model->open_handles() == 0 && f.model->created == created && f.model->opens == 1 && !f.model->badProtocol,
              "injection cleanup: final close is idempotent and all retries remain release-only");
    }
    for (bool partial : {false, true}) {
        Fixture f;
        f.model->falseZeroWrite = !partial; f.model->shortWrite = partial;
        check(!f.inject() && f.model->created == std::array<size_t, 3>{} && f.model->frees == 1 &&
              f.model->open_handles() == 0 && !f.model->badProtocol,
              "injection cleanup: false/zero or successful-short argument write retires owned scratch without publishing/replaying execution");
    }
    {
        Fixture f; f.model->failAlloc = true;
        check(!f.inject() && f.model->created == std::array<size_t, 3>{} && f.model->frees == 0 && f.model->open_handles() == 0,
              "injection cleanup: failed argument allocation releases only its pre-owned process handle");
    }
    {
        Fixture f; f.model->failCreate = true;
        check(!f.inject() && f.model->created[0] == 1 && f.model->frees == 1 && f.model->open_handles() == 0,
              "injection cleanup: failed thread creation still owns and frees its unexposed argument");
    }
    {
        Fixture f; f.model->failExitQuery = true;
        check(!f.inject() && f.model->created[0] == 1 && f.model->frees == 1 && f.model->open_handles() == 0 && !f.model->badProtocol,
              "injection cleanup: late exit-code query failure preserves proven thread completion but never advances original work");
    }
    {
        Fixture f; f.model->throwAtBootstrapSnapshot = true; f.model->failProcessClose[0] = true;
        bool threw = false;
        try { f.inject(); } catch (const std::bad_alloc&) { threw = true; }
        uint64_t id = pending_id(f.model->pid);
        check(threw && id && status(id).ownedHandles == 1 && f.model->completed == std::array<size_t, 3>{1, 1, 0},
              "injection exceptions: preparation throw after loader effects preserves the original exception and late close owner");
        auto created = f.model->created;
        f.model->throwAtBootstrapSnapshot = false; f.model->failProcessClose[0] = false;
        check(hx::retry_process_activity(id, &f.error) && f.model->created == created && f.model->opens == 1 &&
              f.model->open_handles() == 0,
              "injection exceptions: recovery after partial progress is close-only, never delayed bootstrap or loader replay");
    }
}

void test_incarnation_and_finalization(const Check& check) {
    {
        Fixture f; f.model->waits[0] = WAIT_TIMEOUT;
        check(!f.inject(), "injection incarnation: old exact process retains a timed-out thread and argument");
        uint64_t id = pending_id(f.model->pid);
        f.model->exit(0); f.model->current = 1;
        f.model->failThreadClose[0] = true;
        check(!hx::retry_process_activity(id, &f.error) && status(id).processExited && status(id).remoteAllocations == 0 &&
              f.model->processFrees[0] == 0,
              "injection incarnation: exact old exit discharges only old address-space debt, not failed local handle closes");
        f.model->waits.fill(WAIT_OBJECT_0);
        check(f.inject() && f.model->opens == 2 && f.model->processFrees[0] == 0 && f.model->processFrees[1] == 2,
              "injection incarnation: reused PID can acquire the distinct new held image while old exited close-only debt remains");
        f.model->failThreadClose[0] = false;
        auto created = f.model->created;
        check(hx::retry_process_activity(id, &f.error) && f.model->opens == 2 && f.model->created == created &&
              f.model->open_handles() == 0 && !f.model->badProtocol && !f.model->badEntry,
              "injection incarnation: old retry closes only old handles, never reacquiring or mutating the new process");
    }
    {
        Fixture f;
        bool observed = false, reentryRefused = false, independent = false;
        f.model->onModules = [&](Model& model) {
            if (observed) return;
            observed = true;
            uint64_t id = pending_id(model.pid);
            auto snapshot = status(id);
            size_t waits = model.processWaits;
            std::string error;
            reentryRefused = id && snapshot.phase == hx::DebugPhase::Starting && !snapshot.countsKnown &&
                             !hx::retry_process_activity(id, &error) && model.processWaits == waits;
            hx::DebugMutationLock other(model.pid + 100000, nullptr);
            independent = static_cast<bool>(other);
        };
        check(f.inject() && observed && reentryRefused && independent,
              "injection producer: cached Starting status and retry barrier never read native fields while producer callbacks run outside registry");
    }
    {
        auto model = std::make_shared<Model>();
        model->waits[0] = WAIT_TIMEOUT;
        auto destroyed = std::make_shared<std::atomic<bool>>(false);
        auto unlocked = std::make_shared<std::atomic<bool>>(false);
        DWORD pid = model->pid;
        model->onDestroy = [destroyed, unlocked, pid] {
            hx::DebugMutationLock other(pid + 100000, nullptr);
            unlocked->store(static_cast<bool>(other));
            destroyed->store(true);
        };
        std::string error;
        check(!hx::inject_dll(pid, kRuntimePath, error, model->operations()), "injection finalization: actual owner outlives the initial caller");
        uint64_t id = pending_id(pid);
        std::weak_ptr<Model> weak = model;
        model.reset();
        auto held = weak.lock();
        check(held && !destroyed->load(), "injection finalization: immutable operation context remains retained by pending native resources");
        if (held) held->signal_threads();
        held.reset();
        check(id && hx::retry_process_activity(id, &error) && weak.expired() && destroyed->load() && unlocked->load(),
              "injection finalization: successful retry releases the last context outside registry mutex before acknowledging retirement");
        if (!weak.expired()) {
            auto cleanup = weak.lock(); cleanup->exit(0); cleanup->failThreadClose.fill(false); cleanup->failProcessClose.fill(false);
            cleanup.reset(); if (id) hx::retry_process_activity(id);
        }
    }
}
}

void test_injection(const Check& check) {
    test_binding(check);
    test_timeout_ownership(check);
    test_independent_cleanup(check);
    test_incarnation_and_finalization(check);
}

#ifdef HX_INJECTION_TEST_MAIN
int main() {
    size_t checks = 0, failures = 0;
    auto check = [&](bool ok, const std::string& text) {
        ++checks; if (!ok) ++failures;
        printf("%s %s\n", ok ? "[ ok ]" : "[FAIL]", text.c_str());
    };
    run_backend_ownership_regressions(check);
    test_injection(check);
    printf("\n%zu ownership/injection checks, %zu failed\n", checks, failures);
    return failures ? 1 : 0;
}
#endif
