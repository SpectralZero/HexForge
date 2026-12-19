// test_embedded_runtime.cpp — standalone trainer embedded-runtime contracts
// (ADR-035). The test binary itself carries no RCDATA trainer resources, so
// resource-absent behaviour and the pure extraction/hash helpers are covered
// here; the real embedded copy is exercised by the exported-training run.
#include "../tool/embedded_runtime.hpp"
#include "../tool/backend.hpp"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

void test_embedded_runtime(const std::function<void(bool, const std::string&)>& check) {
    // FNV-1a 64-bit reference vectors.
    const char* vecA = "a";
    const char* vecFoo = "foobar";
    check(hx::fnv1a64_hex(reinterpret_cast<const uint8_t*>(vecA), 1) == "af63dc4c8601ec8c",
          "embedded: FNV-1a 64 matches the reference vector for 'a'");
    check(hx::fnv1a64_hex(reinterpret_cast<const uint8_t*>(vecFoo), 6) == "85944171f73967e8",
          "embedded: FNV-1a 64 matches the reference vector for 'foobar'");
    check(hx::fnv1a64_hex(nullptr, 0).empty() && hx::fnv1a64_hex(reinterpret_cast<const uint8_t*>(vecA), 0).empty(),
          "embedded: empty runtime bytes have no hash");

    // Extracted filename contract: %TEMP%\hexforge-runtime-<hash>.dll.
    std::string err;
    check(hx::runtime_temp_path_for_hash("", &err).empty() && !err.empty(),
          "embedded: empty hash is refused for the temp path");
    check(hx::runtime_temp_path_for_hash("not-hex!", &err).empty(),
          "embedded: non-hex hash is refused for the temp path");
    check(hx::runtime_temp_path_for_hash(std::string(65, 'a'), &err).empty(),
          "embedded: oversized hash is refused for the temp path");
    err.clear();
    const std::wstring temp = hx::runtime_temp_path_for_hash("0123456789ABCDEF", &err);
    check(err.empty() && temp.find(L"hexforge-runtime-0123456789ABCDEF.dll") != std::wstring::npos &&
          temp.find(L"\\") != std::wstring::npos,
          "embedded: valid hex hash maps to %TEMP%\\hexforge-runtime-<hash>.dll");

    // ensure_runtime_blob: hash refusal, write, skip-if-match, corruption repair, delete.
    wchar_t tmpDir[MAX_PATH]{};
    DWORD n = GetTempPathW(MAX_PATH, tmpDir);
    std::wstring path;
    if (n && n < MAX_PATH) path = std::wstring(tmpDir, n) + L"hexforge-embedded-test-" +
                                   std::to_wstring(GetCurrentProcessId()) + L".bin";
    const uint8_t blob[] = {0x4D, 0x5A, 0x90, 0x00, 0x03, 0x00, 0x00, 0x00};
    const std::string hash = hx::fnv1a64_hex(blob, sizeof(blob));
    bool wrote = false;
    err.clear();
    check(!hx::ensure_runtime_blob(path, "0000000000000000", blob, sizeof(blob), wrote, &err) &&
          !wrote && GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES,
          "embedded: a blob that does not match its expected hash refuses and writes nothing");
    err.clear();
    check(hx::ensure_runtime_blob(path, hash, blob, sizeof(blob), wrote, &err) && wrote && err.empty(),
          "embedded: extraction writes the verified runtime blob");
    wrote = true;
    err.clear();
    check(hx::ensure_runtime_blob(path, hash, blob, sizeof(blob), wrote, &err) && !wrote && err.empty(),
          "embedded: an existing matching extracted copy is reused without rewriting");
    {
        HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        uint8_t bad[sizeof(blob)] = {};
        DWORD put = 0;
        if (h != INVALID_HANDLE_VALUE) { WriteFile(h, bad, sizeof(bad), &put, nullptr); CloseHandle(h); }
    }
    wrote = false;
    err.clear();
    check(hx::ensure_runtime_blob(path, hash, blob, sizeof(blob), wrote, &err) && wrote && err.empty(),
          "embedded: a corrupted extracted copy is replaced with the verified blob");
    err.clear();
    check(!hx::runtime_extracted_matches(path, &err) && !err.empty(),
          "embedded: a resource-less host cannot certify an extracted copy (no embedded hash)");
    err.clear();
    check(hx::delete_runtime_blob(path, &err) && err.empty() &&
          GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES,
          "embedded: cleanup deletes the extracted runtime file");
    check(hx::delete_runtime_blob(path, &err), "embedded: cleanup of an already-absent file succeeds");

    // This test executable has no trainer RCDATA: extraction and hash fail closed.
    hx::EmbeddedBytes bytes;
    check(!hx::embedded_resource(hx::kResRuntimeDll, bytes) && bytes.data == nullptr && bytes.size == 0,
          "embedded: a host without trainer resources reports the runtime resource absent");
    check(hx::embedded_runtime_hash().empty(), "embedded: absent runtime resource yields no hash");
    std::wstring out;
    err.clear();
    check(!hx::extract_runtime(out, &err) && out.empty() && !err.empty(),
          "embedded: extraction refuses with a reason when no runtime is embedded");
    check(!hx::inject_runtime(0, &err) && !err.empty(),
          "embedded: injection refuses a zero target pid");
    check(!hx::inject_runtime(0, nullptr),
          "embedded: injection handles a null error pointer safely");
    std::string s;
    check(!hx::embedded_resource_string(hx::kResInterFont, s) && s.empty(),
          "embedded: absent font resource is reported, not fabricated");
    check(!hx::bundled_text_resource(hx::kResInterOfl, L"assets\\fonts\\does-not-exist-ofl.txt", s) && s.empty(),
          "embedded: absent bundled text resource and missing disk fallback return false");

    // Concurrent reader holding FILE_SHARE_READ: reuse succeeds without rewriting,
    // and delete_runtime_blob fails cleanly with GetLastError preserved while locked.
    {
        bool w2 = false;
        err.clear();
        check(hx::ensure_runtime_blob(path, hash, blob, sizeof(blob), w2, &err) && w2,
              "embedded: recreate verified blob for lock/share edge checks");
        HANDLE reader = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        check(reader != INVALID_HANDLE_VALUE, "embedded: opened concurrent shared reader handle");
        if (reader != INVALID_HANDLE_VALUE) {
            bool w3 = true;
            err.clear();
            check(hx::ensure_runtime_blob(path, hash, blob, sizeof(blob), w3, &err) && !w3 && err.empty(),
                  "embedded: matching blob is reused cleanly while another handle reads it");
            err.clear();
            check(!hx::delete_runtime_blob(path, &err) && !err.empty() && GetLastError() != ERROR_SUCCESS,
                  "embedded: delete_runtime_blob refuses while file is locked and preserves last error");
            CloseHandle(reader);
        }
        check(hx::delete_runtime_blob(path, &err), "embedded: delete succeeds once lock handle closes");
    }

    // Non-writable / non-existent directory path fails closed without creating partial files.
    {
        bool wBad = true;
        err.clear();
        const std::wstring badPath = L"Z:\\nonexistent-hexforge-dir-99999\\hexforge-runtime-" +
                                     std::wstring(hash.begin(), hash.end()) + L".dll";
        check(!hx::ensure_runtime_blob(badPath, hash, blob, sizeof(blob), wBad, &err) && !wBad && !err.empty(),
              "embedded: non-writable destination path refuses cleanly with a reason");
    }

    // runtime_temp_present is false when the embedded hash is absent.
    check(!hx::runtime_temp_present(), "embedded: no temp runtime is reported when nothing is embedded");

    // Existing-runtime probe helpers fail closed on pid 0.
    check(!hx::runtime_pipe_available(0), "embedded: runtime_pipe_available(0) is false");
    std::string loadedName = "sentinel";
    check(!hx::find_loaded_runtime_module(0, loadedName) && loadedName.empty(),
          "embedded: find_loaded_runtime_module(0) returns false and clears output");
}
