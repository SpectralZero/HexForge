# Hexforge — Status Report

_Native memory + injection toolkit (external scanner/trainer tool + injectable runtime engine)._
_Last updated: 2026-12-01._

---

## 0. TL;DR

- **Build:** VS 2022 + vcpkg. Configure/build the `build/` dir (preset `x64-debug`). Targets: `hexforge_tool.exe` (the app), `hexforge_trainer.exe` (the exported-trainer runner), `umf_runtime.dll` (injectable engine), `umf_test.exe` (engine tests).
- **Engine tests:** `569 / 569` passing, including integer/truncation rejection, decode/execution tests and actual Lua error propagation.
- **Tool self-test:** `hexforge_tool.exe --selftest`: **839 checks, 0 failed**, exit code 0. Includes A1/A2 input, typed-byte, page/cache recovery, lifecycle, concurrency and CFG regressions.
- **Headless data/backend tests:** `hexforge_data_test.exe`: **343 checks, 0 failed**. These are included in the tool suite, not an extra unique 343. All **9 Debug targets** build.
- **Latest working-tree milestone (2026-12-01):** a real pre-attach debug-register baseline was added and the debugger Stop/Retry release path repaired (restore-then-resume guard, late owned `#DB` acknowledged instead of forwarded, churn-tolerant post-disarm capture, DR7 reserved-bit masking). Synthetic controller **402/0**, patch admission **432/0**, model-only injection **151/0**, all exit 0; all **14** declared Debug targets build. The owned native debugger fixture is **9/10 runs green (855/0)** with a remaining ~1/10 late-`#DB` churn race, so A3 is not certified. Engine/encoder/elevated-GUI totals below are historical and were not re-run. No commits or pushes were made.
- **Build recovery:** the old temporary vcpkg directory is gone. The verified Debug build uses packages already installed in `build/vcpkg_installed`; see `HANDOFF.md` for the configure command.
- **Run:** close any open window, then launch `build\Debug\hexforge_tool.exe` (asks for admin — needed to read/write other processes).
- **Recent focus:** **Auto Assembler + code caves**, then Phase 1: cave **relocation safety**, a fuller instruction set with `pushad`/`popad`, and **cave scripts exportable as trainer cheats** (`kind=2`) — the pipeline now runs Find Writes → Disasm → Auto Asm → Trainer → Export. Phase 2: background **pointer scan** with `.ptrmap` save/revalidate, an **AVX2** scan fast path (proven identical to scalar), and scanner paging. Phase 3: the **Struct** tab became a ReClass-style named-field dissector with RTTI class detection and `.hxs` layouts.


---

## 1. What is Hexforge (architecture)

Two halves that work independently:

### 1a. `hexforge_tool.exe` — the external tool (no injection required)
A Win32 + Dear ImGui + D3D11 app that opens a target process with `OpenProcess` and uses `ReadProcessMemory` / `WriteProcessMemory`. This is the Cheat-Engine-style part: scan, edit, freeze, pointer-scan, disassemble, build trainers. **It never injects anything to do its core job** — safest mode.

Key source files (`tool/`):
| File | Role |
|---|---|
| `app.cpp` | All UI/tabs, scan orchestration, trainer table, wizard, export, `--selftest` |
| `backend.cpp/.hpp` | Process list, attach, read/write, scan engine (parallel + AVX2), regions/modules, pointer scan, code-cave allocation (`alloc_exec`), code-site AOB resolver, disasm (Zydis) |
| `autoasm.cpp/.hpp` | **Auto assembler**: CE-style script → code caves + code patches, with exact revert |
| `trainer.hpp/.cpp` | Shared cheat model + `.hexforge` format + single-file overlay embed |
| `trainer_runner.cpp` | The standalone trainer window that gets exported |
| `ipc.cpp/.hpp` | Talks to the injected runtime over a named pipe |
| `hexforge.rc` / `hexforge.ico` | App icon (resource `101`) |

Shared with the engine:

| File | Role |
|---|---|
| `include/umf/umf_asm.h`, `src/mem/umf_asm.c` | **Dependency-free x64 instruction encoder** (compiled into the tool, the runtime DLL and the test harness). Verified against Zydis. |

