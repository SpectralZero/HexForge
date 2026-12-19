// lua_docs.hpp — complete umf.* Lua 5.4 API reference & generic RE cookbook
// matching every function registered in src/sandbox/umf_lua_hook.c (Area 3).
#pragma once

#include <cstddef>
#include <cstring>
#include <string>

namespace hx {

struct LuaApiEntry {
    const char* name;      // e.g. "umf.read_i32"
    const char* group;     // Memory, Hooks, Scanning, Code/Patch, Frame/Clock, Utility
    const char* signature; // e.g. "umf.read_i32(addr) -> int32 | nil"
    const char* summary;
    const char* example;
};

struct LuaCookbookEntry {
    const char* title;
    const char* summary;
    const char* code;
};

inline const LuaApiEntry* lua_api_table(size_t& count) {
    static const LuaApiEntry kApi[] = {
        // Memory
        {"umf.read_i8",        "Memory", "umf.read_i8(addr) -> int8 | nil", "Read a signed 8-bit integer from target memory.", "local v = umf.read_i8(addr)\numf.log(tostring(v))"},
        {"umf.read_i16",       "Memory", "umf.read_i16(addr) -> int16 | nil", "Read a signed 16-bit integer.", "local v = umf.read_i16(addr)\numf.log(tostring(v))"},
        {"umf.read_i32",       "Memory", "umf.read_i32(addr) -> int32 | nil", "Read a signed 32-bit integer.", "local v = umf.read_i32(addr)\numf.log(tostring(v))"},
        {"umf.read_u32",       "Memory", "umf.read_u32(addr) -> uint32 | nil", "Read an unsigned 32-bit integer.", "local v = umf.read_u32(addr)\numf.log(string.format('0x%X', v or 0))"},
        {"umf.read_i64",       "Memory", "umf.read_i64(addr) -> int64 | nil", "Read a signed 64-bit integer.", "local v = umf.read_i64(addr)\numf.log(tostring(v))"},
        {"umf.read_float",     "Memory", "umf.read_float(addr) -> number | nil", "Read a 32-bit IEEE-754 float.", "local f = umf.read_float(addr)\numf.log(string.format('%.3f', f or 0))"},
        {"umf.read_double",    "Memory", "umf.read_double(addr) -> number | nil", "Read a 64-bit IEEE-754 double.", "local d = umf.read_double(addr)\numf.log(tostring(d))"},
        {"umf.read_bytes",     "Memory", "umf.read_bytes(addr, len) -> string | nil", "Read raw bytes as a Lua binary string.", "local mz = umf.read_bytes(umf.module_base('kernel32.dll'), 2)\numf.log(tostring(mz))"},
        {"umf.read_ptr",       "Memory", "umf.read_ptr(addr) -> uint64 | nil", "Read a 64-bit pointer.", "local p = umf.read_ptr(addr)\numf.log(string.format('0x%X', p or 0))"},
        {"umf.read_ptr_chain", "Memory", "umf.read_ptr_chain(base, off1, ...) -> addr | nil", "Follow a multi-level pointer chain safely.", "local a = umf.read_ptr_chain(base, 0x10, 0x20)\numf.log(string.format('0x%X', a or 0))"},
        {"umf.write_i8",       "Memory", "umf.write_i8(addr, val) -> bool", "Write a signed 8-bit integer.", "umf.write_i8(addr, 1)"},
        {"umf.write_i16",      "Memory", "umf.write_i16(addr, val) -> bool", "Write a signed 16-bit integer.", "umf.write_i16(addr, 100)"},
        {"umf.write_i32",      "Memory", "umf.write_i32(addr, val) -> bool", "Write a signed 32-bit integer.", "umf.write_i32(addr, 999)"},
        {"umf.write_i64",      "Memory", "umf.write_i64(addr, val) -> bool", "Write a signed 64-bit integer.", "umf.write_i64(addr, 999999)"},
        {"umf.write_float",    "Memory", "umf.write_float(addr, val) -> bool", "Write a 32-bit float.", "umf.write_float(addr, 100.0)"},
        {"umf.write_double",   "Memory", "umf.write_double(addr, val) -> bool", "Write a 64-bit double.", "umf.write_double(addr, 100.0)"},
        {"umf.write_bytes",    "Memory", "umf.write_bytes(addr, str) -> bool", "Write raw bytes from a binary string.", "umf.write_bytes(addr, '\\x90\\x90')"},
        {"umf.write_ptr",      "Memory", "umf.write_ptr(addr, ptr) -> bool", "Write a 64-bit pointer.", "umf.write_ptr(addr, targetPtr)"},

        // Hooks
        {"umf.hook",          "Hooks", "umf.hook(addr, fn [, opts]) -> id", "Install an inline hook (observational default; opt-in {mutate=true} exposes 5th ctx arg).", "local id = umf.hook(addr, function(rcx, rdx, r8, r9)\n  umf.log(string.format('rcx=0x%X rdx=%d', rcx, rdx))\nend)"},
        {"umf.unhook",        "Hooks", "umf.unhook(id) -> bool", "Remove a Lua hook and verify original bytes restored.", "umf.unhook(id)"},
        {"umf.call_original", "Hooks", "umf.call_original([id,] a1..a4) -> ret", "Invoke the hooked function's original trampoline.", "local r = umf.call_original(rcx, rdx, r8, r9)"},

        // Code / Patch
        {"umf.aob",      "Code/Patch", "umf.aob(pattern [, module]) -> addr | nil", "Find a hex+wildcard AOB pattern in executable memory.", "local hit = umf.aob('48 89 5C 24 ?? 57')\numf.log(string.format('hit=0x%X', hit or 0))"},
        {"umf.nop",      "Code/Patch", "umf.nop(addr, len) -> origBytes | nil", "Overwrite len bytes with 0x90 NOPs; returns original bytes.", "local orig = umf.nop(site, 3)"},
        {"umf.restore",  "Code/Patch", "umf.restore(addr, origBytes) -> bool", "Restore bytes previously saved by umf.nop.", "umf.restore(site, orig)"},
        {"umf.alloc",    "Code/Patch", "umf.alloc(size [, nearAddr]) -> addr | nil", "Allocate executable cave memory (optionally within +/-2 GB).", "local cave = umf.alloc(256, site)"},
        {"umf.free",     "Code/Patch", "umf.free(addr) -> bool", "Free an unpublished allocation from umf.alloc.", "umf.free(cave)"},
        {"umf.assemble", "Code/Patch", "umf.assemble(insn [, rip]) -> bytes, err", "Assemble one x64 instruction using umf_asm_encode.", "local bytes, err = umf.assemble('mov eax, 1', cave)"},
        {"umf.detour",   "Code/Patch", "umf.detour(site, cave) -> bool", "Write a 5-byte rel32 jmp from site to cave.", "umf.detour(site, cave)"},
        {"umf.protect",  "Code/Patch", "umf.protect(addr, size, prot) -> oldProt | nil", "Change page protection via VirtualProtect.", "local old = umf.protect(addr, 4096, 0x40)"},

        // Scanning
        {"umf.scan",         "Scanning", "umf.scan(type, value [, scope]) -> handle", "First scan (type: 0=i8..5=f64; scope: 'writable' or module name).", "local h = umf.scan(2, 100, 'writable')\numf.log('count=' .. umf.scan_count(h))"},
        {"umf.scan_next",    "Scanning", "umf.scan_next(h, cmp [, val]) -> count", "Narrow scan (cmp: 0=exact, 1=changed, 2=unchanged, 3=dec, 4=inc).", "umf.scan_next(h, 0, 99)"},
        {"umf.scan_count",   "Scanning", "umf.scan_count(h) -> integer", "Number of candidates currently in scan handle.", "umf.log(umf.scan_count(h))"},
        {"umf.scan_addr",    "Scanning", "umf.scan_addr(h, idx) -> addr", "0-based address of candidate idx.", "local a = umf.scan_addr(h, 0)"},
        {"umf.scan_value",   "Scanning", "umf.scan_value(h, idx) -> number", "Current value of candidate idx.", "local v = umf.scan_value(h, 0)"},
        {"umf.scan_results", "Scanning", "umf.scan_results(h [, limit]) -> table", "Return table of candidate addresses.", "local list = umf.scan_results(h, 32)"},
        {"umf.scan_cancel",  "Scanning", "umf.scan_cancel(h)", "Request cancellation of an active scan.", "umf.scan_cancel(h)"},
        {"umf.scan_free",    "Scanning", "umf.scan_free(h)", "Release scan handle memory.", "umf.scan_free(h)"},

        // Frame / Clock
        {"umf.on_frame",  "Frame/Clock", "umf.on_frame(fn) -> id", "Register a per-frame callback (up to 32 active).", "FID = umf.on_frame(function()\n  -- runs each frame\nend)"},
        {"umf.off_frame", "Frame/Clock", "umf.off_frame(id) -> bool", "Unregister a per-frame callback.", "umf.off_frame(FID)"},
        {"umf.speed",     "Frame/Clock", "umf.speed(rate) -> bool", "Scale process clock (0.25..4.0x; hooks QPC/GetTickCount).", "umf.speed(2.0)"},
        {"umf.speed_off", "Frame/Clock", "umf.speed_off() -> bool", "Restore normal process clock.", "umf.speed_off()"},

        // Utility / Modules
        {"umf.module_base", "Utility", "umf.module_base(name) -> addr | nil", "Base address of a loaded module (case-insensitive).", "local b = umf.module_base('kernel32.dll')\numf.log(string.format('0x%X', b or 0))"},
        {"umf.resolve",     "Utility", "umf.resolve(module, export) -> addr | nil", "Resolve an exported symbol via GetProcAddress.", "local p = umf.resolve('kernel32.dll', 'CreateFileW')\numf.log(string.format('0x%X', p or 0))"},
        {"umf.log",         "Utility", "umf.log(msg)", "Write a line to the runtime log stream.", "umf.log('hello from Lua')"},
    };
    count = sizeof(kApi) / sizeof(kApi[0]);
    return kApi;
}

inline std::string lua_api_lookup(const std::string& token) {
    size_t n = 0;
    const LuaApiEntry* api = lua_api_table(n);
    for (size_t i = 0; i < n; ++i) {
        if (token == api[i].name)
            return std::string(api[i].signature) + "\n" + api[i].summary;
    }
    return {};
}

inline const LuaCookbookEntry* lua_cookbook_table(size_t& count) {
    static const LuaCookbookEntry kRecipes[] = {
        {"Read PE DOS/NT header (any process)",
         "Verify MZ magic and read PE TimeDateStamp from a loaded module.",
         "-- Generic RE: inspect PE header of kernel32.dll\n"
         "local base = umf.module_base('kernel32.dll')\n"
         "if not base then umf.log('module not loaded') return end\n"
         "local mz = umf.read_bytes(base, 2)\n"
         "local lfanew = umf.read_u32(base + 0x3C)\n"
         "local stamp = umf.read_u32(base + lfanew + 8)\n"
         "umf.log(string.format('base=0x%X magic=%s lfanew=0x%X TimeDateStamp=0x%X', base, mz, lfanew, stamp))\n"},
        {"Resolve & inspect a Win32 API export",
         "Locate an exported function and dump its first 8 prologue bytes.",
         "-- Generic RE: resolve export & inspect prologue bytes\n"
         "local fn = umf.resolve('kernel32.dll', 'GetTickCount64')\n"
         "local bytes = fn and umf.read_bytes(fn, 8)\n"
         "if bytes then\n"
         "  local hex = {}\n"
         "  for i = 1, #bytes do hex[i] = string.format('%02X', bytes:byte(i)) end\n"
         "  umf.log(string.format('GetTickCount64 @ 0x%X: %s', fn, table.concat(hex, ' ')))\n"
         "end\n"},
        {"Observation hook on an API call",
         "Log incoming register arguments without modifying behavior.",
         "-- Generic RE: non-invasive observation hook\n"
         "local fn = umf.resolve('kernel32.dll', 'Sleep')\n"
         "HOOK_ID = umf.hook(fn, function(rcx, rdx, r8, r9)\n"
         "  umf.log(string.format('Sleep(%d ms)', rcx))\n"
         "end)\n"
         "-- Later: umf.unhook(HOOK_ID)\n"},
        {"Scan writable memory for an int32",
         "Find candidate addresses in writable heap/data regions.",
         "-- Generic RE: writable-memory int32 scan\n"
         "local h = umf.scan(2, 1234, 'writable')\n"
         "local n = umf.scan_count(h)\n"
         "umf.log('matches: ' .. n)\n"
         "for i = 0, math.min(n, 10) - 1 do\n"
         "  umf.log(string.format('  [%d] 0x%X', i, umf.scan_addr(h, i)))\n"
         "end\n"
         "umf.scan_free(h)\n"},
        {"Read a multi-level pointer chain",
         "Safely dereference module+RVA -> +off1 -> +off2.",
         "-- Generic RE: pointer chain traversal\n"
         "local base = umf.module_base('target.exe')\n"
         "local addr = base and umf.read_ptr_chain(base + 0x1000, 0x10, 0x20)\n"
         "umf.log(addr and string.format('resolved @ 0x%X = %d', addr, umf.read_i32(addr) or 0) or 'null chain')\n"},
    };
    count = sizeof(kRecipes) / sizeof(kRecipes[0]);
    return kRecipes;
}

} // namespace hx
