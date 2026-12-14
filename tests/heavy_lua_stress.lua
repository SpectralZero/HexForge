--[[
  heavy_lua_stress.lua — HexForge in-tool heavy stress test
  ---------------------------------------------------------
  Run this after attaching to re3.exe and injecting the runtime:

    1. Attach to the game.
    2. Runtime tab -> Inject runtime.
    3. Runtime tab -> open/run this file (or paste it into the editor and Run).

  What it covers: the whole `umf.*` Lua surface — typed memory, byte strings,
  pointer chains, fault guards, the assembler, detours, NOP/restore, protection
  changes, every scan type and compare mode, module/AOB resolution, frame
  callbacks, a scratch-only Lua hook, and thousands of mixed operations.

  Safety: every write goes to memory allocated by `umf.alloc()`. The game's code
  and values are only read (module header, resolved export byte). No speedhack,
  no game NOPs, no trainer writes.

  The optional scratch hook is off by default so a normal run ends with zero
  active Lua hooks. Set ENABLE_SCRATCH_HOOK=true to exercise the install path;
  it hooks an unused scratch cave and stays installed until the runtime is
  reloaded. Re-running the script skips the hook if it is already installed.
]]

local MAIN_MODULE        = "re3.exe"  -- change to your game's module name if needed
local ENABLE_SCRATCH_HOOK = false      -- scratch cave only; never game code
local ENABLE_SPEED_TEST   = false     -- speed() perturbs clocks; off by default
local FRAME_TICKS         = 60        -- deferred on_frame callback removes itself

local checks, failed = 0, 0
local last_section = "start"

local function log(fmt, ...)
    local ok, s = pcall(string.format, fmt, ...)
    umf.log(ok and s or tostring(fmt))
end

local function mark(name)
    last_section = name
    _G.__hf_last_section = name
    log("== %s ==", name)
end

local function check(cond, name, detail)
    checks = checks + 1
    if cond then return true end
    failed = failed + 1
    log("FAIL: %s%s", name, detail ~= nil and (" (" .. tostring(detail) .. ")") or "")
    return false
end

local function close(a, b, eps)
    return math.abs(a - b) <= (eps or 1e-5)
end

local function hex(a)
    if type(a) == "number" then return string.format("0x%X", a) end
    return tostring(a)
end

local function progress()
    if checks % 25 == 0 then
        log("... %d checks, %d failed", checks, failed)
    end
end

_G.__hf_stress_runs = (_G.__hf_stress_runs or 0) + 1
log("HEAVY LUA STRESS: start run #%d (module=%s)", _G.__hf_stress_runs, MAIN_MODULE)
if _G.__hf_stress_hook_id then
    log("HEAVY LUA STRESS: scratch hook already installed (id %s)",
        tostring(_G.__hf_stress_hook_id))
end

-- ── 0. API surface ─────────────────────────────────────────────────────────
mark("section 0 start: API surface")
local api_names = {
    "hook", "call_original", "log", "resolve",
    "read_i8", "read_i16", "read_i32", "read_u32", "read_i64",
    "read_float", "read_double", "read_bytes",
    "write_i8", "write_i16", "write_i32", "write_i64",
    "write_float", "write_double", "write_bytes",
    "read_ptr", "write_ptr", "read_ptr_chain",
    "nop", "restore", "module_base", "aob",
    "alloc", "free", "assemble", "detour", "protect",
    "scan", "scan_next", "scan_count", "scan_value", "scan_addr",
    "scan_results", "scan_cancel", "scan_free",
    "on_frame", "off_frame", "speed", "speed_off",
}
for _, name in ipairs(api_names) do
    check(type(umf[name]) == "function", "api." .. name)
end
mark("section 0 done: API surface")
log("section 0: %d checks, %d failed", checks, failed)

-- ── 1. Module resolution and read-only game probes ─────────────────────────
mark("section 1 start: module probes")
local mod_base = umf.module_base(MAIN_MODULE)
if not mod_base then
    for _, alt in ipairs({ "re3.exe", "RE3.exe", "re3", "kernel32.dll" }) do
        if alt ~= MAIN_MODULE then
            mod_base = umf.module_base(alt)
            if mod_base then MAIN_MODULE = alt; break end
        end
    end
