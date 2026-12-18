// embedded_runtime.hpp — extraction, hashing, injection and cleanup for the
// runtime DLL embedded in the standalone trainer (ADR-035).
//
// The exported trainer carries a compressed-free RCDATA copy of umf_runtime.dll
// and extracts it to %TEMP%\hexforge-runtime-<hash>.dll only when a Lua cheat or
// the in-game overlay needs the in-target engine. Injection is the same verified
// LoadLibrary/bootstrap path used by the Studio; the extracted filename is
// accepted by inject_dll because it carries the hexforge-runtime- prefix and a
// bounded hex digest.
#pragma once

#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>

namespace hx {

// RCDATA resource ids embedded by the trainer build (tool/hexforge.rc + the
// CMake-generated resource script).
inline constexpr int kResRuntimeDll = 201;
inline constexpr int kResInterFont = 202;
inline constexpr int kResMonoFont = 203;
inline constexpr int kResInterOfl = 204;
inline constexpr int kResMonoOfl = 205;

struct EmbeddedBytes {
    const uint8_t* data = nullptr;
    size_t size = 0;
};

// Read an RCDATA resource from the current executable. Returns false when the
// resource is absent or empty. The returned pointer is owned by the loader and
// remains valid for the process lifetime.
bool embedded_resource(int id, EmbeddedBytes& out);

// Load an RCDATA resource as a std::string (used for font data and OFL text).
bool embedded_resource_string(int id, std::string& out);

// Load a bundled text file (e.g. OFL licence): checks RCDATA first (exported
// trainer), then falls back to `<exe_dir>\<assetRelPath>` (Studio on disk).
bool bundled_text_resource(int id, const wchar_t* assetRelPath, std::string& out);

// FNV-1a 64-bit over the embedded runtime bytes, rendered as 16 lowercase hex
// characters. Empty when the resource is missing.
std::string embedded_runtime_hash();

// Pure helpers shared with the tests: FNV-1a 64-bit rendered as hex, and the
// %TEMP%\hexforge-runtime-<hash>.dll path for a validated hex digest.
std::string fnv1a64_hex(const uint8_t* data, size_t size);
std::wstring runtime_temp_path_for_hash(const std::string& hash, std::string* error = nullptr);

// %TEMP% path the runtime is extracted to: hexforge-runtime-<hash>.dll.
std::wstring embedded_runtime_path(std::string* error = nullptr);

// True when the extracted file exists with the exact embedded size and hash.
bool runtime_extracted_matches(const std::wstring& path, std::string* error = nullptr);

// Extract the embedded runtime to embedded_runtime_path() unless a matching
// file is already there (hash + size verified). Returns the path.
bool extract_runtime(std::wstring& outPath, std::string* error = nullptr);

// Put `data` at `path` unless an existing file already matches `hash` and size.
// Writes atomically through a staging file and verifies the result. `wrote` is
// true only when the file was created/replaced.
bool ensure_runtime_blob(const std::wstring& path, const std::string& hash,
                         const uint8_t* data, size_t size, bool& wrote,
                         std::string* error = nullptr);

// Delete one extracted runtime file. Returns true when the file is gone.
bool delete_runtime_blob(const std::wstring& path, std::string* error = nullptr);

// Inject the extracted runtime into pid and wait for its IPC pipe to accept a
// bounded connection. Returns false with a reason when extraction or injection
// fails; never weakens inject_dll's validation.
bool inject_runtime(uint32_t pid, std::string* error = nullptr);

// Delete the extracted runtime file. Returns true when no extracted leftover
// remains (a still-loaded DLL keeps the file locked until the target exits).
bool cleanup_runtime(std::string* error = nullptr);

// True when the extracted file is present on disk.
bool runtime_temp_present();

// Path recorded by the last extract/inject (for tests and status display).
const std::wstring& runtime_temp_path();

} // namespace hx
