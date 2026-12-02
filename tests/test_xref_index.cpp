// Phase E: module+RVA annotation store.
//
// The gate is "XREFs persist by module+RVA across restarts" plus build isolation.
// That means: the key must not contain an absolute address (ASLR), the file must
// round-trip exactly, and annotations recorded against a different build of the
// same module must be reported stale rather than silently trusted.
#include "../tool/xref_index.hpp"

#include <cstdio>
#include <cwctype>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace {

std::wstring lower(std::wstring s) {
    for (wchar_t& c : s) c = (wchar_t)towlower(c);
    return s;
}

} // namespace

void test_xref_index(const std::function<void(bool, const std::string&)>& check) {
    using hx::XrefBuildStamp;
    using hx::XrefKind;
    using hx::XrefRefusal;
    using hx::XrefStore;

    // ── keying is module+RVA, not an address ──
    {
        XrefStore store;
        check(store.set(L"game.exe", 0x1234, XrefKind::Label, "ammo decrement", nullptr) == XrefRefusal::None,
              "xref: a label is accepted");
        // Same module and RVA after ASLR: the key cannot change, because no
        // absolute address is part of it.
        const auto* found = store.find(L"GAME.EXE", 0x1234, XrefKind::Label);
        check(found && found->text == "ammo decrement",
              "xref: lookup is case-insensitive and does not depend on a load address");
        check(store.find(L"game.exe", 0x1235, XrefKind::Label) == nullptr,
              "xref: a different RVA is a different annotation");
        check(store.find(L"other.exe", 0x1234, XrefKind::Label) == nullptr,
              "xref: the same RVA in another module is separate");
    }

    // ── edits replace, they do not duplicate ──
    {
        XrefStore store;
        store.set(L"a.dll", 0x10, XrefKind::Label, "first", nullptr);
        const size_t after_first = store.entry_count();
        store.set(L"a.dll", 0x10, XrefKind::Label, "second", nullptr);
        check(after_first == 1 && store.entry_count() == 1 &&
                  store.find(L"a.dll", 0x10, XrefKind::Label)->text == "second",
              "xref: relabelling replaces the label at that address");
        store.set(L"a.dll", 0x10, XrefKind::Comment, "note", nullptr);
        check(store.entry_count() == 2 && store.find(L"a.dll", 0x10, XrefKind::Comment)!=nullptr,
              "xref: a comment at the same address is independent of the label");
        check(store.erase(L"a.dll", 0x10, XrefKind::Label) && store.entry_count() == 1 &&
                  store.find(L"a.dll", 0x10, XrefKind::Label) == nullptr,
              "xref: erasing removes only that kind at that address");
    }

    // ── refusals ──
    {
        XrefStore store;
        check(store.set(L"", 0, XrefKind::Label, "x", nullptr) == XrefRefusal::EmptyModule,
              "xref refuses an empty module name");
        check(store.set(L"bad|name", 0, XrefKind::Label, "x", nullptr) == XrefRefusal::InvalidModule,
              "xref refuses a module name containing the field separator");
        check(store.set(L"ok.dll", 0, XrefKind::Label, "", nullptr) == XrefRefusal::EmptyText,
              "xref refuses empty text");
        check(store.set(L"ok.dll", 0, XrefKind::Label, std::string(XrefStore::kMaxText + 1, 'x'), nullptr) ==
                  XrefRefusal::TextTooLong,
              "xref refuses text past the limit");
        check(store.set(L"ok.dll", 0, XrefKind::Label, "line\nbreak", nullptr) == XrefRefusal::InvalidFormat,
              "xref refuses text with a newline (it would corrupt the file)");
        check(store.entry_count() == 0, "xref: refused writes changed nothing");
    }

    // ── round trip is exact and deterministic ──
    {
        XrefStore store;
        store.set_module(L"game.exe", XrefBuildStamp{true, 0x11112222u, 0x3333u, 0x400000u}, nullptr);
        store.set_module(L"engine.dll", XrefBuildStamp{}, nullptr);
        store.set(L"game.exe", 0x2000, XrefKind::Label, "player health", nullptr);
        store.set(L"games.exe", 0x2000, XrefKind::Label, "looks similar", nullptr);
        store.set(L"game.exe", 0x2000, XrefKind::Comment, "written each frame", nullptr);
        store.set(L"engine.dll", 0x10, XrefKind::Label, "tick", nullptr);

        const std::string text = store.serialize();
        XrefStore parsed;
        std::string error;
        check(XrefStore::parse(text, parsed, &error), "xref: a written file parses back: " + error);
        check(parsed.entry_count() == store.entry_count(), "xref: round trip keeps every entry");
        check(parsed.find(L"game.exe", 0x2000, XrefKind::Label) &&
                  parsed.find(L"game.exe", 0x2000, XrefKind::Label)->text == "player health" &&
                  parsed.find(L"game.exe", 0x2000, XrefKind::Comment) &&
                  parsed.find(L"engine.dll", 0x10, XrefKind::Label)->text == "tick",
              "xref: round trip keeps text and kinds");
        check(parsed.serialize() == text, "xref: serialisation is byte-stable");
        check(text.rfind("HEXXREF1\n", 0) == 0, "xref: the file carries its format version");
    }

    // ── text may contain the field separator ──
    {
        XrefStore store;
        store.set(L"a.dll", 5, XrefKind::Comment, "left|right of the branch", nullptr);
        XrefStore parsed;
        check(XrefStore::parse(store.serialize(), parsed, nullptr) &&
                  parsed.find(L"a.dll", 5, XrefKind::Comment)->text == "left|right of the branch",
              "xref: text containing '|' survives the round trip");
    }

    // ── build identity: same name, different build is stale ──
    {
        XrefStore store;
        store.set_module(L"game.exe", XrefBuildStamp{true, 100, 200, 300}, nullptr);
        store.set(L"game.exe", 0x100, XrefKind::Label, "old build label", nullptr);
        store.set_module(L"engine.dll", XrefBuildStamp{true, 10, 20, 30}, nullptr);
        store.set(L"engine.dll", 0x10, XrefKind::Label, "same build", nullptr);

        std::map<std::wstring, XrefBuildStamp> live;
        live[L"game.exe"] = XrefBuildStamp{true, 101, 200, 300};   // rebuilt
        live[L"engine.dll"] = XrefBuildStamp{true, 10, 20, 30};    // identical
        const auto stale = store.stale_modules(live);
        check(stale.size() == 1 && stale[0] == L"game.exe",
              "xref: a rebuilt module is reported stale, an unchanged one is not");

        // A module that is not loaded now is absent, not stale.
        std::map<std::wstring, XrefBuildStamp> partial;
        partial[L"game.exe"] = XrefBuildStamp{true, 100, 200, 300};
        check(store.stale_modules(partial).empty(),
              "xref: a module absent from the live set is not claimed stale");

        // Unknown stamps are never claimed stale: we cannot prove a difference.
        std::map<std::wstring, XrefBuildStamp> unknown;
        unknown[L"game.exe"] = XrefBuildStamp{};
        check(store.stale_modules(unknown).empty(),
              "xref: an unknown live stamp is not treated as a rebuild");
    }

    // ── malformed input is refused without partial import ──
    {
        const char* cases[] = {
            "",
            "NOTMAGIC\n",
            "HEXXREF1\nL|0|before a module\n",
            "HEXXREF1\n@|game.exe|1|1|2|3\nX|0|bad tag\n",
            "HEXXREF1\n@|game.exe|1|1|2\n",
            "HEXXREF1\n@|game.exe|1|1|2|3\nL|notanumber|text\n",
            "HEXXREF1\n@|game.exe|1|1|2|3\nL|0\n",
        };
        bool all_refused = true;
        for (const char* text : cases) {
            hx::XrefStore out;
            std::string error;
            if (hx::XrefStore::parse(text, out, &error)) { all_refused = false; break; }
            if (out.entry_count() != 0) { all_refused = false; break; }
        }
        check(all_refused, "xref: every malformed file is refused and imports nothing");
    }

    // ── ordering is stable regardless of insertion order ──
    {
        hx::XrefStore a;
        a.set(L"m.dll", 0x30, hx::XrefKind::Label, "c", nullptr);
        a.set(L"m.dll", 0x10, hx::XrefKind::Label, "a", nullptr);
        a.set(L"m.dll", 0x20, hx::XrefKind::Comment, "b", nullptr);
        const auto entries = a.entries_for(L"m.dll");
        check(entries.size() == 3 && entries[0].rva == 0x10 && entries[1].rva == 0x20 && entries[2].rva == 0x30,
              "xref: entries are listed by ascending RVA");
    }
}
