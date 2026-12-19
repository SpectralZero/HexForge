// embedded_runtime.cpp — implement embedded_runtime.hpp (ADR-035).
#include "embedded_runtime.hpp"
#include "backend.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <new>
#include <thread>
#include <utility>

namespace hx {
namespace {

std::wstring g_lastTempPath;

uint64_t fnv1a64(const uint8_t* data, size_t size) {
    uint64_t h = 14695981039346656037ull;
    for (size_t i = 0; i < size; ++i) {
        h ^= data[i];
        h *= 1099511628211ull;
    }
    return h;
}

std::string hex64(uint64_t value) {
    char buf[17];
    snprintf(buf, sizeof(buf), "%016llx", (unsigned long long)value);
    return std::string(buf);
}

bool valid_hash(const std::string& hash) {
    if (hash.empty() || hash.size() > 64) return false;
    for (char c : hash) {
        const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!hex) return false;
    }
    return true;
}

std::wstring temp_directory() {
    wchar_t buf[MAX_PATH]{};
    DWORD n = GetTempPathW(MAX_PATH, buf);
    if (!n || n >= MAX_PATH) return {};
    std::wstring dir(buf, n);
    if (!dir.empty() && dir.back() != L'\\') dir += L'\\';
    return dir;
}

bool read_file_bytes(const std::wstring& path, std::vector<uint8_t>& out, std::string* error) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (error) *error = "could not open extracted runtime file";
        return false;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(h, &size) || size.QuadPart <= 0 || size.QuadPart > (64ll << 20)) {
        CloseHandle(h);
        if (error) *error = "extracted runtime file has an invalid size";
        return false;
    }
    out.resize((size_t)size.QuadPart);
    DWORD got = 0;
    bool ok = ReadFile(h, out.data(), (DWORD)out.size(), &got, nullptr) && got == out.size();
    CloseHandle(h);
    if (!ok) {
        if (error) *error = "could not read extracted runtime file";
        return false;
    }
    return true;
}

bool wait_for_pipe(uint32_t pid, DWORD timeoutMs) {
    using clock = std::chrono::steady_clock;
    const auto deadline = clock::now() + std::chrono::milliseconds(timeoutMs);
    const std::string name = "\\\\.\\pipe\\umf-studio-" + std::to_string(pid);
    while (clock::now() < deadline) {
        if (WaitNamedPipeA(name.c_str(), 50)) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return false;
}

std::wstring module_directory() {
    wchar_t buf[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (!n || n >= MAX_PATH) return {};
    std::wstring path(buf, n);
    size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash + 1);
}

} // namespace

bool embedded_resource(int id, EmbeddedBytes& out) {
    out = {};
    HMODULE mod = GetModuleHandleW(nullptr);
    if (!mod) return false;
    HRSRC res = FindResourceW(mod, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!res) return false;
    DWORD size = SizeofResource(mod, res);
    HGLOBAL loaded = LoadResource(mod, res);
    if (!loaded || !size) return false;
    const void* data = LockResource(loaded);
    if (!data) return false;
    out.data = static_cast<const uint8_t*>(data);
    out.size = size;
    return true;
}

bool embedded_resource_string(int id, std::string& out) {
    EmbeddedBytes bytes;
    if (!embedded_resource(id, bytes)) return false;
    out.assign(reinterpret_cast<const char*>(bytes.data), bytes.size);
    return true;
}

bool bundled_text_resource(int id, const wchar_t* assetRelPath, std::string& out) {
    out.clear();
    if (embedded_resource_string(id, out) && !out.empty()) return true;
    if (!assetRelPath || !assetRelPath[0]) return false;
    const std::wstring dir = module_directory();
    if (dir.empty()) return false;
    std::vector<uint8_t> bytes;
    if (!read_file_bytes(dir + assetRelPath, bytes, nullptr) || bytes.empty()) return false;
    out.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    return true;
}

std::string fnv1a64_hex(const uint8_t* data, size_t size) {
    if (!data || !size) return {};
    return hex64(fnv1a64(data, size));
}

std::string embedded_runtime_hash() {
    EmbeddedBytes bytes;
    if (!embedded_resource(kResRuntimeDll, bytes)) return {};
    return fnv1a64_hex(bytes.data, bytes.size);
}

std::wstring runtime_temp_path_for_hash(const std::string& hash, std::string* error) {
    if (!valid_hash(hash)) {
        if (error) *error = "runtime hash is empty or not hex";
        return {};
    }
    const std::wstring dir = temp_directory();
    if (dir.empty()) {
        if (error) *error = "could not resolve %TEMP%";
        return {};
    }
    std::wstring path = dir + L"hexforge-runtime-";
    for (char c : hash) path.push_back((wchar_t)(unsigned char)c);
    path += L".dll";
    return path;
}

std::wstring embedded_runtime_path(std::string* error) {
    const std::string hash = embedded_runtime_hash();
    if (hash.empty()) {
        if (error) *error = "embedded runtime resource is missing";
        return {};
    }
    return runtime_temp_path_for_hash(hash, error);
}

namespace {

bool disk_matches_blob(const std::wstring& path, const uint8_t* data, size_t size,
                       std::string* error) {
    std::vector<uint8_t> disk;
    if (!read_file_bytes(path, disk, error)) return false;
    if (disk.size() != size) {
        if (error) *error = "extracted runtime size does not match the embedded copy";
        return false;
    }
    if (fnv1a64(disk.data(), disk.size()) != fnv1a64(data, size)) {
        if (error) *error = "extracted runtime hash does not match the embedded copy";
        return false;
    }
    return true;
}

} // namespace

