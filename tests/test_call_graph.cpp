// test_call_graph.cpp — .pdata function boundaries & static call tree tests (ADR-041).
#include "test_trainer.hpp"
#include "../tool/call_graph.hpp"
#include "../tool/pe_target.hpp"

#include <windows.h>

#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace {

// Build a synthetic PE32+ image with 3 .pdata functions:
//   FuncA (RVA 0x1000): calls FuncB + contains an immediate 0xE8 byte (false-positive trap!)
//   FuncB (RVA 0x1040): calls FuncA (cycle A -> B -> A)
//   FuncC (RVA 0x1080): calls FuncC (self-recursion C -> C)
std::vector<uint8_t> build_callgraph_pe64() {
    std::vector<uint8_t> raw(0x1400, 0);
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
    opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION].VirtualAddress = 0x2000;
    opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION].Size = 3 * sizeof(RUNTIME_FUNCTION);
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

    IMAGE_SECTION_HEADER pdata{};
    memcpy(pdata.Name, ".pdata", 6);
    pdata.Misc.VirtualSize = 0x200;
    pdata.VirtualAddress = 0x2000;
    pdata.SizeOfRawData = 0x200;
    pdata.PointerToRawData = 0x600;
    pdata.Characteristics = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ;
    memcpy(raw.data() + secOff + sizeof(IMAGE_SECTION_HEADER), &pdata, sizeof(pdata));

    // .pdata entries at raw 0x600
    RUNTIME_FUNCTION rfs[3] = {
        { 0x1000, 0x1020, 0x2100 }, // FuncA
        { 0x1040, 0x1060, 0x2100 }, // FuncB
        { 0x1080, 0x10A0, 0x2100 }, // FuncC
    };
    memcpy(raw.data() + 0x600, rfs, sizeof(rfs));

    // FuncA @ raw 0x400 (RVA 0x1000):
    //   0x1000: B8 E8 7A 00 00  -> mov eax, 0x00007AE8  (contains 0xE8 inside immediate!)
    //   0x1005: E8 36 00 00 00  -> call 0x1040 (FuncB; rel = 0x1040 - 0x100A = 0x36)
    //   0x100A: C3              -> ret
    const uint8_t fnA[] = { 0xB8, 0xE8, 0x7A, 0x00, 0x00, 0xE8, 0x36, 0x00, 0x00, 0x00, 0xC3 };
    memcpy(raw.data() + 0x400, fnA, sizeof(fnA));

    // FuncB @ raw 0x440 (RVA 0x1040):
    //   0x1040: E8 BB FF FF FF  -> call 0x1000 (FuncA; rel = 0x1000 - 0x1045 = -0x45 = 0xFFFFFFBB)
    //   0x1045: C3              -> ret
    const uint8_t fnB[] = { 0xE8, 0xBB, 0xFF, 0xFF, 0xFF, 0xC3 };
    memcpy(raw.data() + 0x440, fnB, sizeof(fnB));

    // FuncC @ raw 0x480 (RVA 0x1080):
    //   0x1080: E8 FB FF FF FF  -> call 0x1080 (FuncC self-recursion; rel = -5)
    //   0x1085: C3              -> ret
    const uint8_t fnC[] = { 0xE8, 0xFB, 0xFF, 0xFF, 0xFF, 0xC3 };
    memcpy(raw.data() + 0x480, fnC, sizeof(fnC));

    return raw;
}

} // namespace

