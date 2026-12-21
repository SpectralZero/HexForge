// test_pe_target.cpp — Static PE file Target mode regression tests (ADR-039).
#include "test_trainer.hpp"
#include "../tool/autoasm.hpp"
#include "../tool/pe_target.hpp"

#include <windows.h>

#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace {

// Build a minimal valid PE32+ image in memory (optional CLR directory flag).
std::vector<uint8_t> build_synthetic_pe64(bool withClr, bool withAuthenticode) {
    std::vector<uint8_t> raw(0x1000, 0);
    IMAGE_DOS_HEADER dos{};
    dos.e_magic = IMAGE_DOS_SIGNATURE;
    dos.e_lfanew = 0x80;
    memcpy(raw.data(), &dos, sizeof(dos));

    const size_t ntOff = 0x80;
    DWORD sig = IMAGE_NT_SIGNATURE;
    memcpy(raw.data() + ntOff, &sig, 4);

    IMAGE_FILE_HEADER fh{};
    fh.Machine = IMAGE_FILE_MACHINE_AMD64;
    fh.NumberOfSections = 2;
    fh.TimeDateStamp = 0x65000001u;
    fh.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER64);
    fh.Characteristics = IMAGE_FILE_EXECUTABLE_IMAGE | IMAGE_FILE_LARGE_ADDRESS_AWARE;
    memcpy(raw.data() + ntOff + 4, &fh, sizeof(fh));

    IMAGE_OPTIONAL_HEADER64 opt{};
    opt.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    opt.AddressOfEntryPoint = 0x1000;
    opt.ImageBase = 0x140000000ULL;
    opt.SectionAlignment = 0x1000;
    opt.FileAlignment = 0x200;
    opt.SizeOfImage = 0x3000;
    opt.SizeOfHeaders = 0x400;
    opt.NumberOfRvaAndSizes = IMAGE_NUMBEROF_DIRECTORY_ENTRIES;
    if (withClr) {
        opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR].VirtualAddress = 0x1020;
        opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR].Size = 0x48;
    }
    if (withAuthenticode) {
        opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_SECURITY].VirtualAddress = 0xE00;
        opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_SECURITY].Size = 0x100;
    }
    memcpy(raw.data() + ntOff + 4 + sizeof(fh), &opt, sizeof(opt));

    const size_t secOff = ntOff + 4 + sizeof(fh) + sizeof(opt);
    IMAGE_SECTION_HEADER text{};
    memcpy(text.Name, ".text", 5);
    text.Misc.VirtualSize = 0x200;
    text.VirtualAddress = 0x1000;
    text.SizeOfRawData = 0x200;
    text.PointerToRawData = 0x400;
    text.Characteristics = IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ;
    memcpy(raw.data() + secOff, &text, sizeof(text));

    IMAGE_SECTION_HEADER data{};
    memcpy(data.Name, ".data", 5);
    data.Misc.VirtualSize = 0x400; // larger than rawSize (BSS zero-fill)
    data.VirtualAddress = 0x2000;
    data.SizeOfRawData = 0x200;
    data.PointerToRawData = 0x600;
    data.Characteristics = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE;
    memcpy(raw.data() + secOff + sizeof(IMAGE_SECTION_HEADER), &data, sizeof(data));

    // Plant known x64 code (mov eax, 42; ret) at .text raw offset 0x400.
    const uint8_t code[] = { 0xB8, 0x2A, 0x00, 0x00, 0x00, 0xC3 };
    memcpy(raw.data() + 0x400, code, sizeof(code));
    // Plant a known int32 sentinel (0x12345678) at .data raw offset 0x600.
    const uint32_t sentinel = 0x12345678u;
    memcpy(raw.data() + 0x600, &sentinel, 4);
    return raw;
}

} // namespace

