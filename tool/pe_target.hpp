// pe_target.hpp — Read-only static PE file Target mode (ADR-039).
//
// Maps a PE32 / PE32+ file on disk into an immutable virtual image at its
// preferred ImageBase and exposes it through hx::TargetOps so every read-only
// Studio surface (Scanner, AOB, Disasm, Hex, Struct, Modules/Exports, Memory
// Map, Snapshots, Xrefs, Call Graph) works without a running process.
//
// All live-mutation callbacks (write_memory, protect_memory, alloc_memory,
// free_memory, flush_cache) fail closed with ERROR_ACCESS_DENIED, and thread /
// debugger callbacks are nullptr. .NET / CLR binaries open as read-only raw
// byte images; managed IL/metadata is not semantically analyzed.
#pragma once

#include "backend.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace hx {

// Sentinel PID reserved for an attached static PE file target.
inline constexpr uint32_t kPeStaticPid = 0xFFFFFFFEu;
inline constexpr size_t kPeMaxFileBytes = 512ull * 1024ull * 1024ull;
inline constexpr size_t kPeMaxImageBytes = 1024ull * 1024ull * 1024ull;

struct PeSectionInfo {
    std::string name;
    uint32_t virtualAddress = 0;
    uint32_t virtualSize = 0;
    uint32_t rawOffset = 0;
    uint32_t rawSize = 0;
    uint32_t characteristics = 0;
    DWORD protect = PAGE_READONLY;
};

struct PeStagedPatch {
    uintptr_t va = 0;
    uint32_t fileOffset = 0;
    std::vector<uint8_t> original;
    std::vector<uint8_t> patched;
    std::string note;
};

struct PeImageInfo {
    std::wstring path;
    std::wstring name;
    bool is64 = false;
    bool isClr = false;            // IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR present
    bool hasAuthenticode = false;  // IMAGE_DIRECTORY_ENTRY_SECURITY present
    uintptr_t imageBase = 0;
    uint32_t sizeOfImage = 0;
    uint32_t sizeOfHeaders = 0;
    uint32_t entryPointRva = 0;
    uint32_t timeDateStamp = 0;
    uint32_t checkSum = 0;
    uint32_t securityDirOffset = 0;
    uint32_t securityDirSize = 0;
    std::vector<PeSectionInfo> sections;
    std::vector<uint8_t> rawFile;       // original on-disk bytes (immutable)
    std::vector<uint8_t> virtualImage;  // mapped [imageBase, imageBase + sizeOfImage)
    std::vector<PeStagedPatch> stagedPatches; // non-destructive in-memory patch journal (ADR-042)

    // Convert a virtual address inside [imageBase, imageBase + sizeOfImage) to a
    // raw file offset, or false if the address lies in unbacked BSS / outside sections.
    bool va_to_file_offset(uintptr_t va, uint32_t& outRawOffset) const noexcept;
};

// Non-destructive static PE byte patching (ADR-042).
// Stages an in-place byte patch in `img.virtualImage` + `img.stagedPatches`
// without touching `img.rawFile` or disk. Refuses unbacked BSS or OOB ranges.
bool stage_pe_patch(PeImageInfo& img, uintptr_t va, const std::vector<uint8_t>& newBytes,
                    const std::string& note, std::string* error = nullptr);
bool undo_last_pe_patch(PeImageInfo& img, std::string* error = nullptr);
void undo_all_pe_patches(PeImageInfo& img);

// Write a patched copy to a NEW path atomically (.tmp + MoveFileExW) and
// recompute OptionalHeader.CheckSum via CheckSumMappedFile (imagehlp.dll).
// Refuses to overwrite `img.path` in place; sets `outSignedWarning` when the
// image carries an Authenticode security directory.
bool save_patched_pe_copy(const PeImageInfo& img, const std::wstring& destPath,
                          uint32_t* outOldChecksum = nullptr,
                          uint32_t* outNewChecksum = nullptr,
                          bool* outSignedWarning = nullptr,
                          std::string* error = nullptr);

// Parse and map a PE file from disk into a read-only virtual image.
// Refuses non-PE, truncated, or oversized files cleanly.
bool load_pe_image(const std::wstring& path, PeImageInfo& out, std::string* error = nullptr);

// Parse and map a PE image directly from an in-memory byte buffer (for unit tests).
bool load_pe_image_bytes(const std::vector<uint8_t>& fileBytes, const std::wstring& name,
                         PeImageInfo& out, std::string* error = nullptr);

// Build a read-only TargetOps table backed by `image`.
// All write/alloc/protect callbacks fail closed; thread/debugger ops are nullptr.
TargetOps make_pe_target_ops(std::shared_ptr<PeImageInfo> image);

} // namespace hx
