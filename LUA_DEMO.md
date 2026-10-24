# Hexforge Lua — Hands-On Power Demo

This guide shows what the **injected Lua engine** can do and exactly how to use it.
Lua runs *inside* the target process (via `umf_runtime.dll`), so it can read/write
memory directly, scan byte patterns, patch code, and hook functions — the things
the external tool can't do from outside.

> Use the point-and-click tabs for simple value cheats. Reach for Lua when you
> need logic, reload-safe addresses, all-weapon/code-level cheats, or hooks.

---

## 1. When (and why) to use Lua

| Situation | External tool | Lua (injected) |
|---|---|---|
| Freeze one value you found | ✅ Trainer/Watch | ✅ overkill |
| Change ammo for **all** weapons | ❌ (per-value only) | ✅ NOP the shared decrement |
| God mode (ignore all damage) | ⚠️ freeze HP | ✅ hook `TakeDamage`/`IsDead` to return 0 |
| Address that moves each launch | ⚠️ pointer scan | ✅ `module_base + offsets` or `aob` at runtime |
| React to game state / conditional cheats | ❌ | ✅ full scripting |
| Intercept a function, read its args | ❌ | ✅ `umf.hook` |

Rule of thumb: **values → external tool; code/behaviour → Lua.**

---

## 2. Setup (one time)

1. Build so `umf_runtime.dll` sits next to `hexforge_tool.exe` (it does after a normal build).
2. Run `hexforge_tool.exe` **as admin**.
3. Left panel: pick the game → **Attach**.
4. Left panel: **Inject runtime** (loads `umf_runtime.dll` into the game). The process shows a green `[runtime]` tag.
5. Open the **Runtime** tab → **Connect to runtime**.
6. Pick a **snippet** from the dropdown → **Load snippet** → **Run Lua**. Output shows in Response; `umf.log(...)` lines show in the Runtime log stream.

If "Connect" is greyed out, you haven't injected yet (step 4).

---

## 3. API reference (what the sandbox exposes)

Addresses can be plain integers (e.g. `0x1D9C90A12AC`) or the value returned by
`umf.resolve` / `umf.aob` / `umf.module_base`. All reads/writes are **fault-guarded**:
a bad address returns `nil`/`false` instead of crashing the game.

```
-- discovery
umf.module_base(name)         -> integer base of a loaded module ("re3.exe"), or nil
umf.resolve(module, export)   -> address of an exported function
umf.aob(pattern [, module])   -> address of first byte-pattern match, or nil
                                 pattern: "48 8B ?? C3 90"  (?? = wildcard)

-- read (return number, or nil on fault)
umf.read_i8/read_i16/read_i32/read_u32/read_i64(addr)
umf.read_float(addr)   umf.read_double(addr)
umf.read_bytes(addr, n)       -> string of n raw bytes

-- write (return true/false; auto-handles page protection)
umf.write_i8/write_i16/write_i32/write_i64(addr, value)
umf.write_float(addr, value)  umf.write_double(addr, value)
umf.write_bytes(addr, string)
umf.nop(addr, len)            -> fill len bytes with 0x90 (NOP)

-- hooks
umf.hook(addr, function(a,b,c,d) ... end)   -- intercept a function
umf.call_original(a,b,c,d)                  -- call the original from inside a hook

-- code caves / assembling / detours  (NEW)
umf.alloc(size [, nearAddr])  -> address of a fresh RWX, NOP-filled block.
                                 Pass nearAddr to keep it within +-2GB of a
                                 patch site so a 5-byte jmp can reach it.
umf.free(addr)                -> release a block from umf.alloc
umf.assemble(text [, atAddr]) -> machine-code string for one or more
                                 newline-separated instructions, or nil+error.
                                 Pass atAddr: jmp/call are address-relative.
umf.detour(at, dest)          -> write a jump at `at` to `dest`; returns the
                                 ORIGINAL bytes (keep them to undo). Uses a
                                 5-byte E9, or a 14-byte FF/25 if dest is far.
umf.protect(addr, size)       -> make a range RWX; returns the old flags

-- misc
umf.log(text)                 -- prints to the Runtime log stream
```