### 1b. `umf_runtime.dll` — the injectable engine (optional, advanced)
A C engine you inject into a target for in-process power: inline/IAT/vtable/EAT hooks, a Lua sandbox, a mod loader, a DX11/GDI overlay, AOB scanning, mitigations. The tool's **Runtime** tab talks to it over IPC. The current engine suite contains 569 checks.

---

## 2. What's DONE

### 2.1 Stability
- **Fixed the Scanner crash on First/Next Scan** (`vector subscript out of range`). Root cause: the background scan thread rewrote the results vector while the UI thread read it. Fixes:
  - Scans run on a **worker thread** with a progress bar + **Cancel** (window never freezes).
  - Results are guarded by a mutex; the UI iterates a **private snapshot** (`result_count()` / `results_snapshot()`), never a live reference. Immune to the resize race.
- **Crash log + minidump:** `hexforge.log` and `hexforge-crash.dmp` are written next to the exe.

### 2.2 Scanner (the part you already liked)
- Types: int8/16/32/64, float, double. Compare: exact / increased / decreased / changed / unchanged.
- **Unknown-value scan** ("I don't know the number", then narrow by up/down/changed).
- **Writable-only** filter.
- Results: live value column; right-click → Add to Trainer / Edit value / Hex / Disasm / Pointer scan / Copy.
- **Live writes with no trainer:** per-row **`Set`** pokes the "new value" into that single address; right-click **Edit value** opens a write popup; **Apply to all results** writes every match.

### 2.3 Trainer (the tool tab)
- Table: Name, Address, Type, Current (live), Value (editable), **Mode**, Freeze, **Hotkey (F1–F12)**, Set/`i`/X.
- **Mode = Toggle** (hotkey flips Freeze on/off = god mode / infinite) or **Set once** (hotkey writes the value one time).
- **Per-cheat Note** (the `i` button): a short tip (e.g. "game caps this at 60") saved with the cheat and shown in the exported trainer as a hover `(i)`.
- Save / Load `.hexforge` (text format, human-readable).
- Change an amount by editing **Value + Set** — no need to create a new cheat.

### 2.4 Trainer Wizard (guided, for non-experts)
Pick Health/Money/Ammo/Speed/Other → enter the in-game number (or "I don't know") → change it in-game and click It went DOWN/UP/CHANGED/SAME → when few remain, **Make cheat** drops it into the Trainer and jumps there.

