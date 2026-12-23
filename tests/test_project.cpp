// test_project.cpp — .hxproj session workspace regression tests (ADR-051).
#include "test_trainer.hpp"
#include "../tool/project.hpp"

#include <cstring>
#include <functional>
#include <string>
#include <vector>

void test_project(const std::function<void(bool, const std::string&)>& check) {
    // 1. Round-trip with references, inline editors, watches, note, theme.
    {
        hx::ProjectDoc doc;
        doc.target.exeName = "re3.exe [PE]"; // canonical_exe_name must strip " [PE]"
        doc.target.fullPath = "C:\\Games\\RE3\\re3.exe";
        doc.target.timeDateStamp = 0x643E1A2Bu;
        doc.target.sizeOfImage = 0x09400000u;
        doc.target.checkSum = 0x00123456u;
        doc.target.exeHash = 0x1122334455667788ULL;
        doc.xrefFile = "re3.hxx";
        doc.structFile = "player.hxs";
        doc.structLib = {"weapon.hxs", "enemy.hxs"};
        doc.trainerFile = "re3.hexforge";
        doc.snapshots = {"snap-a", "snap-b"};
        doc.traceFiles = {"traces\\ammo.json"};
        doc.symbolFiles = {"re3.map"};
        doc.disasmLocation = "re3.exe+0xCD41E1";
        doc.watches.push_back({"re3.exe", 0x2B1FA6C, 0, 2, "ammo_ptr", false});
        doc.watches.push_back({"", 0, 0x1F7B078E7A0ULL, 2, "heap_ammo", true});
        doc.autoAsmName = "InfiniteAmmo";
        doc.autoAsmCode = "[ENABLE]\nnop\n[DISABLE]\n";
        doc.luaCode = "umf.log(\"hello\\tworld\")\n";
        doc.note = "Line 1\nLine 2 \\ slash";
        doc.theme = hx::ThemeId::CobaltNavy;
        doc.hasTheme = true;

        std::string err;
        std::string text = hx::serialize_project(doc, &err);
        check(!text.empty() && text.find('\r') == std::string::npos &&
                  text.find("TARGET_EXE=re3.exe\n") != std::string::npos,
              "project: serialize_project produces LF-only HXPROJ1 and strips [PE] suffix");

        hx::ProjectDoc parsed;
        check(hx::parse_project(text, parsed, &err),
              "project: parse_project round-trips valid manifest (" + err + ")");
        check(parsed.target.exeName == "re3.exe" &&
                  parsed.target.timeDateStamp == 0x643E1A2Bu &&
                  parsed.target.exeHash == 0x1122334455667788ULL &&
                  parsed.xrefFile == "re3.hxx" &&
                  parsed.structFile == "player.hxs" &&
                  parsed.structLib.size() == 2 &&
                  parsed.trainerFile == "re3.hexforge" &&
                  parsed.disasmLocation == "re3.exe+0xCD41E1" &&
                  parsed.watches.size() == 2 &&
                  !parsed.watches[0].stale && parsed.watches[0].rva == 0x2B1FA6C &&
                  parsed.watches[1].stale && parsed.watches[1].staleAbsAddr == 0x1F7B078E7A0ULL &&
                  parsed.autoAsmCode == doc.autoAsmCode &&
                  parsed.luaCode == doc.luaCode &&
                  parsed.note == doc.note &&
                  parsed.hasTheme && parsed.theme == hx::ThemeId::CobaltNavy,
              "project: all fields, escaped buffers, watches, and theme round-trip losslessly");
    }

    // 2. Fail-closed parsing: malformed header, unknown key, NUL byte, truncated escape, oversize.
    {
        hx::ProjectDoc sentinel;
        sentinel.target.exeName = "untouched.exe";
        std::string err;

        check(!hx::parse_project("NOT_HXPROJ\nTARGET_EXE=a.exe\n", sentinel, &err) &&
                  sentinel.target.exeName == "untouched.exe",
              "project: bad header is refused and leaves destination untouched");

        check(!hx::parse_project("HXPROJ1\nUNKNOWN_KEY=123\n", sentinel, &err) &&
                  sentinel.target.exeName == "untouched.exe",
              "project: unknown key is refused atomically");

        std::string withNul = "HXPROJ1\nTARGET_EXE=a.exe\n";
        withNul.push_back('\0');
        check(!hx::parse_project(withNul, sentinel, &err),
              "project: embedded NUL byte is refused");

        check(!hx::parse_project("HXPROJ1\nNOTE=abc\\", sentinel, &err),
              "project: truncated escape sequence is refused");

        std::string huge = "HXPROJ1\nNOTE=" + std::string(hx::kMaxProjectFileBytes + 16, 'A') + "\n";
        check(!hx::parse_project(huge, sentinel, &err),
              "project: manifest exceeding 1 MiB cap is refused");
    }

    // 3. Hard freeze/runtime sanitization (never auto-enable on load).
    {
        std::vector<hx::Cheat> cheats(2);
        cheats[0].kind = 0; cheats[0].freeze = true; cheats[0].rtApplied = true;
        cheats[1].kind = 5; cheats[1].rtLuaOn = true; cheats[1].rtLuaPending = true;
        std::vector<hx::Cheat> watches(1);
        watches[0].freeze = true;

        hx::sanitize_project_cheats(cheats, watches);
        check(!cheats[0].freeze && !cheats[0].rtApplied &&
                  !cheats[1].rtLuaOn && !cheats[1].rtLuaPending &&
                  !watches[0].freeze,
              "project: sanitize_project_cheats forces all cheat and watch freeze/runtime flags OFF");
    }

    // 4. Target build mismatch detection (notice only) + relative path resolution.
    {
        hx::ProjectIdentity a{"re3.exe", "C:\\Games\\re3.exe", 0x1111, 0x20000, 0x3333, 0xAAAA};
        hx::ProjectIdentity b{"re3.exe", "C:\\Games\\re3.exe", 0x2222, 0x20000, 0x3333, 0xBBBB};
        std::string notice;
        check(hx::project_build_matches(a, a, &notice) && notice.empty(),
              "project: identical target identity produces no mismatch notice");
        check(!hx::project_build_matches(a, b, &notice) &&
                  notice.find("timestamp") != std::string::npos &&
                  notice.find("hash") != std::string::npos,
              "project: changed build stamp/hash produces descriptive stale notice");

        check(hx::make_project_rel_path(L"C:\\Work\\RE3\\", L"C:\\Work\\RE3\\re3.hxx") == L"re3.hxx" &&
                  hx::resolve_project_ref_path(L"C:\\Work\\RE3\\", L"re3.hxx") == L"C:\\Work\\RE3\\re3.hxx",
              "project: relative reference paths resolve cleanly against project directory");
    }
}