void test_call_graph(const std::wstring& exeDir, const std::function<void(bool, const std::string&)>& check) {
    // 1. Synthetic PE32+ verifying Zydis boundary-walk (no false positives from
    //    0xE8 inside immediates), callers/callees, mutual cycle A->B->A, and self-recursion C->C.
    {
        auto raw = build_callgraph_pe64();
        auto img = std::make_shared<hx::PeImageInfo>();
        std::string err;
        check(hx::load_pe_image_bytes(raw, L"cg_synth.exe", *img, &err),
              "call_graph: synthetic PE32+ loads");
        hx::Target t(hx::make_pe_target_ops(img));
        check(t.attach(hx::kPeStaticPid, err), "call_graph: synthetic PE attaches");

        std::vector<hx::FunctionEntry> funcs;
        check(hx::enumerate_pdata_functions(t, img->imageBase, img->sizeOfImage, funcs, &err) &&
                  funcs.size() == 3,
              "call_graph: .pdata enumerates all 3 RUNTIME_FUNCTION entries");

        const uintptr_t fnA = img->imageBase + 0x1000;
        const uintptr_t fnB = img->imageBase + 0x1040;
        const uintptr_t fnC = img->imageBase + 0x1080;

        const auto* hitA = hx::find_containing_function(funcs, fnA + 5);
        check(hitA && hitA->begin == fnA,
              "call_graph: find_containing_function maps mid-function address to BeginAddress");

        auto calleesA = hx::find_callees(t, funcs, funcs[0]);
        check(calleesA.size() == 1 && calleesA[0].calleeBegin == fnB && calleesA[0].callSite == fnA + 5,
              "call_graph: Zydis walk finds exact callee and ignores 0xE8 inside mov immediate");

        auto callersB = hx::find_callers(t, funcs, fnB);
        check(callersB.size() == 1 && callersB[0].callerBegin == fnA,
              "call_graph: find_callers locates FuncA calling FuncB");

        // 2-hop call tree on mutual cycle A -> B -> A must terminate and flag recursive=true.
        auto treeA = hx::build_call_tree(t, funcs, fnA, 2);
        check(treeA.children.size() == 1 && treeA.children[0].funcBegin == fnB &&
                  treeA.children[0].children.size() == 1 &&
                  treeA.children[0].children[0].funcBegin == fnA &&
                  treeA.children[0].children[0].recursive,
              "call_graph: 2-hop call tree detects A->B->A cycle and terminates safely");

        // Self-recursion C -> C terminates at depth 1 with recursive=true.
        auto treeC = hx::build_call_tree(t, funcs, fnC, 2);
        check(treeC.children.size() == 1 && treeC.children[0].funcBegin == fnC &&
                  treeC.children[0].recursive && treeC.children[0].children.empty(),
              "call_graph: self-recursive C->C function is flagged recursive without infinite loop");
        t.detach();
    }

    // 2. Real x64 PE (hexforge_patch_fixture.exe) enumerates .pdata functions cleanly.
    {
        const std::wstring fixture = exeDir + L"hexforge_patch_fixture.exe";
        if (GetFileAttributesW(fixture.c_str()) != INVALID_FILE_ATTRIBUTES) {
            auto img = std::make_shared<hx::PeImageInfo>();
            std::string err;
            if (hx::load_pe_image(fixture, *img, &err)) {
                hx::Target t(hx::make_pe_target_ops(img));
                if (t.attach(hx::kPeStaticPid, err)) {
                    std::vector<hx::FunctionEntry> funcs;
                    check(hx::enumerate_pdata_functions(t, img->imageBase, img->sizeOfImage, funcs, &err) &&
                              !funcs.empty(),
                          "call_graph: real x64 PE enumerates .pdata functions (" +
                              std::to_string(funcs.size()) + " functions)");
                    t.detach();
                }
            }
        }
    }

    // 3. String XREFs (ADR-047): synthetic PE32+ with ASCII + UTF-16LE strings
    //    in .rdata and a RIP-relative LEA in .text inside a .pdata function.
    {
        std::vector<uint8_t> raw(0x1800, 0);
        IMAGE_DOS_HEADER dos{};
        dos.e_magic = IMAGE_DOS_SIGNATURE;
        dos.e_lfanew = 0x80;
        memcpy(raw.data(), &dos, sizeof(dos));

        const size_t ntOff = 0x80;
        DWORD sig = IMAGE_NT_SIGNATURE;
        memcpy(raw.data() + ntOff, &sig, 4);

        IMAGE_FILE_HEADER fh{};
        fh.Machine = IMAGE_FILE_MACHINE_AMD64;
        fh.NumberOfSections = 3;
        fh.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER64);
        fh.Characteristics = IMAGE_FILE_EXECUTABLE_IMAGE | IMAGE_FILE_LARGE_ADDRESS_AWARE;
        memcpy(raw.data() + ntOff + 4, &fh, sizeof(fh));

        IMAGE_OPTIONAL_HEADER64 opt{};
        opt.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
        opt.AddressOfEntryPoint = 0x1000;
        opt.ImageBase = 0x140000000ULL;
        opt.SectionAlignment = 0x1000;
        opt.FileAlignment = 0x200;
        opt.SizeOfImage = 0x4000;
        opt.SizeOfHeaders = 0x400;
        opt.NumberOfRvaAndSizes = IMAGE_NUMBEROF_DIRECTORY_ENTRIES;
        opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION].VirtualAddress = 0x3000;
        opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION].Size = sizeof(RUNTIME_FUNCTION);
        memcpy(raw.data() + ntOff + 4 + sizeof(fh), &opt, sizeof(opt));

        const size_t secOff = ntOff + 4 + sizeof(fh) + sizeof(opt);
        IMAGE_SECTION_HEADER secs[3]{};
        memcpy(secs[0].Name, ".text", 5);
        secs[0].Misc.VirtualSize = 0x200;
        secs[0].VirtualAddress = 0x1000;
        secs[0].SizeOfRawData = 0x200;
        secs[0].PointerToRawData = 0x400;
        secs[0].Characteristics = IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ;

        memcpy(secs[1].Name, ".rdata", 6);
        secs[1].Misc.VirtualSize = 0x200;
        secs[1].VirtualAddress = 0x2000;
        secs[1].SizeOfRawData = 0x200;
        secs[1].PointerToRawData = 0x600;
        secs[1].Characteristics = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ;

        memcpy(secs[2].Name, ".pdata", 6);
        secs[2].Misc.VirtualSize = 0x200;
        secs[2].VirtualAddress = 0x3000;
        secs[2].SizeOfRawData = 0x200;
        secs[2].PointerToRawData = 0x800;
        secs[2].Characteristics = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ;
        memcpy(raw.data() + secOff, secs, sizeof(secs));

        // .rdata strings:
        //   RVA 0x2010: ASCII "HexForgeSecret"
        //   RVA 0x2040: UTF-16LE L"AmmoCount"
        //   RVA 0x2080: ASCII "UnreferencedStr"
        const char* s1 = "HexForgeSecret";
        memcpy(raw.data() + 0x610, s1, strlen(s1) + 1);
        const wchar_t* s2 = L"AmmoCount";
        memcpy(raw.data() + 0x640, s2, (wcslen(s2) + 1) * sizeof(wchar_t));
        const char* s3 = "UnreferencedStr";
        memcpy(raw.data() + 0x680, s3, strlen(s3) + 1);

        // .text function at RVA 0x1000:
        //   0x1000: 48 8D 0D <disp32>   lea rcx, [rip + (0x2010 - 0x1007)]
        //   0x1007: 48 8D 15 <disp32>   lea rdx, [rip + (0x2040 - 0x100E)]
        //   0x100E: C3                  ret
        const int32_t d1 = 0x2010 - 0x1007;
        const int32_t d2 = 0x2040 - 0x100E;
        uint8_t* code = raw.data() + 0x400;
        code[0] = 0x48; code[1] = 0x8D; code[2] = 0x0D; memcpy(code + 3, &d1, 4);
        code[7] = 0x48; code[8] = 0x8D; code[9] = 0x15; memcpy(code + 10, &d2, 4);
        code[14] = 0xC3;

        RUNTIME_FUNCTION rf{0x1000, 0x1010, 0};
        memcpy(raw.data() + 0x800, &rf, sizeof(rf));

        auto img = std::make_shared<hx::PeImageInfo>();
        std::string err;
        check(hx::load_pe_image_bytes(raw, L"strxref.exe", *img, &err),
              "string_xref: synthetic PE32+ image loads cleanly");
        hx::Target t(hx::make_pe_target_ops(img));
        check(t.attach(hx::kPeStaticPid, err), "string_xref: Target attaches to synthetic PE");

        std::vector<hx::ModuleStringEntry> strings;
        check(hx::enumerate_module_strings(t, img->imageBase, img->sizeOfImage, strings, 4, 1024, &err),
              "string_xref: enumerate_module_strings succeeds (" + err + ")");
        bool sawAscii = false, sawUtf16 = false;
        for (const auto& s : strings) {
            if (!s.isUtf16 && s.rva == 0x2010 && s.text == "HexForgeSecret") sawAscii = true;
            if (s.isUtf16 && s.rva == 0x2040 && s.text == "AmmoCount") sawUtf16 = true;
        }
        check(sawAscii && sawUtf16, "string_xref: discovers both ASCII and UTF-16LE strings at exact RVAs");

        auto refs1 = hx::find_string_xrefs(t, img->imageBase, img->sizeOfImage, img->imageBase + 0x2010);
        check(refs1.size() == 1 && refs1[0].site == img->imageBase + 0x1000 &&
                  refs1[0].funcBegin == img->imageBase + 0x1000,
              "string_xref: finds exact RIP-relative LEA reference to ASCII string");

        auto refs2 = hx::find_string_xrefs(t, img->imageBase, img->sizeOfImage, img->imageBase + 0x2040);
        check(refs2.size() == 1 && refs2[0].site == img->imageBase + 0x1007 &&
                  refs2[0].funcBegin == img->imageBase + 0x1000,
              "string_xref: finds exact RIP-relative LEA reference to UTF-16LE string");

        auto refsNone = hx::find_string_xrefs(t, img->imageBase, img->sizeOfImage, img->imageBase + 0x2080);
        check(refsNone.empty(), "string_xref: unreferenced string returns zero references");
        t.detach();
    }

    // 4. Real Windows PE (notepad.exe) enumerates strings cleanly in Static PE mode.
    {
        const std::wstring notepad = L"C:\\Windows\\System32\\notepad.exe";
        if (GetFileAttributesW(notepad.c_str()) != INVALID_FILE_ATTRIBUTES) {
            auto img = std::make_shared<hx::PeImageInfo>();
            std::string err;
            if (hx::load_pe_image(notepad, *img, &err)) {
                hx::Target t(hx::make_pe_target_ops(img));
                if (t.attach(hx::kPeStaticPid, err)) {
                    std::vector<hx::ModuleStringEntry> strings;
                    const bool strOk = hx::enumerate_module_strings(t, img->imageBase, img->sizeOfImage, strings, 6, 4096, &err);
                    check(strOk && !strings.empty(),
                          "string_xref: real notepad.exe enumerates module strings in Static PE mode (" +
                              std::to_string(strings.size()) + " strings)");

                    // 5. PE Import Table (IAT) (ADR-048) on real notepad.exe in Static PE mode.
                    std::vector<hx::ImportEntry> imports;
                    const bool impOk = hx::enumerate_module_imports(t, img->imageBase, img->sizeOfImage, imports, 32768, &err);
                    bool sawKernel = false;
                    bool slotsInRange = !imports.empty();
                    for (const auto& imp : imports) {
                        if (_stricmp(imp.dll.c_str(), "KERNEL32.dll") == 0 ||
                            imp.dll.find("api-ms-win-core") != std::string::npos)
                            sawKernel = true;
                        if (imp.iatSlotAddr < img->imageBase ||
                            imp.iatSlotAddr >= img->imageBase + img->sizeOfImage || imp.function.empty())
                            slotsInRange = false;
                    }
                    check(impOk && !imports.empty() && sawKernel && slotsInRange,
                          "iat: notepad.exe enumerates PE import table with valid IAT slots (" +
                              std::to_string(imports.size()) + " imports)");

                    // 6. FF 15 / FF 25 indirect-call XREFs (ADR-049) on real notepad.exe.
                    size_t totalIndirectFound = 0;
                    std::vector<hx::FunctionEntry> npFuncs;
                    hx::enumerate_pdata_functions(t, img->imageBase, img->sizeOfImage, npFuncs);
                    for (size_t k = 0; k < imports.size() && k < 25 && totalIndirectFound == 0; ++k) {
                        auto callers = hx::find_indirect_callers(t, img->imageBase, img->sizeOfImage,
                                                                 imports[k].iatSlotAddr, &npFuncs, 16);
                        totalIndirectFound += callers.size();
                    }
                    check(totalIndirectFound > 0,
                          "ff15: notepad.exe resolves real FF 15 / FF 25 IAT callers in Static PE mode (" +
                              std::to_string(totalIndirectFound) + " found)");
                    t.detach();
                }
            }
        }
    }

    // 7. FF 15 synthetic false-positive trap test (mov eax, 0x000015FF must be ignored).
    {
        std::vector<uint8_t> raw(0x1800, 0);
        IMAGE_DOS_HEADER dos{};
        dos.e_magic = IMAGE_DOS_SIGNATURE;
        dos.e_lfanew = 0x80;
        memcpy(raw.data(), &dos, sizeof(dos));
        const size_t ntOff = 0x80;
        DWORD sig = IMAGE_NT_SIGNATURE;
        memcpy(raw.data() + ntOff, &sig, 4);
        IMAGE_FILE_HEADER fh{};
        fh.Machine = IMAGE_FILE_MACHINE_AMD64;
        fh.NumberOfSections = 3;
        fh.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER64);
        fh.Characteristics = IMAGE_FILE_EXECUTABLE_IMAGE | IMAGE_FILE_LARGE_ADDRESS_AWARE;
        memcpy(raw.data() + ntOff + 4, &fh, sizeof(fh));
        IMAGE_OPTIONAL_HEADER64 opt{};
        opt.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
        opt.AddressOfEntryPoint = 0x1000;
        opt.ImageBase = 0x140000000ULL;
        opt.SectionAlignment = 0x1000;
        opt.FileAlignment = 0x200;
        opt.SizeOfImage = 0x4000;
        opt.SizeOfHeaders = 0x400;
        opt.NumberOfRvaAndSizes = IMAGE_NUMBEROF_DIRECTORY_ENTRIES;
        opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION].VirtualAddress = 0x3000;
        opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION].Size = sizeof(RUNTIME_FUNCTION);
        memcpy(raw.data() + ntOff + 4 + sizeof(fh), &opt, sizeof(opt));

        const size_t secOff = ntOff + 4 + sizeof(fh) + sizeof(opt);
        IMAGE_SECTION_HEADER secs[3]{};
        memcpy(secs[0].Name, ".text", 5);
        secs[0].Misc.VirtualSize = 0x200; secs[0].VirtualAddress = 0x1000;
        secs[0].SizeOfRawData = 0x200; secs[0].PointerToRawData = 0x400;
        secs[0].Characteristics = IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ;
        memcpy(secs[1].Name, ".rdata", 6);
        secs[1].Misc.VirtualSize = 0x200; secs[1].VirtualAddress = 0x2000;
        secs[1].SizeOfRawData = 0x200; secs[1].PointerToRawData = 0x600;
        secs[1].Characteristics = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ;
        memcpy(secs[2].Name, ".pdata", 6);
        secs[2].Misc.VirtualSize = 0x200; secs[2].VirtualAddress = 0x3000;
        secs[2].SizeOfRawData = 0x200; secs[2].PointerToRawData = 0x800;
        secs[2].Characteristics = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ;
        memcpy(raw.data() + secOff, secs, sizeof(secs));

        // IAT slot at RVA 0x2008.
        // 0x1000: B8 FF 15 00 00   mov eax, 0x000015FF  (false-positive trap)
        // 0x1005: FF 15 <disp32>   call qword ptr [rip + (0x2008 - 0x100B)]
        // 0x100B: FF 25 <disp32>   jmp  qword ptr [rip + (0x2008 - 0x1011)]
        // 0x1011: C3               ret
        uint8_t* code = raw.data() + 0x400;
        code[0] = 0xB8; code[1] = 0xFF; code[2] = 0x15; code[3] = 0x00; code[4] = 0x00;
        const int32_t dCall = 0x2008 - 0x100B;
        const int32_t dJmp  = 0x2008 - 0x1011;
        code[5] = 0xFF; code[6] = 0x15; memcpy(code + 7, &dCall, 4);
        code[11] = 0xFF; code[12] = 0x25; memcpy(code + 13, &dJmp, 4);
        code[17] = 0xC3;

        RUNTIME_FUNCTION rf{0x1000, 0x1012, 0};
        memcpy(raw.data() + 0x800, &rf, sizeof(rf));

        auto img = std::make_shared<hx::PeImageInfo>();
        std::string err;
        if (hx::load_pe_image_bytes(raw, L"ff15.exe", *img, &err)) {
            hx::Target t(hx::make_pe_target_ops(img));
            if (t.attach(hx::kPeStaticPid, err)) {
                auto refs = hx::find_indirect_callers(t, img->imageBase, img->sizeOfImage, img->imageBase + 0x2008);
                check(refs.size() == 2 && refs[0].site == img->imageBase + 0x1005 &&
                          refs[1].site == img->imageBase + 0x100B,
                      "ff15: resolves exact FF 15 call and FF 25 jmp callers while ignoring immediate trap");
                t.detach();
            }
        }
    }
}