void test_pe_target(const std::wstring& exeDir, const std::function<void(bool, const std::string&)>& check) {
    // 1. Real PE32+ executable on disk (hexforge_patch_fixture.exe next to test binary).
    {
        std::wstring fixture = exeDir + L"hexforge_patch_fixture.exe";
        if (GetFileAttributesW(fixture.c_str()) == INVALID_FILE_ATTRIBUTES)
            fixture = L"C:\\Windows\\System32\\notepad.exe";
        auto img = std::make_shared<hx::PeImageInfo>();
        std::string err;
        const bool loaded = hx::load_pe_image(fixture, *img, &err);
        check(loaded && img->is64 && img->imageBase != 0 && img->sizeOfImage >= 0x1000 && !img->sections.empty(),
              "pe_target: real x64 PE executable loads into virtual image (" + err + ")");
        if (loaded) {
            hx::Target t(hx::make_pe_target_ops(img));
            check(t.attach(hx::kPeStaticPid, err) && t.attached() && t.is_static_pe(),
                  "pe_target: Target attaches to static PE via TargetOps::pe_file");
            check(t.architecture() == hx::TargetArchitecture::X64,
                  "pe_target: PE32+ image reports X64 architecture");
            auto mods = t.modules();
            auto regs = t.regions();
            check(mods.size() == 1 && mods[0].base == img->imageBase && mods[0].size == img->sizeOfImage &&
                      !regs.empty(),
                  "pe_target: modules() and regions() expose mapped PE sections");

            uint16_t mz = 0;
            check(t.read(img->imageBase, &mz, 2) && mz == IMAGE_DOS_SIGNATURE,
                  "pe_target: read(imageBase) returns MZ header bytes");

            uint8_t epBytes[8] = {};
            check(img->entryPointRva == 0 || t.read(img->imageBase + img->entryPointRva, epBytes, sizeof(epBytes)),
                  "pe_target: entry point bytes are readable at imageBase + entryPointRva");

            // Fail-closed live-mutation refusals: write, alloc, debugger, Auto Asm all refuse.
            uint32_t zero = 0;
            check(!t.write_data(img->imageBase, &zero, 4),
                  "pe_target: write_data refuses on read-only static PE");
            check(!t.can_write_code() && !t.write_code(img->imageBase + img->entryPointRva, &zero, 4, {0}),
                  "pe_target: write_code refuses when thread control is absent");
            check(t.alloc_exec(img->imageBase, 4096) == 0,
                  "pe_target: alloc_exec refuses on static PE");
            std::string dbgErr;
            check(t.reserve_debugger(dbgErr) == nullptr && !dbgErr.empty(),
                  "pe_target: reserve_debugger refuses on static PE (Find Writes blocked)");

            hx::ActiveScript act;
            hx::AsmResult ares;
            check(!hx::asm_enable(t, "alloc(c, 64)\nc:\n  mov eax, 1\n  ret\n", "pe-test", act, ares, false),
                  "pe_target: Auto Asm Enable refuses on static PE");
            t.detach();
        }
    }

    // 2. Synthetic PE32+ with CLR (.NET) + Authenticode flags + Scanner + BSS zero-fill.
    {
        auto raw = build_synthetic_pe64(true, true);
        auto img = std::make_shared<hx::PeImageInfo>();
        std::string err;
        check(hx::load_pe_image_bytes(raw, L"managed_sample.exe", *img, &err) &&
                  img->isClr && img->hasAuthenticode && img->is64,
              "pe_target: .NET/CLR binary opens as a read-only byte image with CLR & Authenticode flags");

        hx::Target t(hx::make_pe_target_ops(img));
        check(t.attach(hx::kPeStaticPid, err), "pe_target: synthetic CLR PE attaches");

        // Verify .text bytes, .data sentinel, and BSS zero-fill past rawSize.
        uint8_t code[6] = {};
        uint32_t sent = 0, bss = 0xFFFFFFFFu;
        check(t.read(img->imageBase + 0x1000, code, 6) && code[0] == 0xB8 && code[5] == 0xC3,
              "pe_target: .text section bytes map cleanly to VirtualAddress");
        check(t.read(img->imageBase + 0x2000, &sent, 4) && sent == 0x12345678u &&
                  t.read(img->imageBase + 0x2300, &bss, 4) && bss == 0u,
              "pe_target: .data initialized bytes and BSS zero-fill map cleanly");

        // Existing Scanner (typed + AOB) works unmodified on the static PE Target!
        const size_t hits = t.first_scan(hx::ScanType::I32, (int64_t)0x12345678, true);
        const uintptr_t aobHit = t.aob_find_first({0xB8, 0x2A, 0x00, 0x00, 0x00, 0xC3},
                                                  {true, true, true, true, true, true}, false);
        check(hits == 1 && t.result_count() == 1 && aobHit == img->imageBase + 0x1000,
              "pe_target: typed Scanner and AOB scan work unmodified on static PE sections");

        // va_to_file_offset maps backed bytes and refuses BSS.
        uint32_t fileOff = 0;
        check(img->va_to_file_offset(img->imageBase + 0x1000, fileOff) && fileOff == 0x400 &&
                  !img->va_to_file_offset(img->imageBase + 0x2300, fileOff),
              "pe_target: va_to_file_offset resolves backed bytes and refuses unbacked BSS");
        t.detach();
    }

    // 3. Corrupt / non-PE file and ARM64 PE are refused cleanly.
    {
        std::vector<uint8_t> junk = { 'N', 'O', 'T', 'A', 'P', 'E', 0, 0 };
        hx::PeImageInfo bad;
        std::string err;
        check(!hx::load_pe_image_bytes(junk, L"junk.bin", bad, &err) && !err.empty(),
              "pe_target: non-PE / truncated input is refused with a clear reason");

        auto arm64 = build_synthetic_pe64(false, false);
        WORD armMachine = IMAGE_FILE_MACHINE_ARM64;
        memcpy(arm64.data() + 0x80 + 4, &armMachine, sizeof(armMachine));
        check(!hx::load_pe_image_bytes(arm64, L"arm64.exe", bad, &err) &&
                  err.find("unsupported PE machine architecture") != std::string::npos,
              "pe_target: ARM64 PE is refused upfront with unsupported architecture message");
    }

    // 4. Real 32-bit PE (SysWOW64\attrib.exe) reports X86 (is_wow64=TRUE), and real DLL
    //    (System32\kernel32.dll) exposes its export table in Static PE mode.
    {
        const std::wstring wow = L"C:\\Windows\\SysWOW64\\attrib.exe";
        if (GetFileAttributesW(wow.c_str()) != INVALID_FILE_ATTRIBUTES) {
            auto img32 = std::make_shared<hx::PeImageInfo>();
            std::string err;
            check(hx::load_pe_image(wow, *img32, &err) && !img32->is64,
                  "pe_target: 32-bit PE (SysWOW64\\attrib.exe) loads with is64=false");
            hx::Target t32(hx::make_pe_target_ops(img32));
            check(t32.attach(hx::kPeStaticPid, err) && t32.architecture() == hx::TargetArchitecture::X86,
                  "pe_target: 32-bit static PE reports TargetArchitecture::X86 (is_wow64=TRUE)");
            t32.detach();
        }
        const std::wstring k32 = L"C:\\Windows\\System32\\kernel32.dll";
        if (GetFileAttributesW(k32.c_str()) != INVALID_FILE_ATTRIBUTES) {
            auto dll = std::make_shared<hx::PeImageInfo>();
            std::string err;
            check(hx::load_pe_image(k32, *dll, &err) && dll->is64,
                  "pe_target: real system DLL (kernel32.dll) loads in Static PE mode");
            hx::Target td(hx::make_pe_target_ops(dll));
            if (td.attach(hx::kPeStaticPid, err)) {
                auto exps = td.module_exports(dll->imageBase);
                check(!exps.empty(), "pe_target: real DLL exposes parsed export table (" +
                                         std::to_string(exps.size()) + " exports)");
                td.detach();
            }
        }
    }

    // 5. ADR-042: non-destructive static PE byte patching, undo, refusal to overwrite
    //    source in place, Save Patched Copy As with CheckSumMappedFile, and signed warning.
    {
        auto raw = build_synthetic_pe64(false, true);
        auto img = std::make_shared<hx::PeImageInfo>();
        std::string err;
        check(hx::load_pe_image_bytes(raw, L"C:\\Temp\\orig_sample.exe", *img, &err),
              "pe_patch: synthetic signed PE loads");

        const uintptr_t codeVa = img->imageBase + 0x1000;
        // Stage a 1-byte patch (0xB8 -> 0x90) and verify rawFile is untouched.
        check(hx::stage_pe_patch(*img, codeVa, {0x90}, "NOP first byte", &err) &&
                  img->virtualImage[0x1000] == 0x90 && img->rawFile[0x400] == 0xB8 &&
                  img->stagedPatches.size() == 1,
              "pe_patch: stage_pe_patch mutates virtualImage only (rawFile untouched)");

        // Unbacked BSS patch is refused fail-closed.
        check(!hx::stage_pe_patch(*img, img->imageBase + 0x2300, {0x90}, "bad bss", &err) && !err.empty(),
              "pe_patch: staging a patch in unbacked BSS is refused");

        // Exact undo restores original byte.
        check(hx::undo_last_pe_patch(*img, &err) && img->virtualImage[0x1000] == 0xB8 &&
                  img->stagedPatches.empty(),
              "pe_patch: undo_last_pe_patch restores exact original byte");

        // Re-stage a patch and test Save Patched Copy As.
        check(hx::stage_pe_patch(*img, codeVa, {0x90, 0x90}, "2-byte NOP", &err),
              "pe_patch: re-stage 2-byte NOP succeeds");

        // Refusal to overwrite source file in place.
        check(!hx::save_patched_pe_copy(*img, img->path, nullptr, nullptr, nullptr, &err) &&
                  err.find("overwrite") != std::string::npos,
              "pe_patch: save_patched_pe_copy refuses to overwrite source PE in place");

        // Save to a new .patched.exe copy and verify checksum + bytes + Authenticode warning.
        wchar_t tempDir[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tempDir);
        std::wstring outPath = std::wstring(tempDir) + L"hexforge-test-" +
                               std::to_wstring(GetCurrentProcessId()) + L".patched.exe";
        DeleteFileW(outPath.c_str());
        uint32_t oldSum = 0, newSum = 0;
        bool signedWarn = false;
        check(hx::save_patched_pe_copy(*img, outPath, &oldSum, &newSum, &signedWarn, &err) &&
                  newSum != 0 && signedWarn,
              "pe_patch: Save Patched Copy writes atomically, updates checksum, and flags Authenticode warning");

        // Reload saved copy and verify patched bytes + stored header checksum match.
        hx::PeImageInfo reloaded;
        check(hx::load_pe_image(outPath, reloaded, &err) &&
                  reloaded.virtualImage[0x1000] == 0x90 && reloaded.virtualImage[0x1001] == 0x90 &&
                  reloaded.checkSum == newSum,
              "pe_patch: reloaded patched copy carries exact patched bytes and updated CheckSum");
        DeleteFileW(outPath.c_str());
    }

    // 7. BUG F7 regression: after attaching a Static PE and calling detach()
    //    (Close PE), attaching a live Win32 process via TargetOps::win32() must
    //    succeed cleanly instead of hitting pe_open_process error 87.
    {
        auto img = std::make_shared<hx::PeImageInfo>();
        std::string err;
        const auto bytes = build_synthetic_pe64(false, false);
        if (hx::load_pe_image_bytes(bytes, L"f7.exe", *img, &err)) {
            hx::Target t;
            check(t.attach_custom(hx::make_pe_target_ops(img), hx::kPeStaticPid, err) && t.is_static_pe(),
                  "pe_target(F7): attach static PE succeeds");
            t.detach();
            check(!t.attached() &&
                      t.attach_custom(hx::TargetOps::win32(), GetCurrentProcessId(), err) &&
                      t.attached() && !t.is_static_pe(),
                  "pe_target(F7): attaching live Win32 PID after Close PE succeeds (no error 87)");
            t.detach();
        }
    }

    // 8. BUG F2-Authenticode regression: Windows catalog-signed inbox binary
    //    (C:\Windows\System32\notepad.exe) sets hasAuthenticode = true.
    {
        const std::wstring notepad = L"C:\\Windows\\System32\\notepad.exe";
        if (GetFileAttributesW(notepad.c_str()) != INVALID_FILE_ATTRIBUTES) {
            hx::PeImageInfo np;
            std::string err;
            check(hx::load_pe_image(notepad, np, &err) && np.hasAuthenticode,
                  "pe_target(F2-Authenticode): catalog-signed notepad.exe is flagged as Authenticode signed");
        }
    }
}
