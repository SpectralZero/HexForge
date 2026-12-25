#include "test_trainer.hpp"
#include "test_backend.hpp"
#include "test_debug_controller.hpp"
#include "test_debugger_native.hpp"
#include "../tool/trainer.hpp"
#include "../tool/update_check.hpp"
#include "../tool/aob_migrator.hpp"
#include "../tool/region_timeline.hpp"
#include "../tool/entity_split.hpp"

void test_embedded_runtime(const std::function<void(bool, const std::string&)>& check);

#include <array>
#include <cstring>
#include <limits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <tuple>

void test_trainer(hx::Target& target, const std::wstring& directory,
                  const std::function<void(bool, const std::string&)>& check) {
    using hx::ScanType;
    const std::wstring stem = directory + L"hexforge-data-selftest-" + std::to_wstring(GetCurrentProcessId());
    const std::wstring file = stem + L".bin", runner = stem + L"-runner.bin", output = stem + L"-export.bin";
    std::string error;

    uint64_t u = 19;
    int64_t i = 19;
    check(hx::parse_uint64("FFFFFFFFFFFFFFFF", 16, u) && u == UINT64_MAX,
          "data: unsigned hex preserves all 64 bits");
    check(hx::parse_int64("-0x8000000000000000", 16, i) && i == INT64_MIN,
          "data: signed hexadecimal minimum is exact");
    check(hx::parse_int64(" +00019 ", 10, i) && i == 19, "data: signed decimal tokens retain legacy whitespace/plus");
    for (const auto* text : {"", "-1", "18446744073709551616", "12junk", "+ 1", "++1"}) {
        u = 19;
        check(!hx::parse_uint64(text, 10, u) && u == 19, "data: invalid unsigned token leaves output unchanged");
    }
    for (const auto* text : {"", "9223372036854775808", "-9223372036854775809", "--1", "+ 1", "1.0"}) {
        i = 19;
        check(!hx::parse_int64(text, 10, i) && i == 19, "data: invalid signed token leaves output unchanged");
    }

    auto scalar = [&](ScanType type, const std::string& text, auto expected) {
        std::array<uint8_t, 16> bytes;
        bytes.fill(0xA5);
        size_t size = hx::type_size(type);
        bool ok = hx::parse_typed_value(type, text, bytes.data(), &error);
        bool tail = true;
        for (size_t k = size; k < bytes.size(); ++k) tail = tail && bytes[k] == 0xA5;
        check(ok && memcmp(bytes.data(), &expected, sizeof(expected)) == 0 && tail && error.empty(),
              "data: exact scalar parse " + text);
    };
    scalar(ScanType::I8, "127", int8_t{127});
    scalar(ScanType::I8, "-128", int8_t{-128});
    scalar(ScanType::I16, "32767", int16_t{32767});
    scalar(ScanType::I16, "-32768", int16_t{-32768});
    scalar(ScanType::I32, "2147483647", INT32_MAX);
    scalar(ScanType::I32, "-2147483648", INT32_MIN);
    scalar(ScanType::I64, "9223372036854775806", INT64_MAX - 1);
    scalar(ScanType::I64, "-9223372036854775808", INT64_MIN);
    scalar(ScanType::I64, "-0x8000000000000000", INT64_MIN);
    scalar(ScanType::I32, "00019", int32_t{19});
    scalar(ScanType::F32, "1.5", 1.5f);
    scalar(ScanType::F32, "-0", -0.0f);
    scalar(ScanType::F64, "-2.5", -2.5);
    scalar(ScanType::F64, "+0x1.8p+1", 3.0);
    const std::pair<ScanType, const char*> badScalars[] = {
        {ScanType::I8, "128"}, {ScanType::I8, "-129"}, {ScanType::I16, "32768"},
        {ScanType::I16, "-32769"}, {ScanType::I32, "2147483648"}, {ScanType::I32, "-2147483649"},
        {ScanType::I64, "9223372036854775808"}, {ScanType::I64, "-9223372036854775809"},
        {ScanType::I64, "10junk"}, {ScanType::I64, "1.5"}, {ScanType::I64, "--1"},
        {ScanType::F32, "nan"}, {ScanType::F32, "inf"}, {ScanType::F32, "1e100"},
        {ScanType::F64, "-infinity"}, {ScanType::F64, "1e5000"}, {ScanType::F64, "1e-5000"},
        {ScanType::F64, "1.5junk"}, {ScanType::F64, "1,5"}, {ScanType::F64, ""},
        {ScanType::F32, "0x-1"}, {ScanType::F32, "-0x-1"},
        {ScanType::F64, "0x-1"}, {ScanType::F64, "-0x-1"},
        {static_cast<ScanType>(99), "1"}
    };
    for (const auto& [type, text] : badScalars) {
        std::array<uint8_t, 8> bytes;
        bytes.fill(0xA5);
        auto before = bytes;
        check(!hx::parse_typed_value(type, text, bytes.data(), &error) && bytes == before && !error.empty(),
              "data: invalid scalar refuses partial output");
    }
    alignas(16) int64_t exact = 19;
    check(hx::write_typed(target, (uintptr_t)&exact, ScanType::I64, "9223372036854775806", &error) && exact == INT64_MAX - 1,
          "data: direct typed Set writes exact int64, never double");
    check(!hx::write_typed(target, (uintptr_t)&exact, ScanType::I64, "9223372036854775808", &error) && exact == INT64_MAX - 1,
          "data: invalid direct typed Set leaves target bytes unchanged");
    check(!hx::write_typed(target, UINTPTR_MAX - 1, ScanType::I64, "1", &error), "data: typed write span cannot wrap");
    alignas(16) float f = std::nextafter(1.0f, 2.0f), fcopy = 0;
    alignas(16) double d = std::nextafter(1.0, 2.0), dcopy = 0;
    auto ft = hx::fmt_value_at(target, (uintptr_t)&f, ScanType::F32);
    auto dt = hx::fmt_value_at(target, (uintptr_t)&d, ScanType::F64);
    check(hx::parse_typed_value(ScanType::F32, ft, &fcopy) && memcmp(&f, &fcopy, sizeof(f)) == 0,
          "data: float formatter round-trips exact editable bits");
    check(hx::parse_typed_value(ScanType::F64, dt, &dcopy) && memcmp(&d, &dcopy, sizeof(d)) == 0,
          "data: double formatter round-trips exact editable bits");

    hx::TrainerDoc sentinel;
    sentinel.title = "keep title"; sentinel.target = "keep.exe"; sentinel.author = "keep author";
    sentinel.image = {0, 1, 0xFF};
    hx::Cheat owned;
    owned.kind = 2; owned.script = "[ENABLE]\n"; owned.rtApplied = true;
    owned.rtScript.pid = target.pid(); owned.rtScript.allocs = {{0x10000, 1, 4096}};
    sentinel.cheats.push_back(owned);
    auto same = [&](const hx::TrainerDoc& actual) {
        return actual.title == sentinel.title && actual.target == sentinel.target && actual.author == sentinel.author &&
               actual.image == sentinel.image && actual.cheats.size() == 1 && actual.cheats[0].rtApplied &&
               actual.cheats[0].rtScript.pid == sentinel.cheats[0].rtScript.pid &&
               actual.cheats[0].rtScript.allocs.size() == 1 && actual.cheats[0].rtScript.allocs[0].addr == 0x10000;
    };
    const std::string row = "good|10000|2|7|0|0|0||0|0|\n";
    auto rejected = [&](const std::string& text, const std::string& what) {
        auto result = sentinel;
        check(!hx::parse_trainer(text, result, &error) && !error.empty() && same(result), what);
    };
    const char* malformed[] = {
        "bad", "bad|10junk|2|7|0|0", "bad|10000|6|7|0|0", "bad|10000|junk|7|0|0",
        "bad|10000|2|7|2|0", "bad|10000|2|7|0|256", "bad|10000|2|7|0|0|2",
        "bad|10000|2|7|0|0|0||3", "bad|10000|2|7|0|0|0||0|4",
        "bad|10000|2|7|0|0|0||0|0||\nHEXFORGE1",
        "bad|10000|2|7|0|0|0||0|0||unused|0|0", "bad|10000|2|7|0|0|0||0|0||||||"
    };
    for (const auto* bad : malformed) rejected("HEXFORGE1\n#TITLE=changed\n" + row + bad + "\n",
                                              "data: malformed trailing row preserves the whole prior document");
    rejected("", "data: empty trainer text does not replace prior state");
    rejected("HEXFORGE1\nHEXFORGE1\n", "data: repeated trainer header is refused");
    rejected("HEXFORGE1\n#TITLE=" + std::string(hx::kMaxTrainerMetadata + 1, 'x'), "data: metadata budget is enforced");
    rejected("HEXFORGE1\n" + std::string(48, 'x') + "|10000|2|7|0|0\n", "data: trainer label cannot truncate");
    rejected("HEXFORGE1\ngood|10000|2|" + std::string(32, '1') + "|0|0\n", "data: trainer value cannot truncate");
    std::string nul = "HEXFORGE1\n" + row;
    nul.push_back('\0'); nul += "bad\n";
    rejected(nul, "data: embedded trainer NUL cannot hide trailing text");

    hx::TrainerDoc parsed;
    check(hx::parse_trainer("legacy|10000|2|7|0|0\r\n", parsed) && parsed.cheats.size() == 1 &&
          parsed.cheats[0].mode == 0 && parsed.cheats[0].freezeMode == 0 && parsed.cheats[0].kind == 0,
          "data: headerless six-field legacy rows retain trailing defaults");
    check(hx::parse_trainer("HEXFORGE1\nlegacy|10000|2|7|0|0|||\n", parsed) && parsed.cheats.size() == 1 &&
          parsed.cheats[0].mode == 0 && parsed.cheats[0].freezeMode == 0,
          "data: empty optional legacy fields retain defaults");
    check(hx::parse_trainer("HEXFORGE1\n", parsed) && parsed.cheats.empty(), "data: header-only trainer is an explicit empty document");
    check(hx::parse_trainer("HEXFORGE1\n#TITLE=" + std::string(hx::kMaxTrainerMetadata, 'x'), parsed) &&
          parsed.title.size() == hx::kMaxTrainerMetadata, "data: shared metadata boundary is not narrowed to GUI buffers");
    std::string many = "HEXFORGE1\n";
    for (size_t n = 0; n < hx::kMaxTrainerEntries; ++n) many += row;
    check(hx::parse_trainer(many, parsed) && parsed.cheats.size() == hx::kMaxTrainerEntries,
          "data: exact trainer-entry budget succeeds");
    rejected(many + row, "data: entry budget plus one never publishes a prefix");
    many.clear(); parsed = {};
    std::string boundary = "HEXFORGE1\n#";
    boundary.resize(hx::kMaxTrainerText, 'x');
    check(hx::parse_trainer(boundary, parsed) && parsed.cheats.empty(), "data: exact trainer text budget succeeds");
    rejected(boundary + 'x', "data: trainer text budget plus one preserves prior state");
    boundary.clear();

    hx::TrainerDoc roundtrip;
    roundtrip.title = "round trip"; roundtrip.target = "game.exe";
    hx::Cheat script;
    script.kind = 2; script.freeze = true; script.script = "[ENABLE]\r\n// pipes | and \\unknown\n";
    memset(script.label, 'x', sizeof(script.label) - 1); script.label[sizeof(script.label) - 1] = 0;
    memset(script.note, 'x', sizeof(script.note) - 1); script.note[sizeof(script.note) - 1] = 0;
    roundtrip.cheats.push_back(script);
    auto text = hx::serialize_trainer(roundtrip);
    check(!text.empty() && hx::parse_trainer(text, parsed) && parsed.cheats.size() == 1 && !parsed.cheats[0].freeze &&
          std::string(parsed.cheats[0].label).size() == 47 && std::string(parsed.cheats[0].note).size() == 127 &&
          parsed.cheats[0].script == "[ENABLE]\n// pipes | and \\unknown\n",
          "data: script escapes, CRLF normalization, exact fixed fields and disarmed load remain compatible");
    roundtrip.cheats[0].script.assign(hx::kMaxAsmSource, 'x');
    text = hx::serialize_trainer(roundtrip);
    check(!text.empty() && hx::parse_trainer(text, parsed) && parsed.cheats.size() == 1 &&
          parsed.cheats[0].script.size() == hx::kMaxAsmSource, "data: shared one-MiB scripts remain lossless in trainer data");
    roundtrip.cheats[0].script += 'x';
    check(hx::serialize_trainer(roundtrip).empty(), "data: oversized script cannot be serialized as a shorter prefix");
    roundtrip.cheats[0].script = "valid";

    // The exported palette travels in the document; an older document without
    // #THEME (or with an unknown/removed slug) falls back to Obsidian.
    roundtrip.theme = hx::ThemeId::Dracula;
    text = hx::serialize_trainer(roundtrip);
    check(!text.empty() && text.find("#THEME=dracula\n") != std::string::npos &&
          hx::parse_trainer(text, parsed) && parsed.theme == hx::ThemeId::Dracula,
          "data: the selected theme is embedded in the trainer document and reloads");
    {
        const hx::ThemeId allThemes[] = {
            hx::ThemeId::Obsidian, hx::ThemeId::Dracula, hx::ThemeId::CatppuccinMocha,
            hx::ThemeId::OneDarkPro, hx::ThemeId::MidnightDisasm, hx::ThemeId::PhosphorDark,
            hx::ThemeId::CobaltNavy, hx::ThemeId::Nord, hx::ThemeId::MonokaiPro,
        };
        bool allRoundTrip = true;
        for (hx::ThemeId tid : allThemes) {
            if (hx::theme_from_slug(hx::theme_slug(tid)) != tid) allRoundTrip = false;
        }
        check(allRoundTrip, "data: every curated RE theme slug round-trips cleanly");

        hx::TrainerDoc legacy;
        check(hx::parse_trainer("HEXFORGE1\n", legacy) && legacy.theme == hx::ThemeId::Obsidian,
              "data: a trainer without #THEME defaults to Obsidian");
        check(hx::parse_trainer("HEXFORGE1\n#THEME=unknown\n", legacy) && legacy.theme == hx::ThemeId::Obsidian,
              "data: an unknown theme slug falls back to Obsidian");
        check(hx::parse_trainer("HEXFORGE1\n#THEME=gruvbox-dark\n", legacy) && legacy.theme == hx::ThemeId::Obsidian &&
              hx::parse_trainer("HEXFORGE1\n#THEME=tokyo-night\n", legacy) && legacy.theme == hx::ThemeId::Obsidian,
              "data: removed theme slugs fall back safely to Obsidian");
    }

    // Kind 4 (raw detour): code + location pattern + acknowledgement + module
    // survive a save/load round trip, and a row missing its acknowledgement flag
    // defaults to NOT acknowledged.
    {
        hx::TrainerDoc raw;
        raw.title = "raw"; raw.target = "re3.exe";
        hx::Cheat detour;
        detour.kind = 4;
        detour.advanced = true;
        strcpy_s(detour.label, "infinite ammo");
        strcpy_s(detour.aob, "89 41 20 48 8B 7C 24 40");
        strcpy_s(detour.module, "re3.exe");
        detour.script = "mov dword ptr [rcx+0x20], 999";
        raw.cheats.push_back(detour);
        auto rawText = hx::serialize_trainer(raw);
        check(!rawText.empty() && hx::parse_trainer(rawText, parsed) && parsed.cheats.size() == 1 &&
              parsed.cheats[0].kind == 4 && parsed.cheats[0].advanced &&
              std::string(parsed.cheats[0].aob) == "89 41 20 48 8B 7C 24 40" &&
              std::string(parsed.cheats[0].module) == "re3.exe" &&
              parsed.cheats[0].script == "mov dword ptr [rcx+0x20], 999" && !parsed.cheats[0].freeze,
              "data: a raw detour serialises and reloads with code, pattern, module and acknowledgement");

        // Without the acknowledgement the row must reload as unacknowledged.
        raw.cheats[0].advanced = false;
        auto unackText = hx::serialize_trainer(raw);
        check(hx::parse_trainer(unackText, parsed) && parsed.cheats.size() == 1 && !parsed.cheats[0].advanced,
              "data: an unacknowledged raw detour reloads as unacknowledged");

        // A raw detour with no code or no pattern is refused outright.
        raw.cheats[0].advanced = true;
        raw.cheats[0].script.clear();
        check(hx::serialize_trainer(raw).empty(), "data: a raw detour with no code cannot be serialised");
        raw.cheats[0].script = "mov eax, 1";
        raw.cheats[0].aob[0] = '\0';
        check(hx::serialize_trainer(raw).empty(), "data: a raw detour with no location pattern cannot be serialised");
    }

    // Kind 5 (Lua script): enable + disable chunks round-trip, load DISARMED so
    // opening a file can never run a script, and an enable-less row is refused.
    {
        hx::TrainerDoc lua;
        lua.title = "lua"; lua.target = "re3.exe";
        hx::Cheat c5;
        c5.kind = 5;
        strcpy_s(c5.label, "ammo lua");
        c5.script = "ammo_id = umf.on_frame(function() end)\n";
        c5.scriptOff = "umf.off_frame(ammo_id)\n";
        c5.freeze = true;                 // must not survive a reload
        lua.cheats.push_back(c5);
        auto luaText = hx::serialize_trainer(lua);
        check(!luaText.empty() && hx::parse_trainer(luaText, parsed) && parsed.cheats.size() == 1 &&
              parsed.cheats[0].kind == 5 && !parsed.cheats[0].freeze &&
              parsed.cheats[0].script == c5.script && parsed.cheats[0].scriptOff == c5.scriptOff,
              "data: a Lua cheat round-trips its enable+disable chunks and loads disarmed");

        // Empty disable is allowed (the cheat just clears its armed state offline).
        lua.cheats[0].scriptOff.clear();
        auto noOff = hx::serialize_trainer(lua);
        check(!noOff.empty() && hx::parse_trainer(noOff, parsed) && parsed.cheats.size() == 1 &&
              parsed.cheats[0].scriptOff.empty(),
              "data: a Lua cheat with no disable chunk still round-trips");

        // No enable chunk is refused by both parser and serializer.
        lua.cheats[0].script.clear();
        check(hx::serialize_trainer(lua).empty(), "data: a Lua cheat with no enable script cannot be serialised");
        check(!hx::parse_trainer("HEXFORGE1\nx|0|2|0|0|0|0||0|5|\n", parsed),
              "data: a Lua cheat row with no enable script is refused on load");
    }

    hx::TrainerDoc wideRow;
    hx::Cheat pointer;
    pointer.kind = 3;    pointer.pointer.module.assign(hx::kMaxTrainerMetadata, L'M');
    pointer.pointer.offsets = {0};
    pointer.script.assign(hx::kMaxAsmSource, '\\');
    wideRow.cheats.push_back(pointer);
    std::string wideText = hx::serialize_trainer(wideRow);
    check(!wideText.empty() && hx::parse_trainer(wideText, parsed) && parsed.cheats.size() == 1 &&
          parsed.cheats[0].pointer.module == pointer.pointer.module && parsed.cheats[0].script == pointer.script,
          "data: maximum escaped script plus pointer metadata remains a loadable serialized row");

    check(hx::save_file(file, "old contents", &error), "data: atomic save creates a complete new file");
    std::string bytes = "sentinel";
    check(hx::read_file(file, 12, bytes, &error) && bytes == "old contents", "data: bounded read accepts exact byte limit");
    bytes = "sentinel";
    check(!hx::read_file(file, 11, bytes, &error) && bytes == "sentinel", "data: oversized file read preserves prior buffer");
    HANDLE held = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    check(held != INVALID_HANDLE_VALUE, "data: saver refusal fixture holds the destination against replacement");
    if (held != INVALID_HANDLE_VALUE) {
        bool saved = hx::save_file(file, "new contents", &error);
        std::string original;
        check(!saved && hx::read_file(file, 64, original) && original == "old contents",
              "data: refused atomic replacement retains the previous file");
        CloseHandle(held);
    }
    check(hx::save_file(file, "new contents", &error) && hx::read_file(file, 64, bytes) && bytes == "new contents",
          "data: atomic save can be retried after replacement is permitted");
    check(hx::save_file(file, "", &error) && hx::read_file(file, 0, bytes) && bytes.empty(),
          "data: empty file is distinct from a failed read");
    check(hx::save_file(file, "read-only original", &error) &&
          SetFileAttributesW(file.c_str(), FILE_ATTRIBUTE_READONLY) && !hx::save_file(file, "bad replacement", &error) &&
          hx::read_file(file, 64, bytes) && bytes == "read-only original",
          "data: read-only destination is never weakened or replaced");
    SetFileAttributesW(file.c_str(), FILE_ATTRIBUTE_NORMAL);
    std::wstring badPath = file; badPath.push_back(L'\0'); badPath += L"suffix";
    bytes = "sentinel";
    check(!hx::read_file(badPath, 64, bytes, &error) && bytes == "sentinel" && !hx::save_file(badPath, "bad", &error),
          "data: embedded path NUL never opens or overwrites a prefix path");

    check(hx::save_file(runner, "runner prefix", &error), "data: overlay fixture creates its runner prefix");
    roundtrip.cheats[0].script = "[ENABLE]\n";
    check(hx::export_trainer(output, runner, roundtrip, &error) && hx::read_embedded_trainer(parsed, output, &error) &&
          parsed.title == roundtrip.title && parsed.cheats.size() == 1 && parsed.cheats[0].script == roundtrip.cheats[0].script &&
          parsed.image.empty(), "data: HXFTRN1 export round-trips through checked footer extraction");
    roundtrip.imageName = "cover.bin"; roundtrip.image = {0, 0xFF, 1, 0, 2, 3};
    check(hx::export_trainer(output, runner, roundtrip, &error) && hx::read_embedded_trainer(parsed, output, &error) &&
          parsed.image == roundtrip.image && parsed.imageName == roundtrip.imageName,
          "data: HXFTRN2 retains complete binary image bytes including NUL");
    std::string savedOutput;
    hx::read_file(output, 4u << 20, savedOutput);
    roundtrip.cheats[0].kind = 99;
    check(!hx::export_trainer(output, runner, roundtrip, &error) && hx::read_file(output, 4u << 20, bytes) && bytes == savedOutput,
          "data: invalid export does not overwrite the previous trainer executable");
    roundtrip.cheats[0].kind = 2;

    const auto footer = [](uint64_t textLen, uint64_t imageLen, bool v2) {
        std::string payload = "stubHEXFORGE1\n";
        payload.append((const char*)&textLen, 8);
        if (v2) payload.append((const char*)&imageLen, 8);
        payload.append(v2 ? hx::kTrainerMagic2 : hx::kTrainerMagic, 8);
        return payload;
    };
    const std::tuple<uint64_t, uint64_t, bool> lengths[] = {
        {UINT64_MAX, 0, false}, {1ull << 63, 0, false}, {hx::kMaxTrainerText + 1, 0, false},
        {UINT64_MAX, 2, true}, {1ull << 63, 1ull << 63, true}, {10, UINT64_MAX, true},
        {0, 0, true}, {10, hx::kMaxTrainerImage + 1, true}, {10, 100, true}
    };
    size_t caseNo = 0;
    for (const auto& [textLen, imageLen, v2] : lengths) {
        // Payload rejection must not depend on a preceding fixture's sharing or
        // metadata state. Replacement refusal is exercised separately above.
        std::wstring caseFile = stem + L"-footer-" + std::to_wstring(caseNo++) + L".bin";
        bool written = hx::save_file(caseFile, footer(textLen, imageLen, v2), &error);
        auto unchanged = sentinel;
        bool read = written && hx::read_embedded_trainer(unchanged, caseFile, &error);
        check(written && !read && same(unchanged) && error == "invalid trainer payload lengths",
              "data: corrupt footer text=" + std::to_string(textLen) +
              " image=" + std::to_string(imageLen) + " v=" + (v2 ? "2" : "1") +
              " stays transactional (saved=" + (written ? "yes" : "no") + ", " + error + ")");
        DeleteFileW(caseFile.c_str());
    }
    for (const auto& corrupt : {std::string("short"), std::string(8, 'x') + std::string(hx::kTrainerMagic2, 8)}) {
        auto unchanged = sentinel;
        check(hx::save_file(file, corrupt) && !hx::read_embedded_trainer(unchanged, file, &error) && same(unchanged),
              "data: truncated/unknown footer leaves previous trainer intact");
    }
    DeleteFileW(file.c_str()); DeleteFileW(runner.c_str()); DeleteFileW(output.c_str());
    // Hotkey binding conflicts must be nameable, not silently dropped.
    {
        const std::vector<int> free{0, VK_F1, VK_F2};
        check(hx::hotkey_owner(free, 0) == -1 && hx::hotkey_owner(free, 1) == -1 &&
              hx::hotkey_owner(free, 2) == -1,
              "trainer: distinct or unset hotkeys report no owner");
        const std::vector<int> clash{0, VK_F3, VK_F3, VK_F4, VK_F3};
        check(hx::hotkey_owner(clash, 2) == 1 && hx::hotkey_owner(clash, 4) == 1,
              "trainer: a duplicate hotkey names the first owner");
        const auto conflicts = hx::hotkey_conflicts(clash);
        check(conflicts == std::vector<int>({2, 4}),
              "trainer: conflict summary lists exactly the later duplicates");
        check(hx::hotkey_conflicts(std::vector<int>{0, 0, VK_F1}) == std::vector<int>({}) &&
              hx::hotkey_conflicts(std::vector<int>{}) == std::vector<int>({}),
              "trainer: unset hotkeys and an empty list never conflict");
    }
    // Modifier hotkeys: pack/unpack round trip, distinct (mod,key) bindings are
    // distinct, and duplicate detection sees the modifier.
    {
        const int plain = hx::hk_pack(0, VK_F1);
        const int ctrl = hx::hk_pack(MOD_CONTROL, VK_F1);
        const int altNum = hx::hk_pack(MOD_ALT, VK_NUMPAD3);
        check(hx::hk_vk_of(plain) == VK_F1 && hx::hk_mods_of(plain) == 0,
              "hotkey: a bare key packs with no modifier");
        check(hx::hk_vk_of(ctrl) == VK_F1 && hx::hk_mods_of(ctrl) == MOD_CONTROL && ctrl != plain,
              "hotkey: Ctrl+F1 is distinct from F1");
        check(hx::hk_vk_of(altNum) == VK_NUMPAD3 && hx::hk_mods_of(altNum) == MOD_ALT,
              "hotkey: Alt+Numpad3 round trips");
        check(hx::hk_name(ctrl) == "Ctrl+F1" && hx::hk_name(altNum) == "Alt+Numpad3" &&
                  hx::hk_name(plain) == "F1" && hx::hk_name(0) == "none",
              "hotkey: names include modifiers and the key");
        check(hx::hk_name(hx::hk_pack(MOD_CONTROL | MOD_SHIFT, VK_F5)) ==
                  "Ctrl+Shift+F5",
              "hotkey: combined modifiers render in a stable order");
        // Same key under different modifiers must not be reported as a conflict.
        const std::vector<int> keys{ctrl, plain, hx::hk_pack(MOD_CONTROL, VK_F1)};
        check(hx::hotkey_owner(keys, 1) == -1 && hx::hotkey_owner(keys, 2) == 0,
              "hotkey: conflict detection distinguishes modifiers and catches a true duplicate");
        // Key/mod index helpers round-trip through the UI tables.
        check(hx::hk_key_vk(hx::hk_key_index(VK_NUMPAD7)) == VK_NUMPAD7 &&
                  hx::hk_key_vk(hx::hk_key_index(VK_F11)) == VK_F11,
              "hotkey: key table round trips for F-keys and the numpad");
        check(hx::hk_mods_value(hx::hk_mods_index(MOD_ALT | MOD_SHIFT)) == (MOD_ALT | MOD_SHIFT),
              "hotkey: modifier table round trips");
    }
}