### 2.5 Standalone trainer export (the FLiNG-style feature)
- **Export Trainer (.exe)** copies the prebuilt `hexforge_trainer.exe` and appends your table as a file **overlay** (no compiler needed on the user's machine). Shareable single file.
- The exported trainer:
  - Auto-finds the game by process name and attaches (keeps waiting if not running).
  - FLiNG-style window: logo, glitch title, left panel (cover image + GitHub/Discord), right panel (cheat table).
  - **Editable Value box per cheat + live "Now" column** — change ammo/money at runtime, no re-export.
  - Toggle = freeze checkbox; Set once = Activate; hotkeys work in-game.
  - **Embedded cover image** (PNG/JPG) decoded with WIC and shown in the left panel.
  - **GitHub/Discord buttons** open the author's URLs (baked in at export), with drawn glyph icons.
  - Per-cheat **notes** shown as `(i)` tooltips.
- Overlay format: `v1` (text only) and `v2` (text + image), both readable; back-compatible.

### 2.6 Other tabs
- **Hex:** `Live` re-read with changed-byte highlighting + **Data Inspector** (int/uint/float/double/ptr at once) — the tool for telling steady values from fast ones.
- **Memory Map:** color-coded by protection (exec/write/read/guard) + writable-only filter + click to jump to Hex.
- **Modules:** DLLs with base/size; click to Hex.
- **Scanner speed:** parallel (one worker per core) + 16 MB batched reads + `memchr`
  skip, and an **AVX2 fast path** for int32/float exact scans (8 elements per
  instruction, prefilter + exact re-check, proven identical to the scalar path by
  `--selftest`).
- **Pointer Scan:** background worker with progress/Cancel, up to 5000 chains,
  save/load `.ptrmap`, Revalidate, and an "only working" filter — the cross-session
  workflow for finding genuinely static paths.
- **Disasm:** Zydis disassembly at an address.
- **Auto Asm:** the auto assembler (see 2.8).
- **Runtime:** mitigations, hooks/mods lists, sandboxed Lua + live log (only after Inject).
- **Log:** in-UI timestamps, text filter, severity colors, autoscroll, Copy/Save.
- **Help:** per-tab explanations + recipes.

### 2.8 Auto Assembler + code caves (the pro feature)
The thing that separates a value editor from a real trainer maker: **change the
code, not one value**. One patch then covers every weapon/entity that runs it.

- **Dependency-free x64 encoder** (`umf_asm.c`). No Keystone/LLVM needed. Covers
  what cheat scripts actually use: `mov/lea/add/sub/and/or/xor/cmp/test/inc/dec/
  neg/not`, `push/pop`, `jmp/call/j<cc>`, `movzx/movsx/movsxd`, SSE scalar
  (`movss/movsd/addss/.../comiss`), and `db/dw/dd/dq`. Unsupported forms produce
  a **clear error with the line number** instead of wrong bytes.
- **Correctness:** every encoding is decoded back with **Zydis** and compared in
  `tests/test_asm.c`, and several snippets are **executed** in RWX memory
  (`mov eax,1234; ret` → must return 1234; `mov rax,rcx; add rax,rdx` → 42;
  memory load/store; a taken `jmp`; a `movss` float round-trip).
- **Code caves:** `alloc(name, size, nearAddress)` allocates **within ±2GB** of the
  patch site (probing free regions outward) so the detour is a clean 5-byte `E9`.
  A far cave still works via a 14-byte `FF /25` indirect jump.
- **CE-style script:** `[ENABLE]`/`[DISABLE]`, `alloc`, `label`, `define`, origin
  lines (`"game.exe"+1A2B3C:`, `0xADDR:`, `newmem:`), and forward label references
  resolved by repeating the layout pass until addresses stabilize.
- **Safety:**
  - **Check (no writes)** fully validates the script — allocations, labels, branch
    reach, every encoding — and writes **nothing** to the game.
  - Caves are written **before** the detour, so the game can never jump into a
    half-built cave.
  - Original bytes are captured before each patch; **Disable** restores them
    exactly (reverse order) and frees the caves.
  - A branch that cannot reach its target is **refused** with advice, not truncated.
- **Zero-typing path:** **Find Writes → Disasm → right-click → "Create code cave
  here"** generates a complete working script for that instruction, automatically
  growing the patch region to ≥5 bytes and `nop`-padding the remainder.

### 2.7 Branding
- New **multi-resolution `hexforge.ico`** (256/128/64/48/32/24/16) generated from `hex.png`. One icon drives the app window, taskbar, Explorer, desktop shortcut, **and** the in-trainer logo (the runner loads icon `101` as a texture). Master art kept at `tool/hexforge.png` (512²).
- Studio/Tauri fully removed earlier; re-verified: zero references.

---

## 3. Your questions, answered

### 3.1 "Why does my infinite ammo only affect the pistol, but real trainers affect all weapons?"
Because you froze **one weapon's ammo counter** — a single memory location that belongs to that specific weapon/instance. The sniper, shotgun, etc. each have **their own** ammo field (often inside their own object/struct). Freezing one address only locks that one.

Real "all-weapons infinite ammo" is almost always done at the **code level**, not per-value:
- The game has a shared routine like `ammo -= cost` (or `DecrementAmmo(weapon)`), executed for **every** weapon.
- Trainers **hook that instruction/function** (or NOP the subtract, or force the "cost" to 0, or make the function return early). Now **no** weapon loses ammo — one patch covers all.

Two ways to get there in Hexforge:
1. **Find what writes to the ammo address** → it points you at the shared decrement instruction → **NOP/patch** it. (This "find what writes" + patch feature is the top item in §5 — not built yet.)
2. **Pointer/struct approach:** if all weapons share a struct layout, find the ammo **offset** and a base pointer, then freeze each, or script it in Lua.

Short version: per-value freeze = per-weapon. Code patch/hook = all weapons. The code-patch path is the next big feature.

### 3.2 "I set ammo to 444 but after reload it became 60 — bug?"
No — that's the **game clamping**. Current ammo and magazine capacity are separate values; reload runs `current = min(reserve, magCap)` and clamps to 60. To make it stick: **Freeze** the ammo (the tool rewrites it every frame so firing never lowers it), or also raise the **magazine-capacity** value. Values the game re-validates each action need Freeze, not a one-time Set. (You can capture exactly this as a per-cheat **Note** now.)

### 3.3 "What about normal apps, not games?"
Everything the scanner/trainer does is process-agnostic — it works on any Win32/x64 process. Useful, legitimate things:
- **Automation/QA:** drive or inspect an app's state, script repetitive actions, build test harnesses.
- **Debugging/research:** inspect live structures, watch a value change, dump a memory region, diff two regions.
- **Accessibility / personalization:** force a window value, keep a setting pinned, tweak UI counters.
- **Education:** see how programs lay out memory, how pointers/structs work, how patching changes behavior.
- **Localization / modding of non-game apps:** find and replace strings in memory.
- **Reverse-engineering practice:** disassemble around an address, follow pointers, understand control flow.

Caution: respect each app's license/ToS and the law. Don't tamper with other people's software, anti-cheat-protected online games, or licensing you don't own. The tool is for software you own or are authorized to analyze.

Planned app-focused helpers (see §5): string search/replace, byte-pattern (AOB) scan, struct dissector, scriptable watchers, snapshot/compare.

### 3.4 "Lua — I never tested it. When and why?"
Lua runs **inside the target** via the injected `umf_runtime.dll` (Runtime tab → Inject). Use the point-and-click tool for simple value cheats; reach for Lua when you need **logic the UI can't express**:
- **Reload-safe cheats:** compute an address from `moduleBase + AOB + offsets` at runtime (survives game restarts/updates) instead of a hard-coded address.
- **Conditional/structured cheats:** "if in combat, lock HP; else let it regen", loops over an array of weapons, apply to a whole struct.
- **Function hooks:** intercept a game function and **force a return value** (e.g. `IsDead()` → always false) — the clean way to do god mode / all-weapon ammo.
- **Overlays & notifications:** draw an in-game overlay, toast messages.
- **Batch discovery:** script AOB scans, list modules/exports, dump strings.

Best practice: prototype an address in the external tool, then "graduate" it to a Lua script when you want it robust and shareable as a mod. It's the advanced tier — most game cheats don't need it, most real **mods** do.

---

## 4. The exported trainer — authoring checklist
Before clicking **Export Trainer (.exe)**:
1. Attach to the game (so the trainer knows the process name).
2. Build your cheats; set each **Mode** and **Value**; add **Notes** (the `i`) for caps/quirks like the ammo→60 note.
3. Set **title**, optional **GitHub**/**Discord** URLs, and an optional **cover image** path (png/jpg).
4. Export → a single `<Title>.exe` appears next to the tool. Share it. Users just run it and press hotkeys.

---

## 5. What's LEFT — prioritized roadmap (what mod creators actually need)

Ordered by impact. This is the "don't make me list features" backlog, drawn from what Cheat Engine / x64dbg / ReClass / FLiNG / WeMod / BepInEx provide.

> **Update (latest passes): P0 1–4, P1 5–9, P2 10–11, P3 14–19 are now DONE, the injection/runtime path is fixed, and the Auto Assembler + code caves (the #1 remaining pro feature) is DONE.** Remaining: P2 #12 (full visual hook manager with live arg inspection — basic install/list exists), P2 #13 (mod packaging), string **replace**-all, and the entire **P4 online platform** (needs a server/backend — can't be built offline). Everything else works.

### P0 — the big missing capabilities
1. ✅ **"Find what writes/accesses this address"** — **Find Writes** tab (debugger + hardware breakpoint). Catches the exact instructions; "Disasm" jumps to them.
2. ✅ **Patch / NOP / assemble** — Disasm right-click **NOP this instruction** with a **Patches** list + one-click **Revert / Revert all**, **plus a full Auto Assembler** (`Auto Asm` tab) with code caves, labels and exact revert.
3. ✅ **AOB pattern scan** with wildcards — Scanner "search = AOB pattern"; also `umf.aob` in Lua.
4. ✅ **Return-value override hooks** — Runtime tab "Quick hook (force return)" box (no code), plus `umf.hook` in Lua. God-mode/all-weapon in one click.


### P1 — robustness & discovery
5. ✅ **Pointer-scan presets + revalidation** — Quick/Normal/Deep presets; a live "resolves" column via `resolve_chain`.
6. ✅ **Struct dissector** — **Struct** tab shows memory at a base as a live typed table.
7. ✅ **Hex editing** — click a byte to edit + write; Data Inspector; live changed-byte highlight. (Find bytes/string lives on the Scanner AOB/Text modes.)
8. ✅ **String search** — Scanner "search = Text string" (ASCII + UTF-16). (Replace-all still TODO.)
9. ✅ **Watch list** — **Watch** tab (pin addresses, live, freeze), plus right-click → Add to Watch.

### P2 — scripting & mods (lean on the engine you already have)
10. ✅ (mostly) **Lua editor upgrades** — snippet library + bigger editor + clear/output. (Syntax highlight/autocomplete/REPL still TODO.)
11. ✅ **High-value Lua API** — added `read_*/write_*`, `read_bytes/write_bytes`, `aob`, `nop`, `module_base` to the engine sandbox (alongside `resolve/hook/call_original/log`). See LUA_DEMO.md.
12. ⬜ **Visual hook manager** (pick a function, toggle a hook, see args/return) — no coding.
13. ⬜ **Mod packaging** (BepInEx-style): bundle Lua/native mods + manifest; one-click load via the runtime.

### P3 — trainer/UX polish
14. ✅ **Trainer** reorder/duplicate/enable-all — All-OFF + per-row controls; Watch list added. (Named groups still TODO.)
15. ✅ **Cheat freeze types** — Locked / No-less-than (floor) / No-more-than (cap), in tool + exported trainer.
16. ✅ **Settings tab** — accent theme (persisted to `hexforge.ini`), default writable-only, rights/about.
17. ✅ **Toasts** — toast notifications for patches/writes. (Detachable panels still TODO.)
18. ✅ **Game-image picker dialog** (+ trainer save/load dialogs). Brand icons are still clean drawn glyphs (drop-in official PNGs = TODO).
19. ✅ **Export options:** author + version baked in and shown in the trainer footer. (Window size/theme + safe-mode indicator still TODO.)

### P4 — the community/platform vision (not started — needs backend/online infra)
20. ⬜ **Trainer registry/manifest format** (sign + version; metadata: game, version, author, hashes).
21. ⬜ **In-tool browser** to publish/search/install community trainers & mods.
22. ⬜ **Account/author identity**, update checks, submission pipeline.

---

## 9. Changelog — Phase 3 (Struct dissector → ReClass-lite)
- **The Struct tab is no longer a viewer.** It was a fixed grid of anonymous offsets
  showing five interpretations of each qword — you could look but not *record*, so
  every session started blind. It is now an explicit list of **named, typed fields**.
- **Analyze** guesses a layout (values that are actually mapped become `pointer`,
  plausible 4-byte values become `float`, the rest stay `int32`).
- **RTTI class name**: reads `[base]` → vtable → `CompleteObjectLocator` →
  `TypeDescriptor` and demangles `.?AVPlayer@@` to `Player` (nested names
  un-reversed), auto-labelling the `+0` field `vtable`.
- **Per-field type override** (14 types incl. `vec3` and `string`), **live editing**
  (double-click a value), and **pointer Follow** with a `< Back` history stack.
- **`.hxs` layouts**: per-class naming saved/loaded; types are stored **by name**,
  so a file survives the type list being reordered.
- **Fix (same class as #15):** the **Find Writes** tab never consumed `tabFlags`, so
  "Watch who writes this" set the address but didn't switch tabs. Fixed, and the
  Disasm "Watch who writes here" item now switches too.

## 9a. Changelog — Phase 2 (remove the remaining walls)
- **Pointer scan runs in the background**: progress bar + Cancel, so a deep scan no
  longer freezes the window for 30–60 s. Cap raised from a hardcoded **100** to a
  configurable **5000**, with an `ImGuiListClipper` and cached chain resolution so
  thousands of rows stay smooth (resolving every chain per frame would have been
  thousands of `ReadProcessMemory` calls per frame).
- **Cross-session pointer workflow**: **Save map / Load map** (`.ptrmap`),
  **Revalidate**, and an **"only working"** filter. Scan → save → restart the game →
  load → revalidate; whatever is still green is a genuinely static path.
- **AVX2 SIMD scanner** for int32/float exact scans (8 elements per instruction).
  The vector compare is only a *prefilter* — every accepted lane is re-checked with
  the same `approx()` predicate the scalar path uses, so results are identical by
  construction. `scan_paths_agree()` proves it on every build (15 cases × 4 lengths,
  byte-identical) and runs inside `--selftest`.
- **Scanner paging**: results were capped at 500 with no way to reach the rest,
  which looked like lost hits. Now paged 500 at a time with first/prev/next/last.

## 9b. Changelog — Phase 1 (pipeline + cave safety)
- **Cave relocation safety:** "Create code cave here" now decodes the patch region
  and re-emits a relative `jmp`/`call`/`jcc` as `<mnemonic> 0x<absolute>` (the
  assembler recomputes `rel32` at the cave, so it is correct by construction).
  RIP-relative operands are flagged **UNSAFE TO MOVE**; a branch targeting inside
  the patched region is called out. This closes the last of four crash vectors in
  the "patch without respecting what's there" family.
- **Encoder:** `shl/shr/sar/rol/ror` (imm8 or `cl`), `imul` (1/2/3-operand), `mul`,
  `div`, `idiv`, `cmovcc`, `jmpabs` (14-byte absolute), and **`pushad`/`popad`
  macros** for the x64 volatile set (rax, rcx, rdx, r8–r11, flags, xmm0–5).
  `define()` accepts `*` and `/`. Script buffer 8 KB → 64 KB.
- **`kind=2` script cheats — the pipeline's last step.** A cave script can now be
  a trainer cheat: hotkeyable, saved in `.hexforge` (field 12, with `\n`/`\p`
  escaping so a multi-line script survives the line format), and **shipped in an
  exported .exe**. `autoasm.cpp` + `umf_asm.c` are linked into `hexforge_trainer`
  (both are Zydis-free, which is what makes that possible).
- **Fix (bug #18):** code cheats never re-armed after a game restart — `rtApplied`
  stayed `true` across detach, so the arming branch never fired and the revert
  branch would have written to a dead process. `reset_code_cheat_state()` now runs
  on detach and on every (re)attach, leaving `freeze` ticked so cheats re-apply.

## 9c. Changelog — Auto Assembler pass
- **Dependency-free x64 encoder** (`include/umf/umf_asm.h`, `src/mem/umf_asm.c`): the
  instruction subset trainers need, with clear per-line errors for anything else.
  Chosen over Keystone because this vcpkg checkout has no populated versions
  baseline (a from-source port build needs network + a long compile), and a
  self-contained encoder keeps the build green and offline-reproducible.
- **`tests/test_asm.c`** (new suite, +95 checks → **494 total**): every encoding is
  decoded back with **Zydis** and compared (mnemonic + length + operands), and
  assembled snippets are **executed** in RWX memory to prove they really run.
- **Auto Assembler** (`tool/autoasm.cpp/.hpp`): CE-style `[ENABLE]`/`[DISABLE]`
  scripts, `alloc`/`label`/`define`, module+offset origins, fixpoint label
  resolution for forward references, caves-before-detour write ordering,
  original-byte capture and exact revert, and a **dry-run Check**.
- **Code-cave allocator** (`Target::alloc_exec`): probes free regions outward from
  the patch site so the cave lands within ±2GB (clean 5-byte `E9` detour).
- **`Auto Asm` tab**: editor, Load/Save `.asm`, Check/Enable, active-script list with
  per-script Disable/Edit + "Disable all", inline syntax reference.
- **Disasm → "Create code cave here"**: generates a complete working script,
  auto-growing the patch region to ≥5 bytes and `nop`-padding the remainder.
- **Lua API**: `umf.alloc`, `umf.free`, `umf.assemble`, `umf.detour`, `umf.protect`
  + a "Code cave" snippet in the Runtime tab.
- **Fixes:** the `Disasm` and `Pointer Scan` tabs never consumed `pendingTab`, so
  "jump to Disasm/Pointer scan" set the address but didn't switch tabs — now they do.
- **New:** `hexforge_tool.exe --selftest` runs a headless end-to-end check of the
  whole cave pipeline (alloc → detour → verify bytes → Disable → verify revert +
  cave freed) and writes `hexforge-selftest.txt`. No game required.

## 9d. Changelog — prior pass (TEST_REPORT follow-up)

- **Multi-threaded scanner** (work-stealing pool, one worker per core, 16 MB reads) + first-byte `memchr` skip for AOB. Targets the 26-minute AOB/string scans (TEST_REPORT #1, #2).
- **UX papercuts** (#3, #4, #5): "Browse in Hex", Memory-Map region click, and Modules rows auto-switch to Hex; Modules rows are clickable; horizontal-scroll safety net so no widget goes off-screen.
- **Pointer scanner fixed** (#6): index only real pointers (values in committed memory) + 8M cap, so it reaches module space and returns chains on 64-bit games.
- **Find Writes → real AOB** (#8): "Make AOB" rebuilds the writing instruction's signature (Zydis) and pre-fills a working Lua patch; "+NOP cheat" adds a restart-proof patch straight to the Trainer.
- **Restart-proof NOP cheats** (#9): new AOB code-patch cheat kind in the Trainer + exported trainer; re-finds the pattern each session and NOPs it (ASLR-proof).

## 9e. Changelog — injection pass
- **Injection fixed (was broken):** `Inject runtime` + `Connect` now work. Root causes were (a) the runtime's dependency DLLs (`Zydis.dll`, `lua.dll`, CRT) weren't on the target's search path, and (b) `DllMain` never started anything. Fixes: `inject_dll` adds the tool dir to the target's DLL search path then runs a new exported `umf_runtime_start` (boots logging + IPC pipe); CMake copies the CRT DLLs next to `umf_runtime.dll`. See LUA_DEMO.md §12.
- **Return-override hook, no code (P0#4):** Runtime tab "Quick hook (force return)" box — enter address + return value → god mode / all-weapon with one click (builds a `umf.hook` call).
- **Export options (P3#19):** author + version baked into the exported trainer and shown in its footer.
- Full end-to-end **test checklist** added to LUA_DEMO.md §13.

## 9f. Changelog — prior pass
- **Disasm**: NOP/patch with original-bytes capture and Revert/Revert-all.
- **Scanner**: AOB pattern (wildcards) and Text (ASCII/UTF-16) search modes; per-row **Set** live-write.
- **Pointer Scan**: presets + live resolve/revalidate column.
- **Struct** dissector tab; **Watch** tab; **Settings** tab (persisted); toast notifications; native file dialogs.
- **Freeze types** (locked/floor/cap) in tool + exported trainer.
- **Engine Lua API** expanded: memory read/write, `read_bytes`/`write_bytes`, `aob`, `nop`, `module_base`; Runtime tab snippet library.
- See **LUA_DEMO.md** for a full hands-on scripting walkthrough (all-weapon ammo, god-mode hook, reload-safe addresses).



---

## 6. Testing status & known limitations

**Verified**
- Engine unit tests: `569/569`, including 168 encoder checks with Zydis round-trip, actual execution, integer boundaries, truncation refusal and register preservation.
- Tool self-test (`--selftest`): **839 checks, 0 failed**, exit code 0. Includes A1/A2 input, typed-byte, protection/cache ownership, lifecycle, concurrent-reader and CFG regressions. Results are recorded as they execute.
- Headless shared-data/backend suite: **343 checks, 0 failed**, also included in the tool's count.
- `hexforge_tool.exe` and `hexforge_trainer.exe` compile clean (Debug); all 9 targets build.
- Scanner no longer freezes/crashes on big processes; Next Scan race fixed.

**Needs a manual smoke test (GUI, can't be unit-tested here)**
- Run the full checklist in **LUA_DEMO.md §13** (covers every tab + the exported trainer + Lua).
- Especially: the new **Auto Asm** flow (§F2: Create code cave here → Check → Enable → Disable)
  on a safe single-player game, **Find Writes**, and the Lua **Quick hook**.

**Known limitations today**
- **Find Writes** makes the tool the game's debugger — use only on offline/single-player targets; never on anti-cheat-protected online games.
- **Auto Assembler:** the encoder covers the trainer-grade instruction subset listed in §2.8.
  Anything outside it (AVX, most x87, rep-prefixed string ops, RIP-relative memory
  operands) is **rejected with a message** rather than mis-encoded. RIP-relative
  addressing is not supported — load the address into a register first.
- Patching code while the game runs is not thread-suspended (same as Cheat Engine):
  each patch is a single write, but a pathological thread could in principle execute
  mid-write. Prefer patching while paused/in a menu for critical sites.
- Active Auto Asm scripts are **not** auto-disabled when Hexforge exits (again, like CE):
  Disable them first if you want the game's original code back.
- Exported trainers support raw-address freezes, AOB NOP patches, cave scripts
  (`kind=2`) and pointer-chain values (`kind=3`). Raw addresses are not restart-safe.
  Pointer/module paths and signatures must be verified for the intended game
  version; re-resolution is not a compatibility guarantee after an update.
- No full visual hook manager with live argument inspection yet; no mod-packaging UI; string search has no replace-all.
- Brand icons are clean drawn glyphs, not official PNG logos (drop-in TODO).
- 32-bit targets: the tool is x64; reading x86 processes works for data, but code features assume x64.
- **P4 community platform** (publish/browse/install, accounts, signed manifests) needs an online backend and is not built — the `.hexforge` format + single-file export are its local foundation.


---

## 7. Commit history (recent)
- `fix Next Scan crash (thread-safe results), standalone Trainer .exe export, Trainer Wizard, live Hex inspector, Memory Map colors, Log filters`
- `live value writes from Scanner + editable values in exported trainer`
- (this pass) `multi-res icon from hex.png; embedded cover image (WIC) + GitHub/Discord link glyphs + per-cheat notes in the exported trainer`

---

## 8. Suggested next step
Phases 1–3 closed the pipeline, removed the two speed/usability walls, and lifted
the last "v0.1" tab. The next highest-value items, in order:

1. **Reliability and manual validation:** run Phases 23-30; address thread-quiescent
   cave disable, complete CE assertion/symbol support, and large pointer-map
   rescan/validation. `kind=3` pointer export now works in scratch-object and
   embedded-payload tests; live-game testing is still pending.
2. **Debugger depth** — DR1–DR3 for 4 simultaneous watches, plus register and
   callstack capture at a Find-Writes hit (`DebugWatch` currently uses DR0 only and
   records just RIP/tid/count). This is what turns "what wrote this" into "what was
   the address, and from where".
3. **Quick-win batch (~2 days total, all small):** log autoscroll respects scroll
   position, toast cap, hotkey modifiers + press-to-bind, module **imports** + PE
   sections, Disasm Ctrl+F, and **speedhack** (hook `QueryPerformanceCounter`/
   `GetTickCount64`/`timeGetTime` behind a Runtime slider + `umf.speed(x)`) — the
   best value/effort item left in the backlog.
4. **Disasm as an analysis tool** — XREFs (`unordered_multimap` over `.text`),
   persistent labels/comments keyed by exe+offset, function-boundary colouring.
5. **Engine-aware helpers** (only if you want them): UE4/UE5 GObjects walking and
   IL2CPP metadata dumping. Each is a multi-week project with per-version
   maintenance, so weigh them against everything above.