Sandbox limits: no `os`/`io`/`debug`/`ffi`, text-only `load`, 64 MB memory cap,
100M-instruction budget per run (so an accidental infinite loop can't hang the game).

---

## 4. Demo 1 — Hello / read a value

```lua
local base = umf.module_base("re3.exe")
umf.log(string.format("re3.exe base = %X", base))

-- read the ammo address you found in the Scanner:
local ammo = 0x1D9C90A12AC
umf.log("ammo = " .. tostring(umf.read_i32(ammo)))
```

Run it; the Runtime log shows the base and the current ammo. This proves the
script is live inside the game.

---

## 5. Demo 2 — Write / give yourself ammo

```lua
local ammo = 0x1D9C90A12AC
umf.write_i32(ammo, 999)
umf.log("now = " .. tostring(umf.read_i32(ammo)))
```

Same as the Scanner's Set, but scriptable. Note: if the game clamps on reload
(the 444→60 case), freezing or a code patch is better — see Demo 4.

---

## 6. Demo 3 — Reload-safe address (no hard-coded pointer)

Hard-coded addresses change every launch (ASLR). Compute it at runtime instead:

```lua
-- Option A: module base + static offsets (from the Pointer Scan tab)
local base = umf.module_base("re3.exe")
local p    = umf.read_i64(base + 0x0234ABC0)   -- *(base+offset)
local hp   = p + 0x58                           -- + field offset
umf.write_float(hp, 100.0)
umf.log("HP set via pointer path")

-- Option B: AOB signature (survives game updates)
local hpAddr = umf.aob("F3 0F 10 86 ?? ?? ?? ?? 0F 2F", "re3.exe")
if hpAddr then umf.log(string.format("found near %X", hpAddr)) end
```

This is the robust way to ship a cheat: find the **pattern/path once**, resolve at runtime.

---

## 7. Demo 4 — All-weapon infinite ammo (code patch) ⭐

This is the one the per-value freeze can't do. Steps:

1. In the external tool: Scanner → find your **pistol** ammo address.
2. **Find Writes** tab → paste that address → **Start watching** → fire once.
   It catches the instruction that decrements ammo, e.g. `sub [rcx+0x40], eax`.
3. Click **Disasm** on that hit → read the instruction bytes (e.g. `29 41 40`).
4. Turn the operand into a wildcard to make a stable signature: `29 41 ??`
   (optionally add a few following bytes for uniqueness).
5. Script it:

```lua
-- NOP the shared "ammo -= used" so NO weapon ever loses ammo.
local site = umf.aob("29 41 ?? 48 8B")   -- your signature from Disasm
if site then
  umf.nop(site, 3)                        -- 29 41 40  is 3 bytes
  umf.log(string.format("patched ammo decrement @ %X", site))
else
  umf.log("pattern not found - re-check the signature")
end
```

Because every weapon runs the *same* instruction, one NOP = infinite ammo for
all of them. (In the Disasm tab the same NOP has a one-click **Revert**; from Lua
you'd `umf.write_bytes` the original bytes back.)

---

## 8. Demo 5 — God mode via return-override hook ⭐

Instead of freezing HP, make the damage/death function do nothing:

```lua
-- Find the function start (from Disasm / a tutorial signature).
local fn = umf.aob("48 89 5C 24 08 57 48 83 EC 20")
if fn then
  umf.hook(fn, function(a, b, c, d)
    -- Don't call the original. Just return 0 (= "no damage" / "not dead").
    return 0
  end)
  umf.log("god mode hook installed")
end
```

`umf.hook` redirects the function to your Lua callback. Returning without calling
`umf.call_original` means the real logic never runs — the cleanest god mode.

---

## 9. Demo 6 — Intercept + call original (observe/modify)

```lua
local fn = umf.resolve("user32.dll", "MessageBoxA")
umf.hook(fn, function(hwnd, text, caption, typ)
  umf.log("MessageBoxA was called")
  -- read the C string argument:
  umf.log("text = " .. (umf.read_bytes(text, 32) or "?"))
  return umf.call_original(hwnd, text, caption, typ)  -- let it proceed
end)
```

This pattern — log/modify arguments, then call the original — is how you learn
what a game function does and tweak it without breaking it.

---

## 10. Workflow that ties it together

```
Scanner (find value)
   └─ Find Writes (catch the instruction)
         └─ Disasm (read bytes, make an AOB signature, test NOP + Revert)
               ├─ Auto Asm tab  (right-click -> "Create code cave here")  ← no code
               └─ Runtime/Lua   (umf.aob + umf.alloc/assemble/detour)     ← scripted
```

Prototype in the tabs, then "graduate" the finding into a Lua script that is
reload-safe and shareable as a mod.

---

## 10a. Demo 7 — Code cave (the auto-assembler, in Lua) ⭐⭐

NOP-ing an instruction *removes* game logic. A **code cave** *replaces* it: you
allocate your own memory, run whatever you want there, then jump back. That is
how professional trainers do "all weapons", "unlimited X" and "one-hit kill".

> Prefer the **Auto Asm tab** for this (it does the same thing with no code, and
> its Disable restores everything). Use Lua when you want it inside a mod script.

```lua
-- 1. find the instruction that writes the value (Find Writes -> "Make AOB")
local site = umf.aob("29 41 ?? 48 8B")
if not site then umf.log("pattern not found"); return end

-- 2. len MUST cover WHOLE instructions and be >= 5 (the jmp needs 5 bytes).
--    Read it off the Disasm tab. Too small = you split an instruction and the
--    game crashes. The Auto Asm tab computes this for you.
local len  = 8
local orig = umf.read_bytes(site, len)   -- the REAL bytes, never retyped by hand
if not orig then umf.log("cannot read the site"); return end

-- 3. a cave close enough for a 5-byte jmp
local cave = umf.alloc(256, site)
if not cave then umf.log("alloc failed"); return end
if cave - (site + 5) > 0x7FFFFFFF or (site + 5) - cave > 0x7FFFFFFF then
  umf.log("cave too far for a 5-byte jmp"); umf.free(cave); return
end

-- 4. cave = [your logic][original instructions][jmp back to site+len]
local body, err = umf.assemble("mov dword ptr [rcx+14], 999", cave)
if not body then umf.log("asm error: " .. err); return end
local tail = cave + #body + #orig
local back = umf.assemble(string.format("jmp 0x%X", site + len), tail)
umf.write_bytes(cave, body .. orig)
umf.write_bytes(tail, back)

-- 5. redirect the game, then pad the remainder of the overwritten instruction
umf.detour(site, cave)
if len > 5 then umf.nop(site + 5, len - 5) end

umf.log(string.format("cave %X at %X (%d bytes)", cave, site, len))
-- to undo:  umf.write_bytes(site, orig); umf.free(cave)
```

Three rules that make caves reliable:
1. **Keep the original instructions** (the copied `orig` bytes) unless you deliberately
   want to remove them — otherwise you break whatever else that code did.
2. **Patch whole instructions, at least 5 bytes.** The jump needs 5. If the
   instruction is shorter, include the next one(s); if it is longer, `nop` the
   remainder and return to `site + len`. Getting this wrong is the #1 cause of a
   crash-on-trigger. (Auto Asm's "Create code cave here" does the arithmetic.)
3. **Don't copy a relative `jmp`/`call`/`jcc` into the cave.** Its `rel32` is
   relative to its original address, so it will point somewhere wrong once moved.
   Pick a patch site made of non-relative instructions, or re-write the branch
   with an absolute target inside the cave.

---

## 11. Safety / notes
- Lua writes go through page-protection changes automatically; reads/writes are fault-guarded.
- The sandbox blocks file/OS access and caps CPU/memory, so a bad script fails safely.
- Hooks and patches are **in-process** — only after **Inject runtime**. They persist until the game closes or you revert them.
- Only use on software you own / are authorized to modify. Don't touch anti-cheat-protected online games.

---

## 12. "Inject runtime" / "Connect" — why it failed before, and the fix (plain words)

Earlier, **Inject** and **Connect** never worked and the Log showed a DLL error. Two reasons, both now fixed:

1. **The runtime needed helper DLLs the game couldn't find.** `umf_runtime.dll` uses `Zydis.dll`, `lua.dll`, and the C-runtime DLLs. When injected into a game, Windows looked for them next to the *game*, not next to Hexforge, so loading failed. **Fix:** at inject time the tool now adds Hexforge's own folder to the game's DLL search path, and the build copies the C-runtime DLLs next to `umf_runtime.dll`. So all helpers are found.
2. **Nothing started inside the game.** Even when the DLL loaded, it just sat there — it never opened its control pipe, so **Connect** had nothing to talk to. **Fix:** the DLL now has a start function (`umf_runtime_start`) that the tool runs right after loading; it boots logging + the pipe server. Then **Connect** finds it.

**So now:** Attach → **Inject runtime** (the process gets a green `[runtime]` tag) → open **Runtime** → **Connect to runtime**. If it still fails:
- Run Hexforge **as admin** (right-click → Run as administrator).
- Make sure `umf_runtime.dll` plus `lua.dll`, `Zydis.dll` and the `*.dll` CRT files are in the **same folder** as `hexforge_tool.exe` (a normal build puts them there).
- Don't try it on an **online/anti-cheat** game — that's blocked on purpose.

---

## 13. Full test — check everything works (simple step-by-step)

Do these in order. Each step says what to click and what you should see. You need a
simple offline game or app to attach to (e.g. a single-player game). Run Hexforge **as admin**.

### A. Engine self-test (automatic, no game needed)
1. Build, then run `build\Debug\umf_test.exe`.
   - **Expect:** the last line says `546 checks, 0 failed` (current checkpoint).
   - This now includes an **x64 assembler suite**: every encoding is decoded back
     with Zydis and compared, and several snippets are *executed* in RWX memory
     to prove the bytes are real, working code — including `shl`/`imul`/`idiv`/
     `cmov` and a `pushad`/`popad` register-preservation test.
1b. Run the tool's own self-test (no game needed, writes a report file):
   ```
   build\Debug\hexforge_tool.exe --selftest
   type build\Debug\hexforge-selftest.txt
   ```
   - **Expect:** 101 lines all `[ ok ]` and `0 failed`. It allocates a scratch page,
     detours it into a code cave, checks the emitted bytes, then Disables and
     verifies the original bytes came back and the cave was freed. It also covers
     relocation safety and the full `kind=2` trainer-export path
     (serialize → parse → arm → disarm).

### B. Attach + value cheat (Scanner)
2. Left panel → type the game name → click it → **Attach**.
   - **Expect:** top bar shows `attached pid ####`.
3. **Scanner** tab → search = **Value**, type `int32`, value = your ammo number → **First Scan**.
   - **Expect:** "Results: N matches".
4. Shoot once in-game → set compare to **decreased** → **Next Scan**. Repeat until a few rows remain.
   - **Expect:** the count drops each time.
5. In a result row type a number in **new value** and click that row's **Set**.
   - **Expect:** the in-game number changes immediately.

### C. Unknown-value + AOB + text
6. Click **Reset** → **First Scan (unknown)** → change value in-game → **Next Scan (decreased)** a few times.
   - **Expect:** it narrows down even though you never typed the number.
7. Switch search = **AOB pattern**, type a few hex bytes with `??`, **Scan AOB**.
   - **Expect:** some matches (byte signature search works).
8. Switch search = **Text string**, type a word you know is in the game (tick **UTF-16** for most games), **Scan text**.
   - **Expect:** matches with addresses.

### D. Watch / Hex / Struct
9. Right-click a result → **Add to Watch** → open **Watch** tab.
   - **Expect:** the value updates live; tick **Freeze** and it stops changing in-game.
10. Right-click a result → **Browse in Hex** → tick **Live** in the **Hex** tab.
    - **Expect:** changing bytes flash red; the Data Inspector shows int/float/double. Click a byte → edit → **Write byte** changes it in-game.
11. Put an address in **Struct** tab.
    - **Expect:** a live table of offsets as int/float/pointer.

### E. Pointer scan
12. Right-click a result → **Pointer scan** → pick **Normal** preset → **Scan**.
    - **Expect:** some chains, each with a green **resolves** address. (Restart the game, re-attach, Scan again — a good chain still resolves.)

### F. Find Writes + Disasm patch (all-weapon trick)
13. **Find Writes** tab → paste your ammo address → **Start watching** → fire once in-game.
    - **Expect:** one or more instruction rows appear (count goes up as you fire). Click **Stop**.
14. Click **Disasm** on a hit row → right-click the highlighted instruction → **NOP this instruction**.
    - **Expect:** it appears under **Patches**; ammo stops going down for **all** weapons. Click **Revert** to undo.

### F2. Auto Assembler — code cave (the new pro feature)
14a. Still in **Disasm** on that instruction: right-click → **Create code cave here**.
    - **Expect:** the view jumps to the new **Auto Asm** tab, pre-filled with a
      complete script: `alloc(newmem, 256, "game.exe"+OFFSET)`, a `newmem:` block
      containing your original instruction, the `jmp newmem` at the patch site,
      and `returnhere:`. Any leftover bytes are already `nop`-padded.
    - If the region held a relative `jmp`/`call`, it is re-emitted as
      `call 0x<absolute>  // was ... (relocated)` — copying those bytes verbatim
      would have jumped to the wrong place. A RIP-relative operand is flagged
      `// UNSAFE TO MOVE` instead; don't enable that one blindly.
14b. Click **Check (no writes)**.
    - **Expect:** green `check passed - script assembles cleanly (nothing written)`
      and a list of what it *would* do. The game is untouched at this point.
14c. Edit the `newmem:` block to do something, e.g. force the value instead of
     decrementing it — replace the original-instruction line with
     `mov [rcx+14], 999` (use the register/offset your instruction actually used),
     then **Enable (apply)**.
    - **Expect:** `enabled: cave ...`, a toast, and the script listed under
      **Active scripts** with its cave/patch counts. In-game the behaviour changes
      for **every** weapon/entity that runs that code.
    - For anything more than a single store, wrap your logic in `pushad` / `popad`
      so you can't clobber a register the game still needs.
14d. Click **Disable** on that row.
    - **Expect:** the row disappears and the game behaves normally again (original
      bytes restored, cave freed). Nothing should crash.
14e. Try a deliberately broken line (e.g. `mov qqq, 1`) and **Check**.
    - **Expect:** a red error naming the problem **and the source line number** —
      and nothing written to the game.

### F3. Ship the cave as a trainer (the full pipeline)
14f. With a working script in **Auto Asm**, click **Add to Trainer**.
    - **Expect:** jumps to the **Trainer** tab with a new row tagged `script`
      (purple) and state `off`.
14g. Tick **Freeze** on that row, then assign a hotkey (F1–F12).
    - **Expect:** state flips to `ON`, the cheat takes effect, and the hotkey
      toggles it while you're in-game.
14h. **Save** the table, then **Export Trainer (.exe)** and run the exported file
     on its own (no Hexforge).
    - **Expect:** the standalone trainer attaches, and ticking the cheat applies
      the whole code cave by itself. This is the end of the pipeline:
      **Find Writes → Disasm → Auto Asm → Trainer → Export.**
14i. Close the game and restart it while the exported trainer stays open.
    - **Expect:** it shows `waiting for ... to start`, re-attaches, and a ticked
      cheat **re-applies** itself to the new process.

### F4. Ship a pointer-chain value cheat
14j. In **Pointer Scan**, choose the value type and click **Add to Trainer** on a
     resolving path. Set its value, freeze mode and hotkey in the Trainer tab.
     The `i` popup shows the saved module/root/hops; the address is resolved live.
14k. Save/export the table, then restart the same game version with the
     standalone trainer open. A valid path re-resolves; an unavailable path shows
     `paused` and does not write to its old address. A ticked freeze resumes when
     the path becomes valid again.

Green means readable memory, not proof of the intended object. Validate paths
against a fresh known value after restarting. See `TEST_REPORT.md` Phases 29-30
for the full new checkpoint matrix.

### G. Trainer + export
15. Right-click a result → **Add to Trainer** → **Trainer** tab. Set **Value**, **Mode** (Toggle), tick **Freeze** or assign a **Hotkey (F1)**.
    - **Expect:** Freeze/hotkey changes the value live in-game.
16. Click the row's **i** → type a note and pick a **freeze mode** (e.g. "No less than").
    - **Expect:** with floor mode, the value never drops below your number but can rise.
17. Fill **title**, **author**, **ver**, optional **GitHub/Discord**, click **Browse** to pick a cover image → **Export Trainer (.exe)**.
    - **Expect:** `"<title>.exe"` is created next to the tool; status says "+image" if you added one.
18. Run that exported `.exe` (as admin) while the game is open.
    - **Expect:** a FLiNG-style window with your logo, the cover image, GitHub/Discord buttons, your cheats with editable **Value** boxes, and your author/version in the footer. Hotkeys work in-game.

### H. Settings / Log
19. **Settings** tab → click an accent color.
    - **Expect:** the theme changes instantly and is remembered next launch (saved to `hexforge.ini`).
20. **Log** tab → type in the filter, toggle autoscroll, click **Save to file**.
    - **Expect:** filtered colored lines; a `hexforge-log.txt` appears next to the exe.

### I. Runtime + Lua (the injected engine)
21. Left panel → **Inject runtime** → the process shows green `[runtime]`.
    - **Expect:** no DLL error in the Log (see §12 if it fails).
22. **Runtime** tab → **Connect to runtime**.
    - **Expect:** the mitigations/hooks/process buttons become active.
23. Pick snippet **"Module base + read"** → **Load snippet** → edit the module name to your game → **Run Lua**.
    - **Expect:** the Runtime log prints the base address and a value.
24. Snippet **"Write a value"** → put your ammo address → **Run Lua**.
    - **Expect:** ammo changes (Lua wrote it from inside the game).
25. **Quick hook**: paste a function address, set **returns = 0**, **Install hook** (or run the god-mode snippet).
    - **Expect:** "hook installed" in the response; the hooked behaviour changes (e.g. no damage). Click **Hooks** to list it.
26. Snippet **"Code cave (alloc + assemble + detour)"** → **Load snippet** → replace the
    AOB with your real signature from **Find Writes → Make AOB** → **Run Lua**.
    - **Expect:** the Runtime log prints `cave XXXX installed at YYYY`, and the
      cheat takes effect. This is the scripted twin of the Auto Asm tab.

If every step behaves as described, the whole tool — scanner, trainer, exported trainer, debugger features, the auto assembler, and the Lua engine — is working end to end.