#ifdef HX_DATA_TEST_MAIN
int main() {
    int checks = 0, failed = 0;
    const char* quietSetting = std::getenv("HX_DATA_TEST_QUIET");
    bool quiet = quietSetting && strcmp(quietSetting, "1") == 0;
    auto check = [&](bool ok, const std::string& text) {
        ++checks;
        if (!ok) ++failed;
        if (!quiet || !ok) printf("%s %s\n", ok ? "[ ok ]" : "[FAIL]", text.c_str());
    };
    const char* selected = std::getenv("HX_DATA_TEST_ONLY");
    const bool coreOnly = selected && strcmp(selected, "core") == 0;
    if (selected && strcmp(selected, "controller") == 0) {
        test_debug_controller(check);
        printf("\n%d controller checks, %d failed\n", checks, failed);
        return failed ? 1 : 0;
    }
    if (selected && strcmp(selected, "native") == 0) {
        test_debugger_native(check);
        printf("\n%d native checks, %d failed\n", checks, failed);
        return failed ? 1 : 0;
    }
    if (selected && *selected && !coreOnly && strcmp(selected, "all") != 0) {
        printf("Unknown HX_DATA_TEST_ONLY selection: %s\n", selected);
        return 2;
    }
    hx::Target target;
    std::string error;
    if (!target.attach(GetCurrentProcessId(), error)) {
        check(false, "could not attach data tests to their own process: " + error);
    } else {
        wchar_t path[MAX_PATH] = {};
        DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
        std::wstring directory(path, n < MAX_PATH ? n : 0);
        size_t slash = directory.find_last_of(L"\\/");
        if (!n || n == MAX_PATH || slash == directory.npos) check(false, "could not obtain complete test directory");
        else {
            test_trainer(target, directory.substr(0, slash + 1), check);
            test_struct_codegen(directory.substr(0, slash + 1), check);
            test_xref_index(check);
            test_signature(check);
            test_recipe(check);
            test_ct_import(check);
            test_lua_text(check);
            test_trainer_layout(check);
            test_mod_packager(check);
            test_ct_tree(check);
            test_hook_expr(check);
            test_timer_scale(check);
            test_snapshot(directory.substr(0, slash + 1), check);
            test_cheat_health(check);
            test_cluster(check);
            test_pe_target(directory.substr(0, slash + 1), check);
            test_symbols(directory.substr(0, slash + 1), check);
            test_call_graph(directory.substr(0, slash + 1), check);
            test_re_workflows(check);
            // ADR-054: #PARAM + #UPDATE_URL round-trip and semver/GitHub release parsing.
            {
                hx::TrainerDoc pdoc;
                pdoc.title = "ParamTest";
                pdoc.target = "game.exe";
                pdoc.updateUrl = "https://github.com/SpectralZero/HexForge";
                hx::Cheat c;
                c.kind = 5;
                strcpy_s(c.label, "Damage Mult");
                strcpy_s(c.value, "2.0");
                c.script = "umf.log(tostring(umf.param('dmg_mult', 1.0)))";
                c.uiControl = 2;
                strcpy_s(c.paramName, "dmg_mult");
                c.paramMin = 0.5f; c.paramMax = 10.0f; c.paramStep = 0.5f;
                pdoc.cheats.push_back(c);
                std::string ser = hx::serialize_trainer(pdoc);
                hx::TrainerDoc back;
                std::string perr;
                check(!ser.empty() && hx::parse_trainer(ser, back, &perr), "ADR-054 #PARAM + #UPDATE_URL round-trip");
                check(back.updateUrl == pdoc.updateUrl && back.cheats.size() == 1 &&
                      back.cheats[0].uiControl == 2 && std::string(back.cheats[0].paramName) == "dmg_mult" &&
                      back.cheats[0].paramStep == 0.5f, "ADR-054 parsed uiControl, paramName, step, and updateUrl");

                check(hx::compare_semver("2.4.1", "v2.5.0") < 0 &&
                      hx::compare_semver("v2.5.0", "2.5.0") == 0 &&
                      hx::compare_semver("2.6.0", "v2.5.9") > 0, "update_check semver comparison");
                std::string tag, html;
                const std::string sampleJson = R"({"tag_name":"v2.5.0","html_url":"https://github.com/SpectralZero/HexForge/releases/tag/v2.5.0"})";
                check(hx::extract_github_release_info(sampleJson, tag, html) &&
                      tag == "v2.5.0" && html.find("v2.5.0") != std::string::npos,
                      "update_check GitHub release JSON parser");
            }
            // ADR-055 & ADR-056: C3 Zydis AOB migrator, Pointer Scanner 2 compare, Region Timeline.
            {
                // x64: 48 8B 05 11 22 33 44  (mov rax, [rip+0x44332211])
                //      89 41 20              (mov [rcx+0x20], eax)
                //      E8 55 66 77 00        (call +0x00776655)
                const std::vector<uint8_t> orig = {
                    0x48, 0x8B, 0x05, 0x11, 0x22, 0x33, 0x44,
                    0x89, 0x41, 0x20,
                    0xE8, 0x55, 0x66, 0x77, 0x00
                };
                // Updated build: RIP disp changed (AA BB CC DD) and call target changed (99 88 77 00)
                std::vector<uint8_t> mod(256, 0x90);
                const std::vector<uint8_t> shifted = {
                    0x48, 0x8B, 0x05, 0xAA, 0xBB, 0xCC, 0xDD,
                    0x89, 0x41, 0x20,
                    0xE8, 0x99, 0x88, 0x77, 0x00
                };
                memcpy(mod.data() + 64, shifted.data(), shifted.size());
                auto mig = hx::migrate_aob_in_buffer(orig, mod.data(), mod.size(), false);
                check(mig.status == hx::MigrateStatus::UniqueMatch && mig.matchOffset == 64 && mig.matchCount == 1,
                      "C3 Zydis AOB migrator finds unique shifted match after RIP/call displacement change");
                // Duplicate site must refuse as Ambiguous (fail-closed)
                memcpy(mod.data() + 140, shifted.data(), shifted.size());
                auto amb = hx::migrate_aob_in_buffer(orig, mod.data(), mod.size(), false);
                check(amb.status == hx::MigrateStatus::Ambiguous,
                      "C3 Zydis AOB migrator refuses ambiguous (>1) matches fail-closed");

                // Pointer Scanner 2: multi-map compare with deviation + module filter
                hx::PtrChain p1{L"game.exe", 0x1000, {0x10, 0x20}};
                hx::PtrChain p2{L"other.dll", 0x2000, {0x10, 0x20}};
                hx::PtrChain p1Shifted{L"game.exe", 0x1008, {0x10, 0x24}};
                auto strictRes = hx::compare_pointer_maps({p1, p2}, {p1Shifted}, 0, L"game.exe");
                auto devRes    = hx::compare_pointer_maps({p1, p2}, {p1Shifted}, 8, L"game.exe");
                check(strictRes.empty() && devRes.size() == 1 && devRes[0].module_offset == 0x1000,
                      "Pointer Scanner 2 multi-map compare honors deviation tolerance and module filter");

                // Bounded Region Timeline + Hard-Logic Float/Enum helpers
                hx::RegionTimeline tl;
                check(tl.configure(0x10000, 64), "RegionTimeline configures bounded 64B region");
                std::vector<uint8_t> f0(64, 0), f1(64, 0);
                float hp0 = 0.85f, hp1 = 0.60f;
                int32_t weather = 3;
                memcpy(f0.data() + 8, &hp0, 4);
                memcpy(f1.data() + 8, &hp1, 4);
                memcpy(f1.data() + 16, &weather, 4);
                check(tl.push_frame(100, f0.data(), f0.size()) && tl.push_frame(300, f1.data(), f1.size()),
                      "RegionTimeline records two timestamped frames");
                auto deltas = tl.diff_frames(0, 1);
                check(deltas.size() == 2 && deltas[0].offset == 8 && deltas[1].offset == 16,
                      "RegionTimeline diff_frames reports exact changed offsets");
                auto nfloats = hx::find_normalized_floats(f1.data(), f1.size(), 0.01f, 1.0f);
                auto senums  = hx::find_small_enums(f1.data(), f1.size(), 1, 20);
                check(nfloats.size() == 1 && nfloats[0].offset == 8 &&
                      senums.size() == 1 && senums[0].offset == 16 && senums[0].i32 == 3,
                      "Hard-logic helpers isolate normalized float meters and small state enums");

                // ADR-060: [Category] parsing + honest detached Pre-Flight Audit
                std::string cat, disp;
                hx::split_cheat_category("[Combat] God Mode", cat, disp);
                check(cat == "Combat" && disp == "God Mode", "split_cheat_category parses [Category] Name");
                hx::split_cheat_category("[] Empty Cat", cat, disp);
                check(cat == "General" && disp == "[] Empty Cat", "split_cheat_category handles empty [] safely");
                hx::TrainerDoc adoc;
                hx::Cheat ac1; ac1.kind = 1; strcpy_s(ac1.label, "AOB"); strcpy_s(ac1.aob, "89 41 20");
                hx::Cheat ac2; ac2.kind = 5; strcpy_s(ac2.label, "LuaOnly"); ac2.script = "umf.log('hi')";
                adoc.cheats = {ac1, ac2};
                auto auditOff = hx::audit_trainer_readiness(adoc, nullptr);
                check(!auditOff.checkedLive && auditOff.errorCount == 0 && auditOff.warningCount >= 3,
                      "Pre-Flight Audit reports unchecked-offline and empty-DISABLE warnings honestly");

                // ADR-062: Split Player vs Enemy offset finder + team Lua hook codegen
                std::vector<uint8_t> pObj(64, 0), eObj1(64, 0), eObj2(64, 0);
                uint64_t pVtbl = 0x7FF600100000ULL, eVtbl = 0x7FF600200000ULL;
                uint32_t pTeam = 1, eTeam = 2;
                memcpy(pObj.data(), &pVtbl, 8);  memcpy(eObj1.data(), &eVtbl, 8);  memcpy(eObj2.data(), &eVtbl, 8);
                memcpy(pObj.data() + 0x20, &pTeam, 4); memcpy(eObj1.data() + 0x20, &eTeam, 4); memcpy(eObj2.data() + 0x20, &eTeam, 4);
                auto splits = hx::find_entity_split_candidates(pObj, {eObj1, eObj2}, 16);
                check(splits.size() >= 2 && splits[0].offset == 0 && splits[0].width == 8 &&
                      splits[1].offset == 0x20 && splits[1].playerVal == 1 && splits[1].enemyVal == 2,
                      "Split Player vs Enemy ranks vtable (+0x0) and team flag (+0x20) at top");
                std::string teamLua = hx::generate_team_hook_lua("base + 0x1000", splits[1], 1);
                check(teamLua.find("umf.read_i32(rcx + 0x20)") != std::string::npos &&
                      teamLua.find("umf.param('dmg_mult', 2.0)") != std::string::npos,
                      "generate_team_hook_lua emits parameterized team-checked Lua hook");
            }
            test_project(check);
            test_embedded_runtime(check);
            test_overlay_model(check);
            test_backend(check);
            test_debug_controller(check);
            if (!coreOnly) test_debugger_native(check);
        }
    }
    printf("\n%d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
#endif