end
check(type(mod_base) == "number" and mod_base > 0x10000, "module_base(" .. MAIN_MODULE .. ")", hex(mod_base))
log("probe: module_base = %s", hex(mod_base))

if mod_base then
    log("probe: reading MZ header")
    local mz = umf.read_bytes(mod_base, 2)
    check(mz == "MZ", "main module header is MZ", mz)
    log("probe: MZ read done")
end

log("probe: kernel32 module_base")
local k32 = umf.module_base("kernel32.dll")
check(k32 ~= nil, "kernel32.dll base", hex(k32))
log("probe: kernel32 base = %s", hex(k32))

log("probe: resolve kernel32!GetTickCount64")
local tick = umf.resolve("kernel32.dll!GetTickCount64")
check(tick ~= nil and umf.read_i8(tick) ~= nil, "resolve GetTickCount64")
log("probe: tick resolved, read_i8 done (%s)", hex(tick))
log("probe: resolve two-argument form")
local tick2 = umf.resolve("kernel32.dll", "GetTickCount64")
check(tick2 ~= nil and umf.read_i8(tick2) ~= nil, "resolve two-argument form")
log("probe: two-argument resolve done")

-- AOB: the MZ header is a stable, fast, module-scoped positive match.
log("probe: aob valid pattern")
local mz_hit = umf.aob("4D 5A", MAIN_MODULE)
check(mz_hit ~= nil, "aob finds MZ in " .. MAIN_MODULE, hex(mz_hit))
log("probe: aob valid done (%s)", hex(mz_hit))
log("probe: aob invalid pattern")
local bad_aob = umf.aob("GG GG", MAIN_MODULE)
check(bad_aob == nil, "aob refuses an invalid pattern")
log("probe: aob invalid done")
mark("section 1 done: module probes")
log("section 1: %d checks, %d failed", checks, failed)

-- ── 2. Scratch page ────────────────────────────────────────────────────────
mark("section 2 start: scratch allocation")
local base = umf.alloc(0x8000)
check(base ~= nil, "umf.alloc(0x8000)", base)
if not base then
    _G.__hf_stress_checks = checks
    _G.__hf_stress_failed = failed
    log("HEAVY LUA STRESS: ABORT — no scratch allocation")
    return
end
log("scratch: base = %s", hex(base))

local function off(n) return base + n end
local S = {
    i8  = off(0x0100), i16 = off(0x0200), i32 = off(0x0300),
    i64 = off(0x0400), f32 = off(0x0500), f64 = off(0x0600),
    code = off(0x1000), dest = off(0x2000),
    chain = off(0x3000), neg = off(0x3300),
    loop = off(0x4000), bytes = off(0x5000), aob = off(0x7000),
}
mark("section 2 done: scratch allocation")
log("section 2: %d checks, %d failed", checks, failed)

-- ── 3. Typed memory round trips ────────────────────────────────────────────
mark("section 3 start: typed memory")
log("typed: i8/i16/i32")
umf.write_i8(S.i8, -128);       check(umf.read_i8(S.i8) == -128, "i8 min")
umf.write_i8(S.i8, 127);        check(umf.read_i8(S.i8) == 127, "i8 max")
umf.write_i16(S.i16, -12345);   check(umf.read_i16(S.i16) == -12345, "i16")
umf.write_i32(S.i32, 0x13371337); check(umf.read_i32(S.i32) == 0x13371337, "i32")
umf.write_i32(S.i32, -1);       check(umf.read_i32(S.i32) == -1, "i32 -1")
check(umf.read_u32(S.i32) == 0xFFFFFFFF, "u32 view of -1")
umf.write_i64(S.i64, 0x1122334455667788)
check(umf.read_i64(S.i64) == 0x1122334455667788, "i64")
umf.write_i64(S.i64, -1)
check(umf.read_i64(S.i64) == -1, "i64 -1")
umf.write_float(S.f32, 3.25);   check(close(umf.read_float(S.f32), 3.25), "f32")
umf.write_double(S.f64, 2.5);   check(close(umf.read_double(S.f64), 2.5), "f64")
log("typed: i64/floats done")

