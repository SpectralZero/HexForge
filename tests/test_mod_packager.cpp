/*
 * test_mod_packager.cpp — Phase F: Studio mod packaging.
 *
 * build_mod_package validates a mod.json + entry file and emits a .umf container;
 * read_mod_package re-validates it. The tests pin the fail-closed cases: a bad
 * manifest, a mismatched entry name, a wrong extension for the declared type, and
 * a truncated/tampered container all refuse rather than producing a partial mod.
 */
#include "test_trainer.hpp"
#include "../tool/mod_packager.hpp"

#include <string>

void test_mod_packager(const std::function<void(bool, const std::string&)>& check) {
    const std::string luaManifest =
        "{\"name\":\"Infinite Ammo\",\"version\":\"1.0\",\"type\":\"lua\","
        "\"entry\":\"ammo.lua\",\"category\":\"game\",\"audience\":\"beginner\","
        "\"capabilities\":[\"read_memory\",\"write_memory\"]}";
    const std::string luaBody = "ammo_id = umf.on_frame(function() end)\n";

    // A valid Lua package round-trips exactly.
    {
        auto built = hx::build_mod_package({luaManifest, "ammo.lua", luaBody});
        check(built.ok && !built.bytes.empty(), "mod packager: a valid Lua package builds");
        std::string man, name, data, err;
        bool read = built.ok && hx::read_mod_package(built.bytes, man, name, data, &err);
        check(read && man == luaManifest && name == "ammo.lua" && data == luaBody,
              "mod packager: the package reads back with the exact manifest and entry");
    }

    // A native .dll entry is accepted with type native.
    {
        const std::string nativeManifest =
            "{\"name\":\"N\",\"version\":\"2\",\"type\":\"native\",\"entry\":\"mod.dll\"}";
        auto built = hx::build_mod_package({nativeManifest, "mod.dll", std::string("MZfake", 6)});
        check(built.ok, "mod packager: a native DLL package builds");
    }

    // Fail-closed cases.
    {
        auto badType = hx::build_mod_package(
            {"{\"name\":\"x\",\"version\":\"1\",\"type\":\"exe\",\"entry\":\"x.dll\"}", "x.dll", "MZ"});
        check(!badType.ok && !badType.error.empty(), "mod packager: an unknown type is refused");

        auto wrongExt = hx::build_mod_package(
            {"{\"name\":\"x\",\"version\":\"1\",\"type\":\"lua\",\"entry\":\"x.dll\"}", "x.dll", "x"});
        check(!wrongExt.ok, "mod packager: a lua mod whose entry is not .lua is refused");

        auto mismatch = hx::build_mod_package({luaManifest, "other.lua", luaBody});
        check(!mismatch.ok, "mod packager: an entry name that disagrees with the manifest is refused");

        auto noEntry = hx::build_mod_package({luaManifest, "ammo.lua", ""});
        check(!noEntry.ok, "mod packager: an empty entry file is refused");

        auto noName = hx::build_mod_package(
            {"{\"version\":\"1\",\"type\":\"lua\",\"entry\":\"x.lua\"}", "x.lua", "x"});
        check(!noName.ok, "mod packager: a manifest without a name is refused");

        auto badCategory = hx::build_mod_package(
            {"{\"name\":\"x\",\"version\":\"1\",\"type\":\"lua\",\"entry\":\"x.lua\",\"category\":\"weird\"}",
             "x.lua", "x"});
        check(!badCategory.ok, "mod packager: an unknown category is refused");
    }

    // Tampered containers are refused, never partially returned.
    {
        auto built = hx::build_mod_package({luaManifest, "ammo.lua", luaBody});
        check(built.ok, "mod packager: baseline package for tamper tests builds");
        std::string man, name, data, err;

        std::string truncated = built.bytes.substr(0, built.bytes.size() - 3);
        check(!hx::read_mod_package(truncated, man, name, data, &err),
              "mod packager: a truncated package is refused");

        std::string trailing = built.bytes + "junk";
        check(!hx::read_mod_package(trailing, man, name, data, &err),
              "mod packager: trailing bytes after END are refused");

        std::string notMagic = "NOTPAK1\n" + built.bytes.substr(8);
        check(!hx::read_mod_package(notMagic, man, name, data, &err),
              "mod packager: a wrong magic is refused");

        // Corrupt the manifest length to run past the payload.
        std::string overlong = built.bytes;
        size_t mpos = overlong.find("M ");
        if (mpos != std::string::npos) {
            overlong[mpos + 2] = '9';
            check(!hx::read_mod_package(overlong, man, name, data, &err),
                  "mod packager: an overlong manifest length is refused");
        }
    }
}