bool runtime_extracted_matches(const std::wstring& path, std::string* error) {
    EmbeddedBytes embedded;
    if (!embedded_resource(kResRuntimeDll, embedded)) {
        if (error) *error = "embedded runtime resource is missing";
        return false;
    }
    return disk_matches_blob(path, embedded.data, embedded.size, error);
}

bool ensure_runtime_blob(const std::wstring& path, const std::string& hash,
                         const uint8_t* data, size_t size, bool& wrote,
                         std::string* error) {
    if (error) error->clear();
    wrote = false;
    if (!data || !size || path.empty() || !valid_hash(hash)) {
        if (error) *error = "invalid runtime blob";
        return false;
    }
    if (fnv1a64_hex(data, size) != hash) {
        if (error) *error = "runtime blob does not match its expected hash";
        return false;
    }
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        std::string ignored;
        if (disk_matches_blob(path, data, size, &ignored)) return true;
    }
    // Write to a same-directory staging name and atomically replace the target
    // so a partially written file can never be mistaken for the verified copy.
    const std::wstring staging = path + L".tmp-" + std::to_wstring(GetCurrentProcessId());
    HANDLE h = CreateFileW(staging.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (error) *error = "could not create the extracted runtime file";
        return false;
    }
    DWORD put = 0;
    bool ok = WriteFile(h, data, (DWORD)size, &put, nullptr) && put == size;
    if (ok) ok = FlushFileBuffers(h) != FALSE;
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(staging.c_str());
        if (error) *error = "could not write the extracted runtime file";
        return false;
    }
    if (!MoveFileExW(staging.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(staging.c_str());
        if (disk_matches_blob(path, data, size, nullptr)) return true;
        if (error) *error = "could not publish the extracted runtime file";
        return false;
    }
    if (!disk_matches_blob(path, data, size, error)) {
        DeleteFileW(path.c_str());
        return false;
    }
    wrote = true;
    return true;
}

bool extract_runtime(std::wstring& outPath, std::string* error) {
    if (error) error->clear();
    outPath.clear();
    const std::string hash = embedded_runtime_hash();
    if (hash.empty()) {
        if (error) *error = "embedded runtime resource is missing";
        return false;
    }
    const std::wstring path = runtime_temp_path_for_hash(hash, error);
    if (path.empty()) return false;
    EmbeddedBytes embedded;
    if (!embedded_resource(kResRuntimeDll, embedded)) {
        if (error) *error = "embedded runtime resource is missing";
        return false;
    }
    bool wrote = false;
    if (!ensure_runtime_blob(path, hash, embedded.data, embedded.size, wrote, error)) return false;
    g_lastTempPath = path;
    outPath = path;
    return true;
}

bool inject_runtime(uint32_t pid, std::string* error) {
    if (error) error->clear();
    if (!pid) {
        if (error) *error = "injection requires a nonzero target pid";
        return false;
    }
    if (runtime_pipe_available(pid)) {
        // An existing runtime pipe is already active in this target; reuse it
        // instead of injecting a second copy.
        return true;
    }
    std::string loadedRuntime;
    if (find_loaded_runtime_module(pid, loadedRuntime)) {
        if (error) {
            *error = "target already has a runtime loaded (" + loadedRuntime +
                     ") — close the other tool or restart the game";
        }
        return false;
    }
    std::wstring path;
    if (!extract_runtime(path, error)) return false;
    std::string injectErr;
    if (!inject_dll(pid, path, injectErr)) {
        if (error) *error = injectErr;
        return false;
    }
    if (!wait_for_pipe(pid, 8000)) {
        if (error) *error = "runtime injected but its IPC pipe did not open";
        return false;
    }
    return true;
}

bool delete_runtime_blob(const std::wstring& path, std::string* error) {
    if (error) error->clear();
    if (path.empty()) return true;
    if (DeleteFileW(path.c_str())) return true;
    const DWORD err = GetLastError();
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) return true;
    if (error) *error = "could not delete the extracted runtime file (still loaded?)";
    SetLastError(err);
    return false;
}

bool cleanup_runtime(std::string* error) {
    if (error) error->clear();
    const std::string hash = embedded_runtime_hash();
    if (hash.empty()) return true;
    const std::wstring path = runtime_temp_path_for_hash(hash, nullptr);
    if (path.empty()) return true;
    if (delete_runtime_blob(path, error)) return true;
    // If a live target still maps the extracted DLL, Windows refuses immediate
    // deletion. Schedule deferred deletion on next reboot so no stale copy
    // lingers; never unload live hooks from under a running process.
    const DWORD err = GetLastError();
    if (err == ERROR_ACCESS_DENIED || err == ERROR_SHARING_VIOLATION) {
        BOOL scheduled = MoveFileExW(path.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
        if (error) {
            std::string narrow;
            int n = WideCharToMultiByte(CP_UTF8, 0, path.c_str(), (int)path.size(), nullptr, 0, nullptr, nullptr);
            if (n > 0) {
                narrow.resize((size_t)n);
                WideCharToMultiByte(CP_UTF8, 0, path.c_str(), (int)path.size(), narrow.data(), n, nullptr, nullptr);
            }
            if (scheduled) {
                *error = "runtime DLL held by target - scheduled for delete on reboot (close the game to remove " +
                         narrow + ")";
            } else {
                *error = "runtime DLL held by target - close the game to remove " + narrow;
            }
        }
    }
    return false;
}

bool runtime_temp_present() {
    const std::wstring path = embedded_runtime_path(nullptr);
    if (path.empty()) return false;
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

const std::wstring& runtime_temp_path() {
    if (g_lastTempPath.empty()) g_lastTempPath = embedded_runtime_path(nullptr);
    return g_lastTempPath;
}

} // namespace hx
