// mod_packager.hpp — Studio mod packaging (Phase F).
//
// Builds and reads a single-file .umf package: a validated mod.json manifest plus
// its entry file (a .lua script or a native .dll). Validation is strict and
// fail-closed: a package is only emitted when the manifest parses under the
// documented schema and the manifest's `entry` matches the included file with the
// right extension. Reading a package re-validates everything; a truncated or
// tampered container is refused, never partially returned.
//
// Container (byte layout, all lengths are decimal ASCII):
//     UMFPAK1\n
//     M <manifestLen>\n<manifest bytes>\n
//     E <entryNameLen>\n<entry name bytes>\n
//     D <dataLen>\n<entry bytes>\n
//     END\n
#pragma once

#include <string>

namespace hx {

inline constexpr size_t kMaxModManifest = 64 * 1024;
inline constexpr size_t kMaxModEntry = 64u * 1024 * 1024;

struct ModPackageInput {
    std::string manifestJson;   // the mod.json text
    std::string entryName;      // filename to embed; must equal manifest entry
    std::string entryBytes;     // the entry file contents (may be binary for a DLL)
};

struct ModPackage {
    bool ok = false;
    std::string error;          // set when !ok
    std::string bytes;          // the .umf container when ok
};

// Validate the manifest + entry and build the container.
ModPackage build_mod_package(const ModPackageInput& input);

// Parse and re-validate a container. On success fills manifestJson/entryName/
// entryBytes. Returns false and sets error on any structural or schema failure.
bool read_mod_package(const std::string& bytes, std::string& manifestJson,
                      std::string& entryName, std::string& entryBytes,
                      std::string* error = nullptr);

// Validate a manifest JSON on its own (used by the Studio before packaging).
bool validate_mod_manifest(const std::string& manifestJson,
                           std::string& entryName, std::string* error = nullptr);

} // namespace hx
