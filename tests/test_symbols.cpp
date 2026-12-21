// test_symbols.cpp — Local PDB symbol loading tests via dbghelp (ADR-040).
#include "test_trainer.hpp"
#include "../tool/pe_target.hpp"
#include "../tool/symbol_store.hpp"

#include <windows.h>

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
}