log("typed: byte strings")
local blob = "HEAVY\0STRESS\0BYTES\0" .. string.rep("0123456789", 8)
check(umf.write_bytes(S.bytes, blob), "write_bytes")
check(umf.read_bytes(S.bytes, #blob) == blob, "read_bytes round trip")
log("typed: byte strings done")

log("typed: pointers")
umf.write_ptr(S.chain, S.chain + 0x100)
check(umf.read_ptr(S.chain) == S.chain + 0x100, "read/write_ptr")
umf.write_ptr(S.chain + 0x100, 0xCAFEBABE)
check(umf.read_ptr_chain(S.chain, 0, 0) == 0xCAFEBABE, "pointer chain")
umf.write_ptr(S.neg - 0x20, S.neg)
check(umf.read_ptr_chain(S.neg, -0x20) == S.neg, "negative pointer offset")
log("typed: pointers done")

-- Fault guards: bad addresses must return nil/false, never crash.
log("typed: fault guards")
check(umf.read_i32(0) == nil, "read_i32(0) is nil")
check(umf.write_i32(0, 1) == false, "write_i32(0) is false")
check(umf.read_bytes(0, 16) == nil, "read_bytes(0) is nil")
check(umf.write_bytes(0, "x") == false, "write_bytes(0) is false")
check(umf.read_ptr(0) == nil, "read_ptr(0) is nil")
check(pcall(function() umf.read_i32(nil) end) == false, "nil address raises safely")
check(pcall(function() umf.write_i32(nil, 1) end) == false, "nil write raises safely")
check(pcall(function() umf.call_original(0, 0, 0, 0) end) == false, "call_original outside a hook is refused")
log("typed: fault guards done")
mark("section 3 done: typed memory")
log("section 3: %d checks, %d failed", checks, failed)

-- ── 4. Mixed-operation loop (2,000 iterations) ─────────────────────────────
mark("section 4 start: mixed loops")
log("loop: mixed typed 2000")
for i = 1, 2000 do
    local a = S.loop + (i % 256) * 8
    umf.write_i32(a, i * 7)
    if umf.read_i32(a) ~= i * 7 then check(false, "loop i32", i); break end
    umf.write_i64(a, -i)
    if umf.read_i64(a) ~= -i then check(false, "loop i64", i); break end
    umf.write_float(a + 4, i * 0.5)
    if not close(umf.read_float(a + 4), i * 0.5) then check(false, "loop f32", i); break end
    if i % 250 == 0 then check(true, "loop milestone " .. i) end
end
log("loop: mixed typed done")

log("loop: pointers 500")
for i = 1, 500 do
    local a = S.chain + 0x400 + (i % 64) * 8
    umf.write_ptr(a, a + 0x40)
    if umf.read_ptr(a) ~= a + 0x40 then check(false, "pointer loop", i); break end
end
log("loop: pointers done")

log("loop: byte strings 200")
for i = 1, 200 do
    local s = string.rep("A", (i % 16) + 1) .. "\0" .. tostring(i)
    local a = S.bytes + 0x800 + (i % 32) * 64
    umf.write_bytes(a, s)
    if umf.read_bytes(a, #s) ~= s then check(false, "byte loop", i); break end
end
log("loop: byte strings done")
mark("section 4 done: mixed loops")
log("section 4: %d checks, %d failed", checks, failed)

-- ── 5. Assembler ───────────────────────────────────────────────────────────
mark("section 5 start: assembler")
local leaf = string.char(0xB8, 0x2A, 0x00, 0x00, 0x00, 0xC3) -- mov eax,42; ret
check(umf.write_bytes(S.code, leaf), "seed leaf")
log("asm: leaf seeded")

local asm1 = umf.assemble("mov eax, 0x11223344\nret", S.code)
check(type(asm1) == "string" and #asm1 >= 6 and asm1:byte(1) == 0xB8 and asm1:byte(#asm1) == 0xC3,
      "assemble mov/ret")
if type(asm1) == "string" then
    check(umf.write_bytes(S.code, asm1), "write assembled bytes")
    check(umf.read_bytes(S.code, #asm1) == asm1, "assembled bytes round trip")
end
log("asm: valid assemble done")

log("asm: invalid + overlong")
local bad_asm, bad_err = umf.assemble("definitely_not_an_instruction", S.code)
check(bad_asm == nil and type(bad_err) == "string", "invalid assembly refused", bad_err)
local long_asm, long_err = umf.assemble(string.rep("nop ", 300), S.code)
check(long_asm == nil and type(long_err) == "string", "over-long source line refused", long_err)
log("asm: invalid + overlong done")

log("asm: 200-instruction loop")
for i = 1, 200 do
    local bytes, err = umf.assemble(string.format("mov eax, %d\nret", i), S.code)
    if type(bytes) ~= "string" or #bytes < 6 then check(false, "assemble loop", err); break end
end
check(umf.write_bytes(S.code, leaf), "restore leaf after assembler loop")
log("asm: loop done")
mark("section 5 done: assembler")
log("section 5: %d checks, %d failed", checks, failed)

-- ── 6. Detour / NOP / restore / protect ────────────────────────────────────
mark("section 6 start: detour/nop")
log("detour: single")
local orig = umf.detour(S.code, S.dest)
check(type(orig) == "string" and #orig >= 5, "detour returns original bytes", orig)
if type(orig) == "string" then
    local patched = umf.read_bytes(S.code, #orig)
    check(patched ~= nil and patched ~= orig and
          (patched:byte(1) == 0xE9 or patched:byte(1) == 0xFF), "detour patched entry")
    check(umf.write_bytes(S.code, orig), "detour restore")
    check(umf.read_bytes(S.code, #orig) == orig, "detour exact restore")
end
log("detour: single done")

log("detour: 100-loop")
for i = 1, 100 do
    local o = umf.detour(S.code, S.dest + (i % 2) * 0x10)
    if o then umf.write_bytes(S.code, o) end
end
check(umf.read_bytes(S.code, #leaf) == leaf, "detour loop restored")
log("detour: 100-loop done")

log("nop: single")
local nop_ok, nop_orig = umf.nop(S.code, 5)
check(nop_ok == true and type(nop_orig) == "string", "nop returns original bytes")
if nop_ok then
    local filled = umf.read_bytes(S.code, 5)
    check(filled == string.rep("\x90", 5), "nop filled with 0x90")
    check(umf.restore(S.code) == true, "restore from undo ring")
    check(umf.read_bytes(S.code, #leaf) == leaf, "nop exact restore")
end
log("nop: single done")

log("nop: 100-loop")
for i = 1, 100 do
    umf.nop(S.code, 4)
    umf.restore(S.code)
end
check(umf.read_bytes(S.code, #leaf) == leaf, "nop loop restored")
log("nop: 100-loop done")

log("protect + free guards")
local old_prot = umf.protect(S.bytes, 0x100)
check(old_prot ~= nil, "protect returns previous flags", old_prot)
check(umf.protect(0, 4) == nil, "invalid protect refused")
check(umf.free(0) == false, "free(null) refused")
log("protect + free guards done")
mark("section 6 done: detour/nop")
log("section 6: %d checks, %d failed", checks, failed)

-- ── 7. Scans: every type, compare mode, invalid scopes ─────────────────────
mark("section 7 start: scans")
local scan_cases = {
    { t = 0, name = "i8",  v = -128,              a = S.i8  },
    { t = 1, name = "i16", v = -12345,            a = S.i16 },
    { t = 2, name = "i32", v = 0x13371337,        a = S.i32 },
    { t = 3, name = "i64", v = 0x1122334455667788, a = S.i64 },
    { t = 4, name = "f32", v = 3.25,              a = S.f32 },
    { t = 5, name = "f64", v = 2.5,               a = S.f64 },
}
for _, c in ipairs(scan_cases) do
    if c.t == 0 then umf.write_i8(c.a, c.v)
    elseif c.t == 1 then umf.write_i16(c.a, c.v)
    elseif c.t == 2 then umf.write_i32(c.a, c.v)
    elseif c.t == 3 then umf.write_i64(c.a, c.v)
    elseif c.t == 4 then umf.write_float(c.a, c.v)
    else umf.write_double(c.a, c.v) end

    log("scan case %s start", c.name)
    local h, err = umf.scan(c.t, c.v, { base = c.a - 0x20, size = 0x40 })
    check(h ~= nil, "scan " .. c.name, err)
    if h then
        local n = umf.scan_count(h)
        check(n >= 1, "scan count " .. c.name, n)
        local addr = umf.scan_addr(h, 0)
        check(addr ~= nil and addr >= c.a - 0x20 and addr < c.a + 0x20,
              "scan address " .. c.name, hex(addr))
        local v = umf.scan_value(h, 0)
        check(v ~= nil, "scan value " .. c.name)
        local list = umf.scan_results(h, 8)
        check(type(list) == "table" and #list >= 1, "scan_results " .. c.name)

        if c.t == 2 and addr then
            umf.write_i32(addr, c.v + 1)
            local n2 = umf.scan_next(h, 2, c.v) -- increased from the old value
            check(n2 >= 1, "scan_next increased " .. c.name, n2)
            local n3 = umf.scan_next(h, 0, c.v + 1) -- exact new value
            check(n3 >= 1, "scan_next exact " .. c.name, n3)
            umf.write_i32(addr, c.v)
        end

        umf.scan_cancel(h)
        umf.scan_free(h)
    end
    log("scan case %s done", c.name)
    progress()
end

log("scan: invalid scopes")
local bad_scan, bad_scan_err = umf.scan(2, 0, { base = 0, size = 0 })
check(bad_scan == nil and type(bad_scan_err) == "string", "invalid range refused", bad_scan_err)
local missing, missing_err = umf.scan(2, 0, "definitely_not_loaded_12345.exe")
check(missing == nil and type(missing_err) == "string", "missing module scope refused", missing_err)
local bad_type, bad_type_err = umf.scan(99, 0)
check(bad_type == nil and type(bad_type_err) == "string", "invalid scan type refused", bad_type_err)
log("scan: invalid scopes done")

-- Repeated small scans: allocation/free churn.
log("scan: 120-scan churn")
for i = 1, 120 do
    local h = umf.scan(2, 0x13371337, { base = S.i32 - 0x20, size = 0x40 })
    if h then
        if umf.scan_count(h) < 1 then check(false, "scan churn", i); break end
        umf.scan_free(h)
    else
        check(false, "scan churn alloc", i); break
    end
end
log("scan: 120-scan churn done")
mark("section 7 done: scans")
log("section 7: %d checks, %d failed", checks, failed)

-- ── 8. Frame callbacks: limit, teardown, deferred self-removing tick ───────
mark("section 8 start: frame callbacks")
local frame_buf = umf.alloc(0x1000)
local frame_ids = {}
if frame_buf then
    log("frame: registering 8 callbacks")
    for i = 1, 8 do
        local ok, id = pcall(umf.on_frame, function() umf.write_i32(frame_buf, i) end)
        check(ok and type(id) == "number", "on_frame " .. i, id)
        if ok then frame_ids[#frame_ids + 1] = id end
    end
    log("frame: 8 registered, testing limit")
    local ninth = pcall(umf.on_frame, function() end)
    check(ninth == false, "ninth frame callback refused")
    log("frame: limit done, removing callbacks")
    for _, id in ipairs(frame_ids) do
        check(umf.off_frame(id) == true, "off_frame " .. id)
        check(umf.off_frame(id) == false, "off_frame twice " .. id)
    end
    log("frame: callbacks removed")
else
    check(false, "frame scratch alloc")
end

log("frame: arming deferred callback")
local deferred_buf = frame_buf or umf.alloc(0x1000)
local deferred_id
if deferred_buf then
    umf.write_i32(deferred_buf, 0)
    local deferred_ok, deferred_result = pcall(umf.on_frame, function()
        local ticks = (umf.read_i32(deferred_buf) or 0) + 1
        umf.write_i32(deferred_buf, ticks)
        if ticks >= FRAME_TICKS then
            umf.off_frame(deferred_id)
            umf.free(deferred_buf)
            log("frame stress passed after %d frames", ticks)
        end
    end)
    if deferred_ok then
        deferred_id = deferred_result
        log("frame callback armed (id %s); it self-removes after %d frames",
            tostring(deferred_id), FRAME_TICKS)
    else
        check(false, "deferred frame callback", deferred_result)
        umf.free(deferred_buf)
    end
else
    check(false, "deferred frame buffer alloc")
end
mark("section 8 done: frame callbacks")
log("section 8: %d checks, %d failed", checks, failed)

-- ── 9. Scratch-only Lua hook (install path + trampoline allocator) ─────────
mark("section 9 start: scratch hook")
if ENABLE_SCRATCH_HOOK and not _G.__hf_stress_hook_id then
    log("hook: allocating scratch cave")
    local hook_cave = umf.alloc(0x1000)
    if hook_cave then
        log("hook: cave = %s; seeding leaf", hex(hook_cave))
        check(umf.write_bytes(hook_cave, leaf), "hook cave seeded")
        log("hook: calling umf.hook (installs a batch; may freeze threads)")
        local ok, id = pcall(umf.hook, hook_cave, function() return 1 end)
        check(ok and type(id) == "number", "umf.hook installs on a scratch cave", id)
        log("hook: umf.hook returned ok=%s id=%s", tostring(ok), tostring(id))
        if ok then
            local first = umf.read_bytes(hook_cave, 1)
            check(first == "\xE9" or first == "\xFF",
                  "scratch hook target patched", first and string.byte(first))
            _G.__hf_stress_hook_id = id
            log("scratch hook id %s is active; it hooks only a scratch cave", tostring(id))
            log("reload the runtime (Inject runtime again) to release it")
        else
            umf.free(hook_cave)
        end
    else
        check(false, "hook cave alloc")
    end
elseif _G.__hf_stress_hook_id then
    log("scratch hook already installed (id %s); skipping", tostring(_G.__hf_stress_hook_id))
else
    log("scratch hook disabled by ENABLE_SCRATCH_HOOK")
end
mark("section 9 done: scratch hook")
log("section 9: %d checks, %d failed", checks, failed)

-- ── 10. Optional speedhack install/remove (off by default) ─────────────────
mark("section 10 start: speed API")
if ENABLE_SPEED_TEST then
    check(pcall(umf.speed, 1.0), "speed(1.0) installs")
    check(umf.speed_off() == true, "speed_off restores")
else
    check(type(umf.speed) == "function" and type(umf.speed_off) == "function",
          "speed API present (not invoked)")
end
mark("section 10 done: speed API")
log("section 10: %d checks, %d failed", checks, failed)

-- ── 11. Lua engine churn and error paths ───────────────────────────────────
mark("section 11 start: Lua churn")
log("churn: 500 pcall errors")
for i = 1, 500 do
    local ok = pcall(function() error("expected error " .. i) end)
    if ok then check(false, "pcall error path", i); break end
end
log("churn: 500 guarded reads")
for i = 1, 500 do
    local ok = pcall(function() return umf.read_i32(0) end)
    if not ok then check(false, "guarded read pcall", i); break end
end

log("churn: table/string + GC")
local t = {}
for i = 1, 1000 do t[i] = i * 2 end
local sum = 0
for i = 1, #t do sum = sum + t[i] end
check(sum == 1000 * 1001, "table/string churn")
local gc = collectgarbage
if type(gc) == "function" then
    check(pcall(gc, "collect") ~= false, "collectgarbage")
end
mark("section 11 done: Lua churn")
log("section 11: %d checks, %d failed", checks, failed)

-- ── 12. Cleanup ────────────────────────────────────────────────────────────
-- The deferred frame callback owns deferred_buf; the scratch hook owns its cave.
-- Everything else is released here.
mark("section 12 start: cleanup")
log("cleanup: freeing base %s", hex(base))
local cleaned = umf.free(base)
check(cleaned == true, "free scratch page")
if type(gc) == "function" then pcall(gc, "collect") end
log("cleanup: base freed")
mark("section 12 done: cleanup")
last_section = "done"
_G.__hf_last_section = "done"
_G.__hf_stress_checks = checks
_G.__hf_stress_failed = failed

log("HEAVY LUA STRESS: %s — %d checks, %d failed",
    failed == 0 and "PASS" or "FAIL", checks, failed)
if failed > 0 then
    log("HEAVY LUA STRESS: inspect earlier FAIL lines above")
end
