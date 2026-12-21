// test_symbols.cpp — Local PDB symbol loading tests via dbghelp (ADR-040).
#include "test_trainer.hpp"
#include "../tool/pe_target.hpp"
#include "../tool/symbol_store.hpp"

#include <windows.h>

#include <fstream>
#include <functional>
#include <string>

void test_symbols(const std::wstring& exeDir, const std::function<void(bool, const std::string&)>& check) {
    hx::SymbolStore store;
    std::string err;

    // 1. Missing and corrupt PDBs are refused cleanly.
    check(!store.load_pdb(exeDir + L"does_not_exist_12345.pdb", 0x140000000ULL, 0x100000, &err) && !err.empty(),
          "symbols: missing PDB file is refused with a clear reason");
    check(!store.load_pdb(exeDir + L"hexforge_patch_fixture.exe", 0x140000000ULL, 0x100000, &err) &&
              err.find("MSF") != std::string::npos,
          "symbols: non-PDB / corrupt file is refused by MSF header validation");
    check(!store.load_pdb(exeDir + L"hexforge_patch_fixture.pdb", 0, 0x100000, &err) && !err.empty(),
          "symbols: zero BaseOfDll is refused");

    // 2. Load real local PDB (hexforge_patch_fixture.pdb built by Debug/RelWithDebInfo)
    //    at its Static PE ImageBase + SizeOfImage and resolve entry point symbol.
    const std::wstring fixtureExe = exeDir + L"hexforge_patch_fixture.exe";
    const std::wstring fixturePdb = exeDir + L"hexforge_patch_fixture.pdb";
    if (GetFileAttributesW(fixturePdb.c_str()) != INVALID_FILE_ATTRIBUTES &&
        GetFileAttributesW(fixtureExe.c_str()) != INVALID_FILE_ATTRIBUTES) {
        hx::PeImageInfo pe;
        check(hx::load_pe_image(fixtureExe, pe, &err),
              "symbols: fixture PE loads for Static-PE PDB resolution");

        std::wstring autoPdb;
        const bool autoOk = store.load_module_auto(fixtureExe, pe.imageBase, pe.sizeOfImage, &autoPdb, &err);
        check(autoOk && !autoPdb.empty() && store.has_loaded(),
              "symbols: load_module_auto discovers and loads local fixture PDB (" + err + ")");

        hx::SymbolResult sym;
        const uintptr_t ep = pe.imageBase + pe.entryPointRva;
        const bool resolved = store.resolve(ep, sym);
        check(resolved && sym.found && !sym.name.empty() && !sym.formatted.empty(),
              "symbols: SymFromAddrW resolves entry point symbol in Static PE mode (" + sym.formatted + ")");

        // Cached second lookup returns identical result.
        hx::SymbolResult sym2;
        check(store.resolve(ep, sym2) && sym2.formatted == sym.formatted,
              "symbols: cached symbol lookup matches initial resolution");

        // Unmapped address outside loaded module returns false cleanly.
        hx::SymbolResult miss;
        check(!store.resolve(0x1000ULL, miss) && !miss.found,
              "symbols: address outside loaded module range returns unresolved cleanly");

        store.clear();
        check(!store.has_loaded() && !store.resolve(ep, miss),
              "symbols: clear() unloads PDB symbols and clears cache");

        // BUG F6 regression: loading a wrong-module PDB against notepad.exe must
        // refuse fail-closed with GUID/age mismatch and leave nothing loaded.
        const std::wstring notepad = L"C:\\Windows\\System32\\notepad.exe";
        if (GetFileAttributesW(notepad.c_str()) != INVALID_FILE_ATTRIBUTES) {
            std::string mismatchErr;
            check(!store.load_pdb(fixturePdb, 0x140000000ULL, 0x100000, &mismatchErr, notepad) &&
                      mismatchErr.find("GUID/age mismatch") != std::string::npos &&
                      !store.has_loaded(),
                  "symbols(F6): wrong-module PDB is refused with GUID/age mismatch and unloaded");
        }
    } else {
        check(true, "symbols: fixture PDB absent in this build config (validation tests still ran)");
    }

    // 3. External symbol import (ADR-050): MSVC .map, Ghidra JSON, and Il2CppDumper script.json.
    {
        wchar_t tempDir[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tempDir);
        const std::wstring baseTmp = std::wstring(tempDir) + L"hx-extsym-" + std::to_wstring(GetCurrentProcessId());
        const uintptr_t modBase = 0x140000000ULL;
        const uint32_t modSize = 0x100000;

        // 3a. MSVC linker .map file
        const std::wstring mapPath = baseTmp + L".map";
        {
            std::ofstream ofs(mapPath);
            ofs << " Preferred load address is 0000000140000000\n\n";
            ofs << "  Address         Publics by Value              Rva+Base               Lib:Object\n\n";
            ofs << " 0001:00000100       Player_Update              0000000140001100 f   game.obj\n";
            ofs << " 0001:00000240       Ammo_Decrement             0000000140001240 f   game.obj\n";
        }
        size_t mapCount = 0;
        std::string mapErr;
        hx::SymbolStore extStore;
        check(extStore.load_external_symbols(mapPath, modBase, modSize, &mapCount, &mapErr) &&
                  mapCount == 2 && extStore.has_loaded(),
              "symbols(ADR-050): MSVC .map file imports symbols cleanly");
        check(extStore.format(modBase + 0x1100) == "Player_Update" &&
                  extStore.format(modBase + 0x1110) == "Player_Update+0x10" &&
                  extStore.format(modBase + 0x1240) == "Ammo_Decrement",
              "symbols(ADR-050): .map symbols resolve exact and +0xDisp addresses");
        DeleteFileW(mapPath.c_str());

        // 3b. Ghidra / generic JSON symbol export
        const std::wstring ghidraJson = baseTmp + L"-ghidra.json";
        {
            std::ofstream ofs(ghidraJson);
            ofs << "[{\"name\":\"DecryptPacket\",\"rva\":\"0x2400\"},{\"name\":\"VerifyLicense\",\"address\":\"0x140002800\"}]\n";
        }
        size_t gjCount = 0;
        check(extStore.load_external_symbols(ghidraJson, modBase, modSize, &gjCount, &mapErr) &&
                  gjCount == 2 &&
                  extStore.format(modBase + 0x2400) == "DecryptPacket" &&
                  extStore.format(modBase + 0x2408) == "DecryptPacket+0x8" &&
                  extStore.format(modBase + 0x2800) == "VerifyLicense",
              "symbols(ADR-050): Ghidra JSON symbol export resolves RVA and VA entries");
        DeleteFileW(ghidraJson.c_str());

        // 3c. Il2CppDumper script.json format
        const std::wstring il2cppJson = baseTmp + L"-script.json";
        {
            std::ofstream ofs(il2cppJson);
            ofs << "{\"ScriptMethod\":[{\"Address\":16384,\"Name\":\"Weapon$$Fire\",\"Signature\":\"void()\"}]}\n";
        }
        size_t ilCount = 0;
        check(extStore.load_external_symbols(il2cppJson, modBase, modSize, &ilCount, &mapErr) &&
                  ilCount == 1 && extStore.format(modBase + 0x4000) == "Weapon$$Fire",
              "symbols(ADR-050): Il2CppDumper script.json resolves ScriptMethod RVA symbols");
        DeleteFileW(il2cppJson.c_str());

        // 3d. Malformed JSON refused cleanly
        const std::wstring badJson = baseTmp + L"-bad.json";
        {
            std::ofstream ofs(badJson);
            ofs << "not json at all";
        }
        std::string badErr;
        check(!extStore.load_json_symbols(badJson, modBase, modSize, nullptr, &badErr) && !badErr.empty(),
              "symbols(ADR-050): malformed JSON symbol file is refused fail-closed");
        DeleteFileW(badJson.c_str());
    }
}
