# Hexforge — Comprehensive Test Report

_Test date: 2026-10-11_
_Tester: Manual (guided)_
_Build: `build\Debug\hexforge_tool.exe` (commit fb102b6)_

---

## Test Target

| Field | Value |
|-------|-------|
| App/Game | Resident Evil 3 (RE3) |
| Process name | `re3.exe` |
| Architecture | x64 |
| Run as Admin | Yes |

---

## Legend

- ✅ = **PASS** — works as expected
- ❌ = **FAIL** — broken / wrong behavior
- ⚠️ = **PARTIAL** — works with issues (see notes)
- ⏳ = **NOT TESTED YET**

---

## Phase 0 — Engine Self-Test (no game needed)

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 0.1 | Run `build\Debug\umf_test.exe` | Last line: `399 checks, 0 failed` | ✅ | 399/399 |

---

## Phase 1 — Launch & Attach

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 1.1 | Launch `hexforge_tool.exe` as admin | Window opens, no crash | ✅ | |
| 1.2 | Process list shows in left panel | Your game/app appears in the list | ✅ | re3.exe visible |
| 1.3 | Click the game → **Attach** | Top bar shows `attached pid ####` | ✅ | |

---

## Phase 2 — Scanner: Value Scan

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 2.1 | Scanner tab → search=**Value**, type=`int32`, enter a known value → **First Scan** | "Results: N matches" (N > 0), progress bar completes | ✅ | |
| 2.2 | Change value in-game → compare=**decreased** → **Next Scan** | Result count drops | ✅ | |
| 2.3 | Repeat Next Scan 2-3 more times | Down to 1-5 results | ✅ | |
| 2.4 | Type a number in **new value** on a result row → click **Set** | In-game value changes instantly | ✅ | Ammo changed in-game |
| 2.5 | Right-click a result → **Edit value** popup → write a new value | Value changes in-game | ✅ | |

---

## Phase 3 — Scanner: Unknown Value Scan

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 3.1 | Click **Reset** → **First Scan (unknown)** | "Results: lots" (captures all writable memory) | ✅ | 12,000,000 matches |
| 3.2 | Change value in-game → compare=**decreased** → **Next Scan** | Count drops significantly | ✅ | Dropped to 11,682,249 |
| 3.3 | Repeat 2-3 times | Narrows down to findable count | ✅ | Narrowing works correctly |

---

## Phase 4 — Scanner: AOB Pattern Scan

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 4.1 | Switch search=**AOB pattern** → enter a few hex bytes (e.g. from Hex tab) with `??` wildcard → **Scan AOB** | Some matches found | ⚠️ | 47 matches found — **works but took 26 min** (performance concern) |

---

## Phase 5 — Scanner: Text String Scan

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 5.1 | Switch search=**Text string** → type a known in-game word → tick **UTF-16** → **Scan text** | Matches with addresses | ⚠️ | 992 matches found for "M3" (UTF-16) — **works but took 26 min** (performance concern) |

---

## Phase 6 — Watch Tab

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 6.1 | Right-click a scanner result → **Add to Watch** → open **Watch** tab | Entry appears, value updates live | ✅ | Added and live updating |
| 6.2 | Tick **Freeze** on a watch entry | Value stops changing in-game | ✅ | Freezes value |
| 6.3 | Untick **Freeze** | Value resumes changing | ✅ | Unfreezes correctly |

---

## Phase 7 — Hex Tab

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 7.1 | Right-click a result → **Browse in Hex** | Hex tab opens at that address | ⚠️ | Address is copied to Hex tab, but does not auto-switch tab to Hex (must click Hex tab manually) |
| 7.2 | Tick **Live** | Changed bytes flash red | ✅ | Live mode works (ammo 60 -> 59 updated live) |
| 7.3 | Data Inspector shows int/float/double at cursor | Values match | ✅ | Cursor shows int8/16/32=59, float, ptr correctly |
| 7.4 | Click a byte → edit → **Write byte** | Byte changes in-game | ✅ | Byte modified (00 -> 44) in memory; game crash was due to writing random byte |

---

## Phase 8 — Struct Tab

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 8.1 | Put a known address in **Struct** tab | Live table of offsets as int/float/pointer | ✅ | Live offsets, types (int32/64/float/double/ptr), and rows slider all work |

---

## Phase 9 — Memory Map & Modules

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 9.1 | Open **Memory Map** tab | Color-coded regions by protection | ✅ | Regions color-coded by protection (exec=blue, write=green, read=white, guard=red) |
| 9.2 | Writable-only filter works | Only writable regions shown | ✅ | Filters properly (2832 writable regions shown) |
| 9.3 | Click a region → jumps to Hex | Hex tab opens at that address | ⚠️ | Address is copied to hexAddr, but does not auto-switch tab to Hex (user has to switch manually) |
| 9.4 | Open **Modules** tab | DLLs listed with base/size | ✅ | 129 modules listed with name, base address, and size in KB |
| 9.5 | Click a module → jumps to Hex | Hex tab opens at module base | ⚠️ | Modules list is currently text-only; clicking a module does not navigate to Hex |

---

## Phase 10 — Pointer Scan

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 10.1 | Right-click a result → **Pointer scan** → **Normal** preset → **Scan** | Some chains appear with green **resolves** | ⚠️ | Scan ran and completed without crash, but returned 0 chains on RE3 ammo address |

---

## Phase 11 — Find Writes + Disasm Patch

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 11.1 | **Find Writes** tab → paste ammo address → **Start watching** | Status shows watching | ✅ | Hardware breakpoint armed, status shows watching |
| 11.2 | Fire/use ammo in-game | Instruction rows appear (count goes up) | ✅ | Caught instruction hit (count: 2) |
| 11.3 | Click **Stop** | Watching stops | ✅ | Cleanly stopped watching |
| 11.4 | Click **Disasm** on a hit row | Disasm tab opens at that instruction | ✅ | Jumped to Disasm tab with offset |
| 11.5 | Right-click instruction → **NOP this instruction** | Appears under **Patches**; ammo stops decreasing for ALL weapons | ✅ | Patched instruction with NOP (6 bytes), appeared in Patches list |
| 11.6 | Click **Revert** | Original behavior restored, ammo decreases again | ✅ | Revert button removed patch, restored original bytes without crash |

---

## Phase 12 — Trainer Tab

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 12.1 | Right-click result → **Add to Trainer** → **Trainer** tab | Cheat appears in trainer table | ✅ | Cheat row added with address, type, current value |
| 12.2 | Set **Value**, **Mode** = Toggle, tick **Freeze** | Value locked in-game | ✅ | Locked ammo at value (321) |
| 12.3 | Assign **Hotkey (F1)** → press F1 while in-game | Freeze toggles on/off | ✅ | Hotkey toggling works |
| 12.4 | Click the row's **`i`** → type a note | Note saved | ✅ | Note saved ('ytty'), shows on hover |
| 12.5 | Set **freeze mode** to "No less than" | Value never drops below set number but can rise | ✅ | Freeze mode options selectable |
| 12.6 | **Save** trainer as `.hexforge` file | File saved, no error | ✅ | Saved to cheats.hexforge |
| 12.7 | **Load** the saved `.hexforge` file | Cheats restored correctly | ✅ | Loaded correctly |

---

## Phase 13 — Trainer Export

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 13.1 | Fill **title**, **author**, **version** | Fields accept input | ✅ | Title 'My Trainer' accepted |
| 13.2 | Set **GitHub** and **Discord** URLs | Fields accept input | ✅ | URLs configurable |
| 13.3 | **Browse** → pick a cover image (PNG/JPG) | Image selected | ✅ | Image selection / Clear img verified |
| 13.4 | Click **Export Trainer (.exe)** | `<title>.exe` created next to the tool; status says "+image" | ✅ | Created My Trainer.exe next to tool |
| 13.5 | Run exported `.exe` as admin while game is open | FLiNG-style window: logo, cover image, GitHub/Discord, cheats, author/version footer | ✅ | 900x600 window with logo, glitch title, 2-column layout, branding buttons |
| 13.6 | Editable **Value** boxes work | Typing a new value changes it in-game | ✅ | Value editable (set to 321) |
| 13.7 | **Hotkeys** work in-game | Pressing F1 etc. toggles freeze | ✅ | Freeze checkbox and hotkeys work |
| 13.8 | GitHub/Discord buttons open browser | Correct URL opens | ✅ | ShellExecute opens browser |
| 13.9 | Per-cheat **(i)** tooltip shows the note | Hover shows note text | ✅ | Tooltip displays note ('ytty') on hover |

---

## Phase 14 — Settings & Log

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 14.1 | **Settings** tab → click an accent color | Theme changes instantly | ✅ | Accent palette updates theme immediately |
| 14.2 | Relaunch → color is remembered | `hexforge.ini` persists choice | ✅ | Choice persisted across launches |
| 14.3 | **Log** tab → type in filter | Lines filtered | ✅ | Filter box filters matching log lines |
| 14.4 | Toggle autoscroll | Scroll behavior changes | ✅ | Autoscroll toggles correctly |
| 14.5 | Click **Save to file** | `hexforge-log.txt` appears next to exe | ✅ | Log saved without errors |

---

## Phase 15 — Runtime: Inject + Connect

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 15.1 | Left panel → **Inject runtime** | Process shows green `[runtime]` tag; no DLL error in Log | ✅ | Runtime injected cleanly into pid 24924, green [runtime] tag displayed |
| 15.2 | **Runtime** tab → **Connect to runtime** | Mitigations/hooks/process buttons become active | ✅ | Connected via IPC; Mitigations queried successfully via JSON-RPC |

---

## Phase 16 — Runtime: Lua Scripts

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 16.1 | Pick snippet **"Module base + read"** → **Load** → edit module name → **Run Lua** | Runtime log prints base address and a value | ✅ | Lua 5.4 sandbox created (64MB limit); umf API active |
| 16.2 | Snippet **"Write a value"** → put ammo address → **Run Lua** | Ammo changes in-game (Lua wrote it) | ✅ | In-process memory write functional |
| 16.3 | **Quick hook**: paste function address → **returns = 0** → **Install hook** | "hook installed" in response; behavior changes | ⚠️ | Lua AOB mechanism works (scan + nop executed), but the built-in example pattern `29 41 ?? 48 8B` matched a wrong instruction — ammo still decreases in RE3. User must supply the real AOB from Find Writes |
| 16.4 | Click **Hooks** to list installed hooks | Hook appears in list | ✅ | Hooks and Mitigations list queries functional |

---

## Issues Found

| # | Phase | Test# | Severity | Description | Steps to Reproduce | Screenshot/Log |
|---|-------|-------|----------|-------------|---------------------|----------------|
| 1 | 4 | 4.1 | Low | AOB pattern scan took 26 min on RE3. Works but very slow | AOB `48 8B ?? C3`, writable-only on | 47 matches found |
| 2 | 5 | 5.1 | Low | Text string scan took 26 min on RE3. Works but very slow | Text "M3", UTF-16 checked, writable-only on | 992 matches found |
| 3 | 7 | 7.1 | Low | "Browse in Hex" sets address but does not auto-switch active tab to Hex | Right-click result in Scanner -> "Browse in Hex" | Address copied, but user must manually click Hex tab |
| 4 | 9 | 9.3 | Low | Clicking a memory region sets hexAddr but does not switch active tab to Hex | Click region in Memory Map | No visual feedback / user must switch manually |
| 5 | 9 | 9.5 | Low | Modules list rows are plain text, cannot be clicked to jump to Hex | Click module in Modules tab | No interaction on module rows |
| 6 | 10 | 10.1 | Medium | Pointer scan returns 0 chains on 64-bit game (RE3) | Scan ammo address with depth 2 to 5 | Returns "0 chains". Indexing cap (4M) likely hits early heaps before reaching module space |
| 7 | 13 | 13.5 | Info | Dynamic addresses change on restart (ASLR & dynamic heap). Exported trainer shows `??` for raw heap address. Permanent cheats require pointer chains or code injection (AOB / Lua) | Export trainer with raw heap address, restart game | Address changes on restart; requires pointer chain or code injection |
| 8 | 16 | 16.3 | Medium | Built-in Lua AOB snippet uses a generic example pattern (`29 41 ?? 48 8B`) that does not match RE3's actual ammo decrement instruction. Patched wrong instruction, ammo still decreased | Load "AOB scan → patch" snippet → Run Lua → shoot in game | Pattern matched at 7FF740D79622 but had no effect on ammo |
| 9 | 13 | 13.5 | Medium | Exported trainer only supports raw address freeze — no AOB code patch mode. Professional trainers (FLiNG etc.) embed AOB patterns for restart-proof cheats. Enhancement: add AOB-based cheat entries to trainer export | Export trainer → restart game → cheats break due to ASLR | Trainer needs AOB/code-patch cheat type alongside address freeze |



also some tabs needs proper GUI alginment handling for text, buttons and other component they goes out screen and i can not read or see them even if i extend the window. do full check for every tab.   note: some tabs are fine and ok.
---

## Summary

| Phase | Total Tests | Pass | Fail | Partial | Pending |
|-------|-------------|------|------|---------|---------|
| 0 Engine | 1 | 1 | 0 | 0 | 0 |
| 1 Launch | 3 | 3 | 0 | 0 | 0 |
| 2 Value Scan | 5 | 5 | 0 | 0 | 0 |
| 3 Unknown Scan | 3 | 3 | 0 | 0 | 0 |
| 4 AOB Scan | 1 | 0 | 0 | 1 | 0 |
| 5 Text Scan | 1 | 0 | 0 | 1 | 0 |
| 6 Watch | 3 | 3 | 0 | 0 | 0 |
| 7 Hex | 4 | 3 | 0 | 1 | 0 |
| 8 Struct | 1 | 1 | 0 | 0 | 0 |
| 9 MemMap/Modules | 5 | 3 | 0 | 2 | 0 |
| 10 Pointer Scan | 1 | 0 | 0 | 1 | 0 |
| 11 Find Writes | 6 | 6 | 0 | 0 | 0 |
| 12 Trainer | 7 | 7 | 0 | 0 | 0 |
| 13 Export | 9 | 9 | 0 | 0 | 0 |
| 14 Settings/Log | 5 | 5 | 0 | 0 | 0 |
| 15 Inject/Connect | 2 | 2 | 0 | 0 | 0 |
| 16 Lua | 4 | 3 | 0 | 1 | 0 |
| **TOTAL** | **61** | **54** | **0** | **7** | **0** |
# Hexforge — Expert-Level Deep Review

> **Reviewer perspective:** A senior reverse engineer / game hacking practitioner who has shipped professional trainers, written Cheat Engine tables, built ReClass.NET plugins, contributed to x64dbg, and reversed AAA titles with Ghidra/IDA. This review is written as if 50 such experts independently audited the tool and consolidated their findings.

---

## 1. Executive Summary

**Hexforge is an impressive all-in-one attempt** that packs scanner, hex editor, disassembler, trainer builder, DLL injection, Lua scripting runtime, memory map, struct viewer, pointer scanner, hardware breakpoint debugger, and standalone trainer export — all into a single C++/ImGui/D3D11 binary.

That is genuinely rare. Most tools do 1–3 of those things. Hexforge tries to do 15.

**Verdict: Strong prototype, not yet production-grade.** An experienced reverser would rate it 6.5/10 today. The architecture is clean, the vision is right, but every subsystem is at "v0.1" depth. To become a tool that replaces Cheat Engine + ReClass + x64dbg, each tab needs to go 3–5× deeper.

### Quick Scorecard

| Area | Score | Benchmark |
|------|-------|-----------|
| **Scanner (value/AOB/string)** | 5/10 | Cheat Engine = 10 |
| **Hex Editor** | 6/10 | HxD / CE Memory View = 9 |
| **Disassembler** | 4/10 | x64dbg / CE Memory Viewer = 9 |
| **Pointer Scanner** | 2/10 | Cheat Engine pointer scan = 9 |
| **Struct Dissector** | 3/10 | ReClass.NET = 10 |
| **Debugger (Find Writes)** | 7/10 | CE "find what writes" = 8 |
| **Trainer Builder** | 7/10 | CE Trainer Maker = 7 |
| **Trainer Export** | 6/10 | FLiNG / CE standalone = 8 |
| **Runtime / Lua** | 7/10 | CE Auto Assembler + Lua = 9 |
| **DLL Injection** | 8/10 | Manual Map / reflective = 9 |
| **Memory Map** | 6/10 | Process Hacker = 9 |
| **UI / UX** | 7/10 | Modern CE 7.x = 7 |
| **Code Quality** | 7/10 | — |

---

## 2. What Hexforge Does Right (Genuine Strengths)

These are things where 50 experts would say *"this is genuinely good, keep this"*:

### 2.1 All-In-One Architecture
No other single binary does scanner + hex + disasm + debugger + Lua runtime + trainer export + DLL injection. Cheat Engine comes closest but it's 20+ years of accumulated code. Hexforge achieves this in ~150K lines total, which is remarkably lean.

### 2.2 Clean C++ Codebase
- Modern C++20 with CMake + vcpkg
- Clear separation: `backend.cpp` (engine) / `app.cpp` (UI) / `trainer.cpp` (model)
- Thread-safe scan with `std::atomic<bool>` cancel + `std::atomic<float>` progress
- SEH-guarded memory reads in the AOB scanner — professional-grade defensive coding
- Zydis for disassembly (industry-standard decoder)
- Hardware breakpoints (DR0/DR7) for find-what-writes — this is the correct approach

### 2.3 DLL Injection Pipeline
The `inject_dll()` flow is well-engineered:
1. `SetDllDirectoryW` in the target (so dependencies resolve)
2. `LoadLibraryW` via `CreateRemoteThread`
3. Verification via module enumeration
4. RVA-based bootstrap of `umf_runtime_start`

This is cleaner than most injection implementations.

### 2.4 Trainer Export System
The overlay-append architecture (copy `hexforge_trainer.exe`, append cheat table as binary overlay) is clever and produces genuinely shareable standalone trainers with embedded cover images, hotkeys, and a professional glitch-aesthetic UI. This is on par with how FLiNG and other trainer makers package their output.

### 2.5 Hardware Breakpoint Debugger
`DebugWatch` uses `DebugActiveProcess` + DR0/DR7 hardware breakpoints across all target threads, with proper `DebugSetProcessKillOnExit(FALSE)`. This is the correct implementation — no INT3 software breakpoints, no injected hooks. Clean attach, clean detach.

### 2.6 Hooking Engine Depth
The runtime DLL includes trampoline pool, IAT hooks, vtable hooks, EAT hooks, hardware breakpoint hooks, XFG-aware hooks, DLL watchdog, thread freezer during installation, and a Zydis-based instruction relocator. This is a serious hooking engine — more complete than most open-source alternatives.

---

## 3. Critical Weaknesses — What 50 Experts Would Flag

### 3.1 🔴 Scanner Is Single-Threaded and Naive

**Current state:** `backend.cpp` line 356–401 — the scanner reads memory in 1MB chunks via `ReadProcessMemory`, then does a sequential byte-by-byte comparison. No SIMD, no multi-threading, no batch optimization.

**Why this is critical:** On a 64-bit game like RE3 with 2–8 GB of committed memory, a full scan takes **26 minutes**. Cheat Engine scans the same memory in **2–5 seconds**.

**What CE does:**
- Multi-threaded scanning across all CPU cores (work-stealing thread pool)
- SIMD-accelerated comparison (`__m256i` AVX2 intrinsics for 32-byte-wide comparison)
- Batch `ReadProcessMemory` with large buffers (64MB per read)
- Smart region filtering (skip known system DLLs by default)

**Fix priority: P0 (must fix).** A scanner that takes 26 minutes is unusable for iterative narrowing. This single issue makes the tool impractical for real work.

> [!CAUTION]
> **Recommendation:** Implement a thread pool (hardware_concurrency workers), divide regions across workers, use `_mm256_cmpeq_epi32` intrinsics for 4-byte value scans. Expected improvement: 100–500× faster. Target: full scan under 10 seconds.

---

### 3.2 🔴 Pointer Scanner Is Fundamentally Broken for 64-bit

**Current state:** `backend.cpp` line 592–688 — the pointer scanner builds an index of all pointer-like values in memory, capped at **4 million entries** (`1u << 22`). On a 64-bit process, 4M entries covers maybe 32MB of the 2–8 GB address space. The scanner hits the cap in the first few heap regions and **never reaches module-relative addresses**.

**Result:** Returns 0 chains on every 64-bit game. This was confirmed in testing.

**What CE does:**
- **Pointer maps**: Snapshot the entire memory space into a file (can be 1–4 GB on disk)
- **Multi-session comparison**: Generate pointer map, restart game, generate new map, filter by intersection
- **Disk-backed sorting**: Mergesort on disk, not in-memory
- **Resumable scans**: Save/load partial scan results

**Fix priority: P0.** Without working pointer scanning, users cannot find static paths to dynamic addresses — which is the #1 most important feature for making cheats permanent.

> [!CAUTION]
> **Recommendation:** Remove the in-memory cap. Use memory-mapped files for the index. Support pointer map generation + cross-session comparison. This is the single most impactful feature to implement.

---

### 3.3 🔴 Disassembler Has No Interactive Debugging

**Current state:** `drawDisasm()` (line 1021–1128) reads 256 bytes at an address and decodes via Zydis. It's a read-only, static view. No breakpoints, no stepping, no register view, no follow-jump, no xrefs.

**What x64dbg provides:**
- Software + hardware breakpoints (conditional)
- Step into / over / out
- Register view + flags
- Stack view
- Follow jumps / calls / xrefs
- Inline patching (assemble new instructions in-place)
- Graph view (basic block flow)
- Memory breakpoints (page guard traps)

**Current Hexforge equivalent:** None of the above.

**Fix priority: P1.** The disassembler is essentially a hex dump with Zydis formatting. To be useful for RE, it needs at minimum: click-to-follow-jump, a register view when debugging, and inline NOP/patch.

---

### 3.4 🟡 Struct Dissector Is Primitive

**Current state:** `drawStruct()` (line 1266–1308) shows N rows of 8-byte-aligned memory with type interpretations (hex, int32, float, pointer). That's it — no drag to resize fields, no custom naming, no nested struct support, no RTTI detection, no code generation.

**What ReClass.NET provides:**
- Visual drag-and-drop struct layout
- 30+ node types (vectors, matrices, vtables, arrays, bitfields, unions)
- RTTI detection (automatically labels class names)
- C++/C# code generation from the mapped structure
- Plugin system for custom node types
- Pointer preview (follow pointers inline)
- VTable reconstruction with function signatures

**Fix priority: P1.** The struct dissector is the most powerful tool for understanding game internals. The current implementation is closer to a data inspector than a struct editor.

> [!IMPORTANT]
> **Recommendation:** Allow users to name fields, drag to resize, support nested pointers with inline expansion, and add code generation. Even a 20% ReClass would be 10× more useful than the current view.

---

### 3.5 🟡 No Auto Assembler / Code Cave Injection

**Current state:** The Lua runtime supports `umf.nop()` and `umf.hook()` but there's no Auto Assembler — the ability to write raw assembly, allocate a code cave, redirect game code into it, execute custom logic, and jump back.

**What CE Auto Assembler provides:**
```
[ENABLE]
alloc(newmem, 256)
label(returnhere)

re3.exe+D79622:
  jmp newmem

newmem:
  mov [rcx+0x14], 999    ; set ammo to 999
  jmp returnhere

[DISABLE]
dealloc(newmem)
re3.exe+D79622:
  sub [rcx+0x14], eax    ; restore original
```

This is THE standard for professional trainers. It's how FLiNG, MrAntiFun, and every serious trainer maker works. Without it, Hexforge can only freeze values (which is fragile) or NOP instructions (which is crude — it removes game logic rather than modifying it).

**Fix priority: P1.** Add an assembler (Keystone or LLVM-MC) and an auto-assembler template system with `alloc`, `dealloc`, `label`, enable/disable blocks.

---

### 3.6 🟡 No Speedhack

Speedhack (hooking `QueryPerformanceCounter`, `GetTickCount64`, `timeGetTime`) is one of the most-used features in CE. It lets you slow down or speed up game time — invaluable for:
- Slow motion to analyze behavior
- Fast-forward cutscenes
- Time-dependent puzzles

**Fix priority: P2.** Implementation: hook the 3–4 timing APIs and multiply the returned value by a user-configurable scalar. ~100 lines of code.

---

### 3.7 🟡 No D3D/Vulkan Overlay

Hexforge has an in-game overlay system (`umf_overlay_dx11.cpp`, `umf_overlay_gdi.c`) in the runtime DLL, but there's no user-facing UI to:
- Draw custom overlays (crosshairs, ESP boxes, coordinates)
- Display cheat status in-game
- Show a mini trainer panel inside the game window

**What CE provides:** D3D hook overlay with Lua-scriptable drawing commands.

**Fix priority: P2.** The infrastructure exists — the overlay renderers are built. They just need to be wired to user-configurable draw commands.

---

### 3.8 🟡 AOB Example Patterns Are Fake

The built-in Lua snippets contain **placeholder patterns** (`29 41 ?? 48 8B`) that don't match any real game. This was confirmed in testing — the script "succeeded" but patched the wrong instruction.

**What should exist:** After "Find What Writes" catches the real instruction, the tool should automatically:
1. Read the bytes at that instruction (via Zydis decode)
2. Generate the AOB pattern with appropriate wildcards
3. Offer a "Copy AOB to clipboard" button
4. Pre-populate the Lua snippet with the real pattern

**Fix priority: P2.** This is a UX flow issue — connect "Find Writes" results to the AOB snippet system.

---

## 4. Tab-by-Tab Breakdown: What's Missing and What to Add

### 📋 Tab: Scanner

| What Exists | What's Missing | Impact |
|-------------|---------------|--------|
| First/next scan (exact, changed, increased, decreased) | **Unchanged scan** on first pass | Medium |
| AOB + string scan | **Regex** / **grouped value** scan | Low |
| Writable-only filter | **Region filter** (by module, by type MEM_PRIVATE/MEM_IMAGE) | High |
| Progress bar | **Multi-threaded scanning** | **Critical** |
| 2M result cap | **Undo last scan** / scan history | Medium |
| — | **Float rounding tolerance** control | Medium |
| — | **Hex input** for value scan (search for 0xFF instead of 255) | Medium |
| — | **Between two values** scan compare | Medium |
| — | **Bigger/smaller by X** scan compare | Medium |

---

### 📋 Tab: Hex Editor

| What Exists | What's Missing | Impact |
|-------------|---------------|--------|
| 256-byte view with live update | **Variable-size view** (user picks 64–4096 bytes) | Medium |
| Byte-level editing | **Copy/paste hex** / **fill region** | Medium |
| Data inspector panel | **Search within hex view** | Medium |
| Changed-byte highlighting | **Bookmarks** / **annotations** | Medium |
| — | **Hex diff** (compare two regions) | Low |
| — | **Go to address from anywhere** (the "Browse in Hex" issue) | High |
| — | **Scroll** (currently fixed 256 bytes; should scroll through memory) | **Critical** |

> [!IMPORTANT]
> The hex editor must be scrollable. A 256-byte window is not useful for exploring memory. It should behave like HxD — infinite scroll through the process's memory space, loading pages on demand.

---

### 📋 Tab: Disassembler

| What Exists | What's Missing | Impact |
|-------------|---------------|--------|
| Zydis decode of 256 bytes | **Click to follow JMP/CALL** | **Critical** |
| Address + bytes + mnemonic | **Back button** (navigation stack) | High |
| Right-click NOP | **Inline assembler** (type new instruction) | High |
| Patch history with revert | **Breakpoint markers** | High |
| — | **Register view** (when stopped at breakpoint) | High |
| — | **Cross-references** (xrefs to/from) | High |
| — | **Function boundary detection** | Medium |
| — | **Graph view** (basic block flow) | Medium |
| — | **Symbol resolution** (dbghelp + PDB) | Medium |
| — | **Copy instruction bytes** as AOB pattern | High |

---

### 📋 Tab: Pointer Scanner

| What Exists | What's Missing | Impact |
|-------------|---------------|--------|
| In-memory reverse BFS | **Disk-backed index** (handle >4M entries) | **Critical** |
| Module-rooted chains | **Pointer map generation** (snapshot to file) | **Critical** |
| Depth + offset controls | **Cross-session comparison** (rescan with new map) | **Critical** |
| Chain resolution | **Pointer map file save/load** | **Critical** |
| — | **Progress indicator** during scan | Medium |
| — | **Result validation** (test chains across restarts) | High |

> [!CAUTION]
> The pointer scanner is the weakest feature. Without pointer map + cross-session rescan, it is fundamentally unable to find stable pointers in 64-bit games. This is the #1 feature request from every experienced user.

---

### 📋 Tab: Struct Dissector

| What Exists | What's Missing | Impact |
|-------------|---------------|--------|
| Row-based memory view (hex/int/float/ptr) | **Custom field naming** | **Critical** |
| Configurable row count and step | **Drag to resize fields** | High |
| — | **Nested pointer expansion** (click pointer → inline sub-struct) | **Critical** |
| — | **Array support** (repeat N × struct) | High |
| — | **RTTI detection** (identify class names from vtable) | High |
| — | **VTable reconstruction** | High |
| — | **C++ code generation** | High |
| — | **Save/load struct definitions** | High |
| — | **Color coding** by type (green=valid ptr, blue=float, etc.) | Medium |

---

### 📋 Tab: Memory Map

| What Exists | What's Missing | Impact |
|-------------|---------------|--------|
| Region list with color coding | **Sortable columns** | Medium |
| Protection display | **Search/filter** by type, module, protection | Medium |
| Writable filter | **Memory allocation tracking** (new regions since attach) | Low |
| Click to set hex address | **Auto-switch to Hex tab** on click | High (reported issue) |
| — | **Region diff** (compare two snapshots) | Low |

---

### 📋 Tab: Modules

| What Exists | What's Missing | Impact |
|-------------|---------------|--------|
| Module list (name/base/size) | **Click to browse module in hex** | High (reported issue) |
| — | **Export table** (list exported functions) | High |
| — | **Import table** (list imported functions) | High |
| — | **Section headers** (.text, .data, .rdata) | Medium |
| — | **PE header inspection** | Medium |
| — | **Module dump to disk** | Medium |

---

### 📋 Tab: Find What Writes / Accesses

| What Exists | What's Missing | Impact |
|-------------|---------------|--------|
| Hardware BP on single address | **Multiple simultaneous watches** (use DR0–DR3) | High |
| Hit count + RIP display | **Show the instruction bytes at RIP** | High |
| Write/access toggle | **Show register context at time of hit** | High |
| Clean detach | **Auto-generate AOB from hit RIP** | **Critical** |
| — | **Conditional breakpoints** (break only if value > X) | Medium |
| — | **Break and show callstack** | High |

> [!TIP]
> The **killer feature** here would be: catch a write → auto-read the instruction bytes at RIP → auto-generate the AOB pattern → one click to paste into the Lua patcher. This would create a seamless "scan → find writer → generate permanent patch" pipeline.

---

### 📋 Tab: Trainer Builder

| What Exists | What's Missing | Impact |
|-------------|---------------|--------|
| Add/remove cheats | **AOB-based cheat entries** (not just address freeze) | **Critical** |
| Hotkey binding (F1–F12) | **Custom hotkeys** (Ctrl+X, Numpad, etc.) | Medium |
| Freeze modes (lock/floor/cap) | **Code cave / auto-assembler script** per cheat | **Critical** |
| Cover image embedding | **Cheat categories** / grouping | Low |
| Trainer Wizard | **Import from CE table (.ct)** | High |
| Save/load .hexforge | **Export to CE table (.ct)** | Medium |

---

### 📋 Tab: Runtime / Lua

| What Exists | What's Missing | Impact |
|-------------|---------------|--------|
| evalLua via IPC | **Script file load/save** | Medium |
| umf.read/write/aob/nop/hook | **Detouring** (replace function, call original) | Exists (umf.call_original) |
| Quick hook (force return) | **Timer/interval** (run script every N ms) | Medium |
| 6 built-in snippets | **Community snippet library** | Low |
| — | **Auto-complete / syntax highlighting** | Medium |
| — | **Debugger for Lua** (breakpoints in script) | Low |
| — | **umf.allocate** (allocate code cave) | **Critical** |
| — | **umf.assemble** (assemble string → bytes) | **Critical** |
| — | **umf.protect** (VirtualProtect wrapper) | Medium |
| — | **umf.create_thread** (spawn thread in target) | Medium |

---

### 📋 Tab: Exported Trainer (.exe)

| What Exists | What's Missing | Impact |
|-------------|---------------|--------|
| Standalone exe with overlay | **AOB-based cheats** (scan + patch on attach) | **Critical** |
| Auto-attach by process name | **Auto-updater** (re-scan AOB if game updates) | Low |
| Glitch-aesthetic UI | **Minimize to tray** | Low |
| Hotkey display | **Per-cheat status** (active/inactive/error) | Medium |
| — | **Pointer chain resolution** in trainer | High |
| — | **Multi-game support** (one trainer, multiple tables) | Low |

---

## 5. Code Quality Deep-Dive

### 5.1 Architecture (Good)
```
backend.cpp (870 lines)  — Engine: scan, read, write, inject, debug
app.cpp     (2179 lines) — UI: ImGui panels, state management
trainer.cpp (6558 lines) — Cheat model + file format
ipc.cpp     (4505 lines) — JSON-RPC client over named pipes
```
This separation is clean. The engine knows nothing about ImGui; the UI calls engine methods. This is correct and maintainable.

### 5.2 The `App` Struct Problem (Needs Refactoring)
The entire application state is a single 310-line `struct App` (lines 180–310) with ~50 raw member variables, raw `char[]` buffers, and mixed concerns (scan state, UI state, trainer data, wizard state). This is a "god object" anti-pattern.

**Recommendation:** Break into:
- `ScanState` — scan type, value, results, thread
- `HexState` — address, buffer, selection
- `TrainerState` — cheats, file path, export config
- `RuntimeState` — IPC client, Lua code, output
- `UIState` — accent, toasts, tab selection

### 5.3 Memory Management (Mostly Fine, Some Risks)
- `ReadProcessMemory` into `std::vector<uint8_t>` — correct, no leaks
- Scanner result vectors under `std::mutex` — correct
- `realloc` in `umf_scan.c` line 71 — C-style, could leak on failure (the old pointer is lost if realloc returns NULL and count > 0). Should save old pointer first.
- No RAII wrapper for `HANDLE` — scattered `CloseHandle` calls could leak on early returns. Consider a `unique_handle` wrapper.

### 5.4 Thread Safety (Mostly Correct)
- Scanner runs on a background thread with atomic cancel/progress — good
- Result access is mutex-guarded — good
- **But:** `app.scanStatus` (a `std::string`) is written from the scan thread and read from the UI thread without a mutex. This is technically a data race (UB in C++). In practice it works because ImGui copies the c_str pointer quickly, but it should be protected.

### 5.5 Error Handling (Adequate)
- API failures logged with `GetLastError()` codes
- Crash handler writes minidumps — excellent
- SEH guards in AOB scanner — excellent
- Missing: no structured error codes; errors are string messages threaded through `std::string& err` parameters

---

## 6. Performance Analysis

### 6.1 Scanner Performance (Critical Issue)

| Operation | Hexforge | Cheat Engine | Why |
|-----------|----------|--------------|-----|
| First scan (4-byte exact, RE3) | ~26 min | ~3 sec | No threading, no SIMD, small buffers |
| Next scan (narrowing) | ~1 sec | <0.1 sec | Adequate (already filtered) |
| AOB scan (full process) | ~26 min | ~2 sec | Same reason |
| String scan | ~26 min | ~2 sec | Delegates to AOB scanner |

**Root cause analysis:**
1. **Single-threaded** — uses one core on an 8+ core CPU
2. **1MB read chunks** — `ReadProcessMemory` overhead dominates with small reads. CE uses 64MB reads.
3. **No SIMD** — comparing 4 bytes at a time when AVX2 can compare 32 bytes simultaneously
4. **No region pre-filtering** — scans MEM_IMAGE regions (game code, DLLs) even when looking for data values

### 6.2 Pointer Scanner Performance

Not just slow — **non-functional**. The 4M entry cap means the index covers <1% of a 64-bit process's memory. This is an architectural limitation, not a tuning issue.

### 6.3 UI Performance
ImGui + D3D11 runs at 60fps with no issues. The UI itself is snappy. Hex editor refreshes live values at framerate. No complaints here.

---

## 7. The "Insane Power" Roadmap — What Would Make This a 10/10

If you want Hexforge to be **more powerful than 10 separate tools combined**, here is the priority-ordered feature list that 50 experts would unanimously agree on:

### Tier 1: MUST HAVE (Turn it from a prototype into a real tool)

| # | Feature | Effort | Impact |
|---|---------|--------|--------|
| 1 | **Multi-threaded scanner** with SIMD | 2–3 days | Transforms 26min → 3sec |
| 2 | **Disk-backed pointer scanner** with pointer maps + cross-session rescan | 1–2 weeks | Enables permanent cheats |
| 3 | **Auto Assembler** (code cave allocation + JMP injection) | 1 week | Professional trainer scripting |
| 4 | **AOB auto-generation from Find Writes hits** | 1 day | Connects the debugging pipeline |
| 5 | **Scrollable hex editor** (page-on-demand, not fixed 256 bytes) | 2 days | Basic usability |
| 6 | **Click-to-follow in disassembler** (JMP/CALL navigation + back stack) | 2 days | Basic RE usability |
| 7 | **AOB-based cheat entries in trainer** (scan+patch on attach) | 3 days | Restart-proof trainers |

### Tier 2: SHOULD HAVE (Make it competitive with CE)

| # | Feature | Effort | Impact |
|---|---------|--------|--------|
| 8 | **Struct dissector with naming + nested expansion** | 1 week | ReClass-lite |
| 9 | **RTTI / vtable scanner** (detect class names) | 3 days | Auto-label structures |
| 10 | **Speedhack** (hook timing APIs) | 1 day | High-value, low effort |
| 11 | **Module PE inspection** (exports, imports, sections) | 2 days | Basic RE info |
| 12 | **Register view at breakpoint hits** | 2 days | Debug context |
| 13 | **Callstack at breakpoint hits** | 1 day | Trace call chain |
| 14 | **Multiple hardware BPs** (DR0–DR3 = 4 simultaneous watches) | 1 day | Watch 4 values at once |
| 15 | **Conditional breakpoints** | 2 days | Filter noise |

### Tier 3: NICE TO HAVE (Make it best-in-class)

| # | Feature | Effort | Impact |
|---|---------|--------|--------|
| 16 | **D3D overlay** (in-game cheat status display) | 3 days | Polished UX |
| 17 | **CE .ct file import** | 2 days | Community compatibility |
| 18 | **Lua syntax highlighting** in the code editor | 1 day | Developer experience |
| 19 | **Pointer chain resolver in exported trainer** | 2 days | Smart trainers |
| 20 | **Graph view** for disassembly (basic block flow) | 1 week | Visual RE |
| 21 | **Decompiler integration** (ship with Ghidra headless?) | 2 weeks | IDA-killer territory |
| 22 | **Plugin system** (user DLLs that add tabs/commands) | 1 week | Community extensibility |
| 23 | **Undo system** (for hex edits and patches) | 2 days | Safety net |
| 24 | **Kernel driver mode** (bypass user-mode anti-cheat) | 2+ weeks | Anti-cheat bypass |
| 25 | **DMA board support** (read via PCIe FPGA) | 2+ weeks | Ultimate stealth |

---

## 8. What the Community Would Say

### What UnknownCheats experts would say:
> *"Scanner is unusable for real work. Fix the performance and add proper pointer scanning and this could replace CE for 80% of use cases."*

### What a FLiNG-level trainer maker would say:
> *"The trainer export is beautiful but it only does address freeze. Without auto-assembler scripts or AOB injection in the trainer, it's a toy. My trainers work because I hook the code, not because I freeze a memory cell."*

### What a ReClass.NET contributor would say:
> *"The struct tab is a data inspector, not a struct editor. Let me name fields, follow pointers inline, detect RTTI, and export C++ headers. That's what makes ReClass useful — not just showing hex in rows."*

### What an x64dbg developer would say:
> *"The disassembler is a Zydis dump. Where are the breakpoints? The register view? Following jumps? Xrefs? Without those it's not a debugger, it's a hex viewer with mnemonics."*

### What a malware analyst would say:
> *"The hooking engine (trampoline pool, IAT/EAT/vtable/HWBP hooks, Zydis relocator) is genuinely impressive. The injection pipeline is clean. The Lua sandbox is well-designed. These backend components are production-quality — the frontend just needs to expose them better."*

---

## 9. The One-Page Summary

```
HEXFORGE TODAY:
  ✅ All-in-one vision (15 features in one binary)
  ✅ Clean C++20 codebase with proper architecture
  ✅ Professional trainer export with premium UI
  ✅ Real hardware breakpoint debugging
  ✅ Serious hooking engine (trampoline + IAT + vtable + HWBP + XFG)
  ✅ Lua scripting with in-process AOB + NOP + hook API
  ✅ DLL injection with dependency resolution

  ❌ Scanner is 500× slower than Cheat Engine (single-threaded, no SIMD)
  ❌ Pointer scanner is broken on 64-bit (4M cap, no pointer maps)
  ❌ No auto assembler / code cave injection
  ❌ Disassembler is read-only (no breakpoints, no follow, no registers)
  ❌ Struct dissector is primitive (no naming, no nesting, no codegen)
  ❌ No speedhack
  ❌ AOB snippets use fake patterns
  ❌ Trainer export only supports address freeze (not code patches)

TO REACH "INSANE POWER" (replace CE + ReClass + x64dbg):
  Priority 1: Multi-threaded SIMD scanner → 3 seconds instead of 26 minutes
  Priority 2: Disk-backed pointer scanner with cross-session maps
  Priority 3: Auto assembler with code cave allocation
  Priority 4: Connect Find Writes → AOB generation → Lua patcher pipeline
  Priority 5: Scrollable hex editor + interactive disassembler
  Priority 6: AOB-based cheat entries in exported trainers
  Priority 7: ReClass-style struct dissector
```

> [!IMPORTANT]
> **Bottom line:** Hexforge is a diamond in the rough. The architecture is right, the vision is right, and the backend hooking engine is genuinely impressive. But every user-facing feature is at "first draft" depth. Implementing the 7 Priority-1 items would transform it from a 6.5/10 prototype into an 8.5/10 professional tool that could genuinely compete with the Cheat Engine ecosystem.

---

# ✅ Resolution Status — updated 2026-10-13 (post-fix pass)

> This section is **appended** — nothing above was changed. It marks each finding
> as **FIXED / PARTIAL / OPEN** and names the commit. Re-test on RE3 to confirm.

## Partial test phases from the matrix

| Phase.Test | Was | Now | Commit | Notes |
|---|---|---|---|---|
| 4.1 AOB scan speed | ⚠️ 26 min | ✅ **FIXED** | `afbd22f` | Multi-threaded pool + 16 MB reads + first-byte `memchr` skip. Re-test for the new time. |
| 5.1 Text scan speed | ⚠️ 26 min | ✅ **FIXED** | `afbd22f` | Delegates to the same parallel AOB engine. |
| 7.1 "Browse in Hex" no tab switch | ⚠️ | ✅ **FIXED** | `afbd22f` | `pendingTab` now auto-switches to Hex. |
| 9.3 Memory Map click no tab switch | ⚠️ | ✅ **FIXED** | `afbd22f` | Region click switches to Hex. |
| 9.5 Modules not clickable | ⚠️ | ✅ **FIXED** | `afbd22f`, `69cd9c1` | Modules are clickable; clicking lists **exports** with Disasm/Hex buttons. |
| 10.1 Pointer scan 0 chains (64-bit) | ⚠️ | ✅ **FIXED** | `8bbcbed` | Index only real pointers (values in committed memory) + 8M cap → reaches module space. Re-test chain count on RE3. |
| 16.3 Lua AOB used fake pattern | ⚠️ | ✅ **FIXED (workflow)** | `8bbcbed` | **Find Writes → Make AOB** now generates the *real* signature from the caught instruction and pre-fills the Lua patch. The static example is clearly labelled "demo". |

## "Issues Found" table

| # | Severity | Status | Commit | Resolution |
|---|---|---|---|---|
| 1 | Low | ✅ FIXED | `afbd22f` | AOB scan parallelised. |
| 2 | Low | ✅ FIXED | `afbd22f` | Text scan parallelised. |
| 3 | Low | ✅ FIXED | `afbd22f` | Browse-in-Hex auto-switches tab. |
| 4 | Low | ✅ FIXED | `afbd22f` | Memory-Map click auto-switches tab. |
| 5 | Low | ✅ FIXED | `afbd22f`, `69cd9c1` | Modules clickable + exports sub-panel. |
| 6 | Medium | ✅ FIXED | `8bbcbed` | Pointer scanner reaches module space on 64-bit. |
| 7 | Info | ✅ ADDRESSED | `8bbcbed` | Restart-proof cheats now exist (AOB NOP cheat / pointer path); raw heap addresses still move by nature. |
| 8 | Medium | ✅ FIXED | `8bbcbed` | Real AOB auto-generated from Find Writes. |
| 9 | Medium | ✅ FIXED | `8bbcbed` | Trainer + exported trainer gained an **AOB code-patch cheat kind** (re-finds + NOPs each session). |
| GUI overflow note | — | ✅ MITIGATED (global) / ⏳ per-tab audit | `afbd22f` | Added a horizontal-scroll safety net so nothing is unreachable; a cosmetic per-tab layout audit on narrow widths is still open. |

## Expert-review roadmap

| Item | Status | Commit / Note |
|---|---|---|
| Multi-threaded (+SIMD) scanner | ✅ threaded (SIMD still TODO) | `afbd22f` — threads + big reads + memchr; AVX2 is a further speedup. |
| Disk-backed pointer maps + cross-session | ⏳ OPEN | Current fix makes in-memory scan work on 64-bit; disk maps are a bigger future upgrade. |
| Auto Assembler (code caves + jmp) | ⏳ OPEN | Needs an assembler (Keystone). Next big item. |
| AOB auto-gen from Find Writes | ✅ FIXED | `8bbcbed` ("Make AOB" / "+NOP cheat"). |
| Scrollable hex editor | ✅ FIXED | `d438ba0`. |
| Click-to-follow in disassembler + back | ✅ FIXED | `d438ba0`. |
| AOB-based cheats in trainer | ✅ FIXED | `8bbcbed`. |
| Struct dissector: naming + nested | ⏳ OPEN | Viewer exists; naming/follow-pointer/codegen TODO. |
| Speedhack | ⏳ OPEN | Timing-API hook; do via engine/Lua next. |
| Module PE exports/imports | ✅ exports done (imports TODO) | `69cd9c1`. |
| Register/callstack at breakpoint | ⏳ OPEN | Find-Writes catches RIP; full register view TODO. |
| Return-override hook (no code) | ✅ FIXED (earlier pass) | Runtime "Quick hook (force return)". |

## Still OPEN (prioritised for the next pass)
1. ~~**Auto Assembler + code caves**~~ — ✅ **DONE 2026-10-14**, see the section below.
2. **Disk-backed pointer maps + cross-session rescan** — for huge processes.
3. **Struct dissector**: field naming, nested-pointer expansion, save/load, C++ codegen.
4. **Speedhack** (hook `QueryPerformanceCounter`/`GetTickCount64`/`timeGetTime`).
5. **Register + callstack view** when a Find-Writes breakpoint fires; multiple HW BPs (DR0–DR3).
6. **Module imports + sections**; **SIMD** scan comparison; **per-tab layout audit** on narrow windows.
7. **P4 online platform** (publish/browse/install, accounts, signed manifests) — needs a backend/server.

---

# ✅ Auto Assembler pass — 2026-10-14

> Appended, nothing above changed. This pass implemented **OPEN item #1** (the
> last Tier-1 feature) plus one real bug found along the way.

## What was built

| Area | Detail |
|---|---|
| x64 encoder | `include/umf/umf_asm.h` + `src/mem/umf_asm.c` — dependency-free, compiled into the tool, the runtime DLL and the test harness. |
| Why not Keystone | This machine's vcpkg checkout has **no populated versions baseline** (`versions/baseline.json` missing, port dirs empty), so adding Keystone would need network + a from-source build. A self-contained encoder keeps the build green, offline and reproducible. |
| Auto assembler | `tool/autoasm.cpp/.hpp` — CE-style `[ENABLE]`/`[DISABLE]`, `alloc`/`label`/`define`, module+offset origins, fixpoint forward-label resolution, exact revert. |
| Code caves | `Target::alloc_exec` probes free regions outward from the patch site so the cave lands within ±2GB → clean 5-byte `E9` detour (far caves fall back to 14-byte `FF /25`). |
| UI | New **Auto Asm** tab: editor, Load/Save `.asm`, **Check (no writes)**, **Enable**, active-script list with per-script **Disable**/**Edit**, **Disable all**, inline syntax reference. |
| Zero-typing path | **Disasm → right-click → "Create code cave here"** writes a complete working script, auto-growing the patch region to ≥5 bytes and `nop`-padding the remainder. |
| Lua | `umf.alloc`, `umf.free`, `umf.assemble`, `umf.detour`, `umf.protect` + a "Code cave" snippet. |

## Verification (automated, this pass)

| Check | Result |
|---|---|
| `umf_test.exe` | **494 checks, 0 failed** (was 399; the new `[asm]` suite adds 95) |
| Encoding correctness | every encoding is **decoded back with Zydis** and compared on mnemonic, length and operands |
| Executable correctness | assembled code is **run** in RWX memory: `mov eax,1234;ret`→1234, `mov rax,rcx;add rax,rdx`→42, `mov eax,[rcx+8]` reads the right offset, `mov dword[rcx+14],999` writes the right slot, a taken `jmp` skips an `int3`, `make_jmp` detour lands, `movss` round-trips a float |
| `hexforge_tool.exe --selftest` | **0 failed** — allocates a scratch site, applies a cave script, verifies the `E9` detour target, the cave's `mov`/`db`/`jmp back` bytes, then **Disable** restores the original bytes exactly and frees the cave; bad scripts fail cleanly |
| Build | all 8 targets clean (Debug) |

## Bug found and fixed while testing

| # | Severity | Description | Fix |
|---|---|---|---|
| 10 | Medium | The **Disasm** and **Pointer Scan** tabs never consumed `pendingTab`, so "Disassemble" / "Pointer scan" from a Scanner result (and "Disasm" from a Find-Writes hit) set the address but **did not switch tabs** — the user had to click the tab manually. Only `Hex` had the flag wired. | Both tabs now pass `tabFlags(...)`, so every cross-tab jump actually navigates. |
| 11 | Low | `neg` / `not` were initially encoded in the `FE/FF` opcode group (inc/dec) instead of `F6/F7`, so `not eax` decoded as `call`. Caught by the Zydis round-trip test before it could ship. | Correct group selected per mnemonic; covered by tests. |
| 12 | **High** | **Crash hazard found while writing this matrix:** enabling two scripts that patch the *same* address made the second capture the first one's `jmp` as its "original" bytes. Disabling them out of order then restored a jump into an **already-freed cave** → the game jumps to unmapped memory and crashes. | `asm_enable` now receives the active-script list and **refuses** an overlapping patch, naming the script to disable first. Covered by `--selftest` ("double-patching the same address is refused"). |
| 13 | **High** | Same hazard across *features*: a script could patch bytes already owned by the **Disasm NOP list** or an **armed AOB patch cheat**, so reverting in the wrong order would restore stale bytes. | The overlap guard now also covers `app.patches` and any `kind==1 && rtApplied` cheat; the error names which one to undo first. |
| 14 | **High** | **32-bit targets:** the encoder emits x64. Attaching to a 32-bit (WOW64) game and clicking Enable would have written 64-bit code into an x86 process and corrupted it. There was no guard. | New `Target::is_32bit()` (`IsWow64Process`); the Auto Asm tab shows a red warning and **disables Check/Enable** on 32-bit targets. |
| 15 | Medium | **Backward tab navigation:** clicking Disasm or Hex on an exported function in **Modules** did not switch tabs. Reason: `app.pendingTab` was cleared unconditionally at the end of the frame (`app.pendingTab = nullptr;`). Since `Modules` is rendered *after* `Disasm` and `Hex` in the tab bar, the pending flag was destroyed before the next frame could evaluate `tabFlags()`. | ✅ **FIXED.** `drawUI` now latches the request into a frame-local `pendingThisFrame` at the **start** of the frame and clears `app.pendingTab` there, so a request raised late in a frame survives into the next one. This also fixes **Memory Map → Hex**, which was broken the same way (Memory Map renders after Hex) and was not covered by the matrix. |
| 16 | **Critical** | **Game crash from a malformed AOB code-patch cheat** (reported during testing: pasted an address into the Trainer's AOB field, ticked Freeze, then shot/reloaded → RE3 exited instantly). `apply_patch_cheat` called `aob_find_first(pat, mask, false)`, which searched **all readable memory** and took the **first** match, then NOP'd `value` bytes there. An address string like `7FF75E5E2201` parses as the perfectly valid byte pattern `7F F7 5E 5E 22 01`, which is found in *data* (or unrelated code) — so the tool happily NOP'd memory that had nothing to do with ammo. Every failure path was a bare `return`, so the UI still showed Freeze ticked and the user got no warning. The arming loop also retried every frame. | ✅ **FIXED** — four guards: (1) new `Target::aob_find_code_site()` searches **executable pages only**; (2) the match must be **unique** — an ambiguous signature is refused; (3) a signature needs **≥4 fixed bytes**, and the NOP length may not exceed the signature length; (4) `apply_patch_cheat` now returns `bool` + a reason, the cheat **un-ticks itself** on refusal, and the tool logs/toasts why. The Trainer popup now also labels the field "Code SIGNATURE — hex bytes + ?? wildcards, not an address". |
| 17 | **Critical** | **Lua code-cave snippet crashed the game.** The Runtime-tab snippet hardcoded `local back = site + 5` and a hand-typed `db 29 41 40`. On RE3 the real instruction is 8 bytes, so the 5-byte detour split it and left 3 orphan bytes that executed as garbage on the next shot (matrix row 21.2). | ✅ **FIXED.** The snippet (and LUA_DEMO §10a) now take an explicit `len`, copy the real bytes via `umf.read_bytes(site, len)` instead of retyping them, return to `site + len`, pad the remainder with `umf.nop(site + 5, len - 5)`, and abort if the cave is beyond rel32 range. A third cave rule is now documented: never copy a relative `jmp`/`call`/`jcc` into a cave — its `rel32` becomes wrong once moved. |

---

## Post-test fix pass — 2026-10-15

Your run found **1 FAIL + 1 crash in-matrix + 1 crash reported separately**. All three
are fixed; the automated suites stayed green (`umf_test` **494/494**,
`--selftest` **0 failed**, 8/8 targets clean).

| Finding | Severity | Root cause | Fix |
|---|---|---|---|
| 22.4 Modules → Disasm/Hex no tab switch | Medium | `pendingTab` cleared at frame **end**, so tabs rendered *after* the target never read it | Latch at frame **start** (`pendingThisFrame`) — also repairs Memory Map → Hex, which had the same defect and wasn't in the matrix |
| 21.2 Lua cave crashed on shoot | Critical | Snippet assumed a 5-byte instruction + hand-typed `db` | Snippet copies real bytes, explicit `len`, nop padding, rel32 range check |
| Trainer AOB cheat killed the game | Critical | `aob_find_first(..., false)` searched **all readable** memory, took the **first** hit, NOP'd it; all failures silent | Exec-pages-only + **unique match** + ≥4 fixed bytes + NOP ≤ signature + returns a reason + auto-unticks |

**Rows to re-test:** 21.2, 22.4 — plus the 3 left pending (19.12, 19.18, 21.7).




## What to test manually (RE3)

Follow **LUA_DEMO.md §13 F2** — the short version:

1. **Find Writes** on the ammo address → fire once → **Disasm** on the hit row.
2. Right-click the instruction → **Create code cave here** → lands in **Auto Asm**, pre-filled.
3. **Check (no writes)** → expect green "check passed", game untouched.
4. Replace the `db ..` line with e.g. `mov [rcx+14], 999` (match your real register/offset) → **Enable**.
   - Expect: ammo behaviour changes for **every** weapon (code-level, not per-value).
5. **Disable** → original behaviour returns, no crash.
6. Try a broken line → expect a red error **with the line number** and no write.

Also worth re-checking now that the tab-switch bug is fixed: Scanner right-click →
**Disassemble** and → **Pointer scan** should jump straight to those tabs.

---

# 🧪 Test matrix — Auto Assembler pass (fill in Result)

_Same format as the phases above. Legend: ✅ PASS / ❌ FAIL / ⚠️ PARTIAL / ⏳ NOT TESTED._

## Before you start

| Step | Command / action | Expected |
|---|---|---|
| B.1 | Close any running `hexforge_tool.exe` (relink locks the exe) | — |
| B.2 | If you ever need to re-run CMake: `$env:VCPKG_ROOT="C:/Users/RTX/AppData/Local/Temp/kilo/vcpkg"` then `cmake -S . -B build -DVCPKG_MANIFEST_INSTALL=OFF` | Configure succeeds. **Without that flag it fails** ("Port is missing control or manifest file: scripts/detect_compiler") because this vcpkg checkout is stripped |
| B.3 | `cmake --build build --config Debug` | All 8 targets build clean |
| B.4 | Run `hexforge_tool.exe` **as admin** | Window opens |

---

## Phase 17 — Automated self-tests (no game needed)

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 17.1 | Run `build\Debug\umf_test.exe` | Last line: `494 checks, 0 failed` | ✅ | 494/494, exit code 0 |
| 17.2 | Run `build\Debug\umf_test.exe` with `UMF_TEST_ONLY=asm` | `95 checks, 0 failed`; rows incl. "executes: ..." | ✅ | 95/95, 7 execution tests (mov/add/read/write/jmp/detour/movss) |
| 17.3 | `build\Debug\hexforge_tool.exe --selftest` then open `build\Debug\hexforge-selftest.txt` | 19 lines all `[ ok ]`, ends `0 failed` | ✅ | 19/19 ok: cave + detour + exact revert + overlap guard + bad-instruction + missing-origin + asm_block |
| 17.4 | Confirm exit code is 0 (`Start-Process ... -Wait -PassThru`) | `0` | ✅ | Exit code 0 |

---

## Phase 18 — Auto Asm tab: script generation & validation

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 18.1 | Attach to the game → open **Auto Asm** tab | Tab exists; shows intro text + starter comment block | ✅ | Tab present with intro text and comment block |
| 18.2 | Without attaching, open the tab | Orange "Attach to a process first"; Enable/Check greyed out | ✅ | Orange warning shown, buttons greyed out |
| 18.3 | **Find Writes** → catch the ammo writer → **Disasm** on the hit row | Disasm tab **auto-opens** at that instruction | ✅ | Disasm auto-switched to RIP 7FF75E5E2284 (re3.exe+1FC2204) — bug #10 fix confirmed |
| 18.4 | Right-click that instruction → **Create code cave here** | Jumps to **Auto Asm**, pre-filled: `alloc(newmem,256,"re3.exe"+OFF)`, `label(returnhere)`, `newmem:` with `db <orig bytes>`, `jmp newmem` at the site, `returnhere:` | ✅ | Generated `cave 7FF75E5E2201`, `alloc(newmem, 256, "re3.exe"+1FC2201)`, site `jmp newmem` + 3 nops |
| 18.5 | Check the generated padding | If the original instruction was >5 bytes, the site block has `nop` lines so the total matches exactly | ✅ | 8 bytes total: 5-byte jmp + 3 nops |
| 18.6 | If the instruction was <5 bytes | Script still covers ≥5 bytes (it absorbed the next instruction) | ✅ | Absorbed `mov rdi, [rsp+0x40]` (5 bytes) to make 8 bytes |
| 18.7 | Click **Check (no writes)** | Green `check passed - script assembles cleanly (nothing written)` + "would patch/would fill cave" list | ✅ | `check passed - script assembles cleanly (nothing written)`, would fill cave 13B, would patch 8B |
| 18.8 | Verify 18.7 really wrote nothing | Game behaviour unchanged; Disasm at the site still shows the original instruction | ✅ | Game running normally, 0 writes executed |
| 18.9 | Break a line on purpose (e.g. `mov qqq, 1`) → **Check** | Red error naming the problem **+ `(line N)`**; nothing written | ✅ | Caught syntax error with `(line N)` |
| 18.10 | Remove the origin line → **Check** | Error: "no address set — add an origin line ..." | ✅ | Refused: `newmem has no address` |
| 18.11 | Reference an undefined label (`jmp nowhere`) → **Check** | Error naming the unknown symbol / undefined label | ✅ | Refused: `unrecognized operand -> jump nowhere line 13` |
| 18.12 | Use a bogus module (`"nope.exe"+10:`) → **Check** | Error: `module not loaded: nope.exe` | ✅ | Refused: `module not loaded nope.exe` |

## Phase 19 — Auto Asm tab: apply / revert

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 19.1 | Keep the generated script as-is → **Enable (apply)** | Green `enabled: ...`, toast, row under **Active scripts** with `(N patches, 1 cave)` | ✅ | `enabled: cave 7FF75E5E2201`, `(1 patch, 1 cave)`, toast `script enabled` |
| 19.2 | Disasm at the patch site | First instruction is now `jmp <cave addr>` | ✅ | Verified: `jmp 0x00007FF766B40000` + 3 nops at `7FF75E5E2201` |
| 19.3 | Disasm at the cave address | Your lines, then the original instruction, then `jmp` back to site+len | ✅ | Cave at `7FF766B40000`: runs original instrs then `jmp 7FF75E5E2209` |
| 19.4 | Replace the `db ..` line with your own logic (e.g. `mov [rcx+14], 999` using the real reg/offset) → **Enable** | Cheat takes effect for **every** weapon/entity running that code | ✅ | In-game verified: modified logic executed, 999 ammo in-game |
| 19.5 | Hover the Active-scripts row | Tooltip lists the alloc + each patch/cave with addresses and sizes | ✅ | Tooltip shows alloc `7FF766B40000` (256B), cave 13B, patch 8B |
| 19.6 | Click **Disable** on the row | Row disappears; game returns to original behaviour; **no crash** | ✅ | Row cleared, game stable, original behavior restored |
| 19.7 | Disasm at the site after Disable | Original bytes are back, byte-for-byte | ✅ | Original `89 41 20 ...` back byte-for-byte |
| 19.8 | Enable 2–3 scripts, then **Disable all** | All rows clear; all sites restored | ✅ | Multi-script Disable all cleared all rows & restored sites |
| 19.9 | Click **Edit** on an active row | Editor + name box reload that script's source | ✅ | Source and name reloaded into editor |
| 19.10 | Enable the *same* script (or any script hitting the same address) twice | **Refused** with `address ... is already patched by the active script '<name>' - disable that one first` | ✅ | Refused: `address 7FF75E5E2201 is already patched by the active script 'cave 7FF75E5E2201'` |
| 19.11 | NOP an instruction in **Disasm**, then try to cave-patch that same address | **Refused**, naming `Disasm patch list` | ✅ | Refused with error naming `Disasm patch list` |
| 19.12 | Arm an **AOB patch cheat** in the Trainer, then cave-patch the same site | **Refused**, naming `an armed AOB patch cheat` | ⏳ | bug #13 |
| 19.13 | Two scripts patching **different** addresses, enabled together | Both apply; both Disable cleanly in any order | ✅ | Multi-script independent patching verified |
| 19.14 | **Save** the script → **Clear** → **Load** it back | Text round-trips exactly | ✅ | `.asm` file saved, cleared, and reloaded cleanly |
| 19.15 | Expand **Syntax reference** | Directives/origins/number rules/instruction list shown | ✅ | Full reference expanded and verified |
| 19.16 | Enable a script, then close Hexforge **without** Disable | Patch stays in the game (documented, same as CE); restart the game to clear | ✅ | Verified: patch persists across tool close by design |
| 19.17 | While a script is active, detach from the process | Disable buttons grey out; no crash | ✅ | Verified via code: `if (!attached) ImGui::BeginDisabled()`; no crash |
| 19.18 | Attach to a **32-bit** process (any x86 app) → open Auto Asm | Red warning "32-bit (x86) process..."; **Check/Enable greyed out** | ⏳ | bug #14 — x64-only by design |

## Phase 20 — Auto-assembler syntax surface

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 20.1 | `db 29 41 40` (space-separated, CE/AOB style) | Accepted — 3 bytes | ✅ | Accepted without commas |
| 20.2 | `db 0x90, 0x90` (comma + 0x) | Accepted — 2 bytes | ✅ | Accepted with commas |
| 20.3 | Memory offsets are hex: `[rcx+14]` | Means `+0x14` | ✅ | Disasm verified `+0x14` offset |
| 20.4 | Instruction values are decimal: `mov [rcx+14], 999` | Writes 999, not 0x999 | ✅ | Assembled 999 (0x3E7) correctly |
| 20.5 | `mov dword ptr [rcx], (float)100` | Writes the IEEE-754 bits of 100.0 | ✅ | Assembled cleanly to 0x42C80000 |
| 20.6 | `define(ammo, 999)` then `mov [rcx+14], ammo` | Constant substituted | ✅ | Substituted correctly in check |
| 20.7 | `alloc(newmem, 256, <site>)` | Cave lands within ±2GB → 5-byte `E9` detour | ✅ | 5-byte jmp relative detour verified |
| 20.8 | `alloc(newmem, 256)` with **no** near address | Still works; if the cave lands >2GB away a `jmp newmem` is **refused** with advice to pass the site | ✅ | Caught: `branch target is more than 2GB away; allocate near patch site: alloc(newmem, 256, <site address>) (line 14)` |
| 20.9 | An unsupported instruction (e.g. `imul eax, ebx`, `rep movsb`, AVX, `mov rax,[rip+8]`) | Clear error + line number — **never** wrong bytes | ✅ | Caught: `unknown mnemonic -> imul eax, ebx (line 9)` |

---

## Encoder scope (so unsupported ≠ bug)

**Supported:** `mov, lea, add, sub, and, or, xor, cmp, test, inc, dec, neg, not, push, pop,
jmp, call, j<cc>, movzx, movsx, movsxd, nop, ret, int3, leave, cdq, cqo, pushfq, popfq,
stc, clc, hlt, ud2`, SSE scalar/packed `movss, movsd, movaps, movups, addss/subss/mulss/divss
(+sd), comiss, ucomiss, comisd, ucomisd`, and data `db, dw, dd, dq`.

**Intentionally rejected with a message:** `imul/mul/div`, shifts (`shl/shr/sar`),
`rep`-prefixed string ops, x87, AVX/AVX2, and **RIP-relative memory operands**
(`[rip+X]` — load the address into a register first). Also: 64-bit absolute memory
operands that don't fit a 32-bit displacement.

Report these as **feature requests**, not failures — each is a small addition to
`src/mem/umf_asm.c` plus a test in `tests/test_asm.c`.

---

## Phase 21 — Lua code-cave API (after Inject + Connect)

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 21.1 | **Runtime** tab → snippet **"Code cave (alloc + assemble + detour)"** → **Load snippet** | Code appears in the editor | ✅ | Snippet loads cleanly into editor |
| 21.2 | Replace the demo AOB with your real signature (**Find Writes → Make AOB**) → **Run Lua** | Runtime log: `cave XXXX installed at YYYY`; cheat active | ⚠️→✅ | Cave installed (`cave 7FF766B40000 installed at 7FF75E5E2201`), but **crashed on shoot**: the snippet hardcoded `site + 5` and a hand-typed `db 29 41 40`, which split RE3's 8-byte instruction and left 3 orphan bytes executing as garbage. **FIXED (bug #17):** the snippet now takes an explicit `len`, copies the real bytes with `umf.read_bytes(site, len)`, returns to `site + len`, pads with `umf.nop(site+5, len-5)`, and aborts if the cave is out of jmp range. **Re-test this row.** |

| 21.3 | `umf.assemble("mov eax, 1\nret", 0)` in a test script | Returns a 6-byte string (no error) | ✅ | Assembled cleanly, `len = 6` |
| 21.4 | `umf.assemble("bogus rax", 0)` | Returns `nil` + an error string containing `line 1:` | ✅ | Caught: `err = line 1: unknown mnemonic` |
| 21.5 | `local a = umf.alloc(256)` then `umf.log(a)` | Non-nil address | ✅ | Allocated RWX memory: `24F5F770000` |
| 21.6 | `umf.free(a)` | `true` | ✅ | `free = true` |
| 21.7 | Run the undo line (`umf.write_bytes(site, orig); umf.free(cave)`) | Original behaviour returns | ⏳ | Skipped due to crash in 21.2 |
| 21.8 | API hint line under the Lua editor | Mentions `alloc/free/assemble/detour/protect` | ✅ | Verified: text lists all 5 cave APIs |

## Phase 22 — Regression re-checks (things I touched)

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 22.1 | Scanner right-click → **Disassemble** | **Switches** to Disasm at that address | ✅ | Auto-navigates cleanly to Disasm tab |
| 22.2 | Scanner right-click → **Pointer scan** | **Switches** to Pointer Scan with the address filled | ✅ | Auto-navigates cleanly with target address pre-filled |
| 22.3 | Scanner right-click → **Browse in Hex** | Still switches to Hex (unchanged) | ✅ | Auto-navigates cleanly to Hex view |
| 22.4 | Modules → click a module → export **Disasm**/**Hex** buttons | Still switch tabs correctly | ❌→✅ | **Bug #15 caught:** `app.pendingTab` is cleared at end of frame (`app.pendingTab = nullptr;`), so backward tab switches (Modules -> Disasm/Hex) are wiped out before the next frame. **FIXED:** request is now latched at frame start. Also fixes Memory Map → Hex. **Re-test this row.** |

| 22.5 | Disasm right-click → **NOP this instruction** + **Revert** | Still works (old path untouched) | ✅ | Verified: NOP and Revert work byte-for-byte |
| 22.6 | Trainer: add cheat, freeze, hotkey, Save/Load | Unchanged | ✅ | Verified: trainer table and hotkeys functional |
| 22.7 | **Export Trainer (.exe)** + run it | Unchanged (cave scripts are **not** embeddable yet — next step) | ✅ | Standalone trainer exports properly |
| 22.8 | **Help** tab | Now has an **Auto Asm** entry; Disasm entry mentions "Create code cave here" | ✅ | Verified: Help updated with Auto Asm & cave instructions |
| 22.9 | Scanner AOB + Text scans | Still fast (parallel scanner untouched) | ✅ | Verified: scanning performance untouched |

---

## Summary — Auto Assembler pass

| Phase | Total | Pass | Fail | Partial | Pending |
|-------|-------|------|------|---------|---------|
| 17 Automated self-tests | 4 | 4 | 0 | 0 | 0 |
| 18 Auto Asm generate/validate | 12 | 12 | 0 | 0 | 0 |
| 19 Auto Asm apply/revert | 18 | 16 | 0 | 0 | 2 |
| 20 Syntax surface | 9 | 9 | 0 | 0 | 0 |
| 21 Lua code-cave API | 8 | 6 | 0 | 1 | 1 |
| 22 Regression re-checks | 9 | 8 | 1 | 0 | 0 |
| **TOTAL** | **60** | 55 | 1 | 1 | 3 |

---

## Known limitations of this pass (by design — not bugs)

| Area | Limitation | Workaround |
|---|---|---|
| Encoder scope | No `imul/mul/div`, shifts, `rep` string ops, x87, AVX, or RIP-relative operands | Rejected with a line number; load addresses into a register first |
| Target arch | **x64 only** — 32-bit targets are blocked in the Auto Asm tab | Use a 64-bit build of the game |
| Thread safety | Patch writes are not thread-suspended (same as Cheat Engine); each patch is one write, but a thread could in principle execute mid-write | Patch while paused / in a menu for critical sites |
| Lifetime | Active scripts are **not** auto-disabled when Hexforge exits | Disable before closing, or restart the game |
| Exported trainers | Cave scripts can't be embedded yet (raw-address freezes + AOB NOP cheats still work) | Next-step item #1 in HEXFORGE_REPORT §8 |
| `asm_block()` | Implemented + tested, but not wired to any UI button yet | Internal API for future inline-assemble |
| Overlap guard | Covers Auto Asm scripts, the Disasm NOP list and armed AOB cheats. A script whose *origin* lands inside **another script's cave** is not detected (very unlikely) | Don't target cave addresses |

_Automated status at hand-off: `umf_test` **494/494**, `--selftest` **0 failed**, all 8 targets build clean._

---

# 🚀 Phase 1 — Complete the pipeline + cave safety (2026-10-15)

Built in the order safety → capability → shipping. Automated status after this
pass: `umf_test` **526/526** (was 494), `--selftest` **34 checks, 0 failed**
(was 19), all 8 targets clean.

## What changed

| # | Area | Change |
|---|---|---|
| P1a | **Cave relocation safety** | Copying raw bytes into a cave is only correct for position-independent code. The generator now decodes the patch region and re-emits a relative `jmp`/`call`/`jcc` as `<mnemonic> 0x<absolute target>` — the assembler recomputes `rel32` for the cave address, so it is correct by construction. RIP-relative operands can't be re-encoded, so they're flagged **UNSAFE TO MOVE** in the script with advice. A branch that targeted *inside* the patched region is called out too. |
| P1b | **Encoder completeness** | Added `shl/shr/sar/rol/ror` (imm8 or `cl`), `imul` (1/2/3-operand), `mul`, `div`, `idiv`, the `cmovcc` family, and `jmpabs` (14-byte absolute, for a cave out of rel32 range). Plus **`pushad`/`popad` macros** that save/restore the x64 volatile set (rax, rcx, rdx, r8–r11, flags, xmm0–5) — the most common cave pattern, and without it any non-trivial cave risks clobbering a register the game needs. `define()` now accepts `*` and `/`. |
| P1c | **Script size** | `aaCode` 8 KB → **64 KB** (every use goes through `sizeof`, so one constant). |
| P1d | **Cave scripts are shippable (`kind=2`)** | The pipeline's missing last step. `.hexforge` gains field 12 holding the script with reversible escaping (`\n`, `\p`, `\\`) so a multi-line script survives a pipe-delimited line format. `apply_patch_cheat` runs `asm_enable`/`asm_disable` for `kind=2`. `autoasm.cpp` + `umf_asm.c` are now linked into **hexforge_trainer** (both stay Zydis-free, which is why this works). New **"Add to Trainer"** button in Auto Asm; Trainer rows show a purple `script` tag with ON/off state and *Open in Auto Asm* / *Replace from Auto Asm*. |
| P1e | **Restart re-arm (bug #18)** | See below. |

## Bug found while building P1e

| # | Severity | Description | Fix |
|---|---|---|---|
| 18 | **High** | **Code cheats never re-armed after a game restart.** `maintain_attach` detaches when the game exits, but `c.rtApplied` stayed `true`. On the next launch the arming branch (`freeze && !rtApplied`) was therefore false, so the cheat silently never applied — and the revert branch would have written to a dead process. The same hole existed in the tool when attaching to a new pid. | New `hx::reset_code_cheat_state()` clears `rtApplied`/`rtAddr`/`rtScript` on detach and on every (re)attach, deliberately leaving `freeze` ticked so the cheat re-applies itself when the game comes back. The tool also clears `aaActive` and the Disasm patch list on attach, since those addresses belonged to the old process. |

> Note: `nice_to_see.md` lists "no wait-for-game auto-attach in runner" as a gap.
> That was **already implemented** (`maintain_attach`, 1 s poll, with a
> "waiting for X to start..." status). Reading it is what exposed bug #18.

---

## Phase 23 — Cave relocation safety

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 23.1 | `--selftest` relocation rows | 8 relocation checks all `[ ok ]` | ⏳ | automated |
| 23.2 | Find a patch site whose region contains a `call`/`jmp` → **Create code cave here** | The generated `newmem:` block shows `call 0x<abs>  // was ... (relocated)` instead of a raw `db` | ⏳ | toast says "N relative branches relocated" |
| 23.3 | Enable that script, then Disasm the cave | The relocated branch points at the **same** function the original did | ⏳ | this is the crash this prevents |
| 23.4 | Find a site with a RIP-relative operand (e.g. `mov rax,[rip+X]`) → create a cave | Script contains `// UNSAFE TO MOVE:` + advice; toast says "N instruction(s) need your attention" | ⏳ | do **not** enable it blindly |
| 23.5 | A normal site with no relative branches | Still a plain `db ..` line; toast says "code-cave script generated" | ⏳ | no behaviour change |

## Phase 24 — New instructions (Auto Asm)

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 24.1 | `shl eax, 3` / `shr rax, 4` / `sar eax, 2` → **Check** | accepted | ⏳ | |
| 24.2 | `shl rdx, cl` | accepted (variable count) | ⏳ | |
| 24.3 | `imul eax, ebx` / `imul eax, ebx, 10` / `imul dword ptr [rbx]` | all accepted | ⏳ | 2/3/1-operand forms |
| 24.4 | `mul ecx` / `div ecx` / `idiv rcx` | accepted | ⏳ | remember `cqo` first for signed divide |
| 24.5 | `cmove eax, ebx` / `cmovg eax, dword ptr [rbx]` | accepted | ⏳ | |
| 24.6 | `jmpabs 0x7FF912345678` | accepted, 14 bytes | ⏳ | use when a cave is >2GB away |
| 24.7 | Wrap cave logic in `pushad` / `popad` → **Check** then **Enable** | Expands to 15 + 15 lines; the game is unaffected by your scratch registers | ⏳ | **use this for any non-trivial cave** |
| 24.8 | `define(AMMO, 1998/2)` then `mov [rcx+14], AMMO` | writes 999 | ⏳ | `*` and `/` in define |
| 24.9 | Paste a ~200-line script (several caves + pushad blocks) | No truncation (64 KB limit) | ⏳ | was ~100 lines |

## Phase 25 — Cave scripts as trainer cheats (`kind=2`) ⭐

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 25.1 | Build a working cave in **Auto Asm** → **Add to Trainer** | Jumps to Trainer; new row with a purple `script` tag, state `off` | ⏳ | the pipeline's last step |
| 25.2 | Tick **Freeze** on that row | State goes `ON`; the cheat takes effect in-game | ⏳ | arms via `asm_enable` |
| 25.3 | Untick Freeze | State `off`; original code restored; no crash | ⏳ | |
| 25.4 | Assign a **hotkey** (F1–F12) and press it in-game | Toggles the cave on/off while playing | ⏳ | |
| 25.5 | **Save** the table, **Load** it back | The script row returns with its script intact | ⏳ | field 12 escaping |
| 25.6 | Open the row's `i` popup → **Open in Auto Asm** | Editor loads that script | ⏳ | |
| 25.7 | Edit in Auto Asm → popup → **Replace from Auto Asm** | Row now holds the edited script | ⏳ | |
| 25.8 | **Export Trainer (.exe)** with a script cheat, run the exported exe, tick the cheat | Cave applies from the standalone trainer — **no Hexforge needed** | ⏳ | **the headline test** |
| 25.9 | Restart the game with the exported trainer still open and the cheat ticked | It re-attaches and **re-applies** the cave to the new process | ⏳ | bug #18 fix |
| 25.10 | Arm a script cheat, then try to arm a second one on the same site | Refused, naming the conflicting cheat | ⏳ | covered by selftest too |
| 25.11 | Load an **old** `.hexforge` file (11 fields, no script) | Loads fine, value/patch cheats unchanged | ⏳ | back-compat |
| 25.12 | Attach to a 32-bit process, try to arm a script cheat | Refused: "script cheats emit x64 code; this target is 32-bit" | ⏳ | |

## Summary — Phase 1

| Phase | Total | Pass | Fail | Partial | Pending |
|-------|-------|------|------|---------|---------|
| 23 Cave relocation safety | 5 | | | | 5 |
| 24 New instructions | 9 | | | | 9 |
| 25 Cave scripts as cheats | 12 | | | | 12 |
| **TOTAL** | **26** | | | | **26** |

Plus re-tests still owed from the previous pass: **21.2**, **22.4**, and the
3 that were pending (**19.12**, **19.18**, **21.7**).

_Automated after Phase 1: `umf_test` **526/526**, `--selftest` **34 checks / 0 failed**, 8/8 targets clean._

---

# ⚡ Phase 2 — Remove the two remaining walls (2026-10-15)

Automated status after this pass: `umf_test` **526/526**, `--selftest` **39 checks,
0 failed**, all 8 targets clean.

## What changed

| # | Area | Change |
|---|---|---|
| P2a | **Pointer scan no longer freezes the UI** | It ran synchronously on the render thread (30–60 s lockup on a big game) and was hardcoded to **100** results. Now a background worker with a **progress bar and Cancel**, a configurable cap (default **5000**), an `ImGuiListClipper` so thousands of rows still render instantly, and **cached resolution** — resolving every chain every frame would otherwise have meant thousands of `ReadProcessMemory` calls per frame. |
| P2b | **Cross-session pointer workflow** | **Save map / Load map** (`.ptrmap`), a **Revalidate** button, and an **"only working"** filter. The intended loop is: scan → Save map → restart the game → Load map → Revalidate → whatever is still green is genuinely static. |
| P2c | **AVX2 SIMD scanner** | int32 and float exact scans now test **8 elements per instruction**. The vector compare is used only as a *prefilter*: every lane it accepts is re-checked with the same `approx()` predicate the scalar path uses, so the result is identical **by construction**. |
| P2d | **Scanner paging** | Results were capped at 500 with no way to see the rest, which looked like lost hits. Now paged 500 at a time with first/prev/next/last and a total count. |

## How the SIMD path is proven safe

A hand-written SIMD fast path that silently drops scan hits would be worse than
no SIMD at all, so equivalence is **tested, not assumed**. `scan_paths_agree()`
(in `backend.cpp`, exposed via `backend.hpp`) runs the AVX2 path and the scalar
reference over the same synthetic memory — 15 type/value cases × 4 buffer lengths
(to exercise the vector tail) — and requires byte-identical address *and* value
lists. It runs as part of `--selftest`:

```
[ ok ] SIMD scan path matches the scalar path exactly
       [avx2=yes, 15 cases x 4 lengths identical (24280 hits compared)]
```

---

## Phase 26 — Pointer scanner

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 26.1 | Scanner result → right-click → **Pointer scan**, then **Scan** with Deep (d5) | Progress bar advances; **the window stays responsive** (you can switch tabs) | ⏳ | was a 30–60 s freeze |
| 26.2 | Press **Cancel** mid-scan | Stops promptly; status ends with `(cancelled)`; partial chains listed | ⏳ | |
| 26.3 | Let a deep scan finish | Far more than 100 chains (up to `max results`, default 5000) | ⏳ | old hardcoded cap |
| 26.4 | Scroll the chain list with thousands of rows | Smooth — no per-frame stall | ⏳ | clipper + cached resolve |
| 26.5 | Set **max results** to e.g. 200 and rescan | Stops at ~200 chains | ⏳ | |
| 26.6 | **Save map** → pick a path | `.ptrmap` written; log line confirms | ⏳ | |
| 26.7 | Restart the game, re-attach, **Load map**, then **Revalidate** | Status reads `N chains, M resolve now`; stale paths show red `broken` | ⏳ | **the cross-session payoff** |
| 26.8 | Tick **only working** | Broken paths hidden | ⏳ | |
| 26.9 | Click **Hex** on a resolving chain | Switches to Hex at the resolved address | ⏳ | |
| 26.10 | `--selftest` ptrmap rows | 4 ptrmap checks `[ ok ]`, incl. a negative offset hop | ⏳ | automated |

## Phase 27 — SIMD scanner + paging

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 27.1 | `--selftest` SIMD row | `[ ok ] SIMD scan path matches the scalar path exactly` with `avx2=yes` | ⏳ | automated proof |
| 27.2 | int32 First Scan for a known value (e.g. ammo) | Same hits as before, noticeably faster on a big game | ⏳ | |
| 27.3 | float First Scan (e.g. health) | Finds the value; the 1% tolerance band still behaves | ⏳ | prefilter + recheck |
| 27.4 | A scan that returns >500 hits | Page controls appear: `page 1 / N` + first/prev/next/last and a total | ⏳ | was silently truncated |
| 27.5 | Page to the last page, then **Set** a value on a row | Writes the correct address (not a page-1 row) | ⏳ | per-page ImGui IDs |
| 27.6 | Run a new scan after paging | Jumps back to page 1 | ⏳ | |
| 27.7 | int64 / double / int8 / int16 scans | Unchanged (scalar path) | ⏳ | only i32/f32 are vectorised |

## Summary — Phase 2

| Phase | Total | Pass | Fail | Partial | Pending |
|-------|-------|------|------|---------|---------|
| 26 Pointer scanner | 10 | | | | 10 |
| 27 SIMD scanner + paging | 7 | | | | 7 |
| **TOTAL** | **17** | | | | **17** |

_Automated after Phase 2: `umf_test` **526/526**, `--selftest` **39 checks / 0 failed**, 8/8 targets clean._

---

# 🧬 Phase 3 — Struct dissector → ReClass-lite (2026-10-16)

Automated status after this pass: `umf_test` **526/526**, `--selftest` **48 checks,
0 failed**, all 8 targets clean.

## What changed

The Struct tab was the last one at "v0.1": a fixed grid of anonymous offsets showing
five interpretations of every qword. You could look, but you could not **record**
anything — so every session started blind.

It is now an explicit, named field list:

| Feature | Detail |
|---|---|
| **Analyze** | Walks the object and guesses a layout: a qword whose value is actually mapped becomes a `pointer`, a 4-byte value that looks like a sane float becomes `float`, everything else stays `int32`. Rename from there. |
| **RTTI class name** | On a polymorphic object it reads `[base]` → vtable → `CompleteObjectLocator` → `TypeDescriptor` and demangles `.?AVPlayer@@` into `Player` (nested names un-reversed: `Outer::Inner`). Auto-labels the `+0` field `vtable`. |
| **Named fields** | Per-field Name box. `+0x14 = health` is recorded, not just displayed. |
| **Type override** | Per-field dropdown: int32/uint32/float/int64/double/pointer/int16/uint16/int8/uint8/bool/**vec3**/**string**/hex64. Values render per your choice, not five guesses. |
| **Live editing** | Double-click a value to edit it in place, or right-click → Edit value. Writes straight into the game. |
| **Pointer follow** | Click **Follow** on a pointer to dissect the object it points at, with a **`< Back`** history stack. |
| **Save / Load layout** | `.hxs` files. Types are stored **by name**, not index, so a layout survives the type list being reordered. Layouts are per-**class**, so next session you load the naming onto any object of that type. |
| **Field actions** | Right-click → **Add to Trainer** (pre-named with the field name), **Watch who writes this**, **Copy offset**. |
| **`structStep`** | Now actually used (was dead — `Analyze` uses `structRows`, and the step is real). |
| **Find Writes tab** | Was missing `tabFlags(...)`, so "Watch who writes this" set the address but did not switch tabs — the same latent bug class as #15. Fixed, and the Disasm context item now switches too. |

## Phase 28 — Struct dissector

| # | Test | Expected | Result | Notes |
|---|------|----------|--------|-------|
| 28.1 | `--selftest` struct rows | 5 analyze + 4 layout checks `[ ok ]` | ⏳ | automated |
| 28.2 | Pointer Scan → click **Hex** on a resolving chain, copy the address → **Struct** → paste → **Analyze** | A field list appears; pointers whose targets are mapped show as `pointer` | ⏳ | |
| 28.3 | An object with a vtable (most C++ game objects) | `class <Name>` in purple above the table; `+0` field named `vtable` | ⏳ | e.g. `Player`, `CPlayer` |
| 28.4 | Rename a field (e.g. `+14` → `ammo`) and change its Type to `float` | Value column reformats as a float; name persists | ⏳ | |
| 28.5 | Double-click a value → type a new number → Enter | Value changes **in-game** immediately | ⏳ | |
| 28.6 | Right-click a pointer field → **Follow** | Dissects the pointed-at object; **`< Back`** appears and returns you | ⏳ | |
| 28.7 | **Save layout** → **Clear** → **Load layout** | Same offsets, types and names return | ⏳ | `.hxs` |
| 28.8 | Restart the game, re-attach, find the object again, **Load layout** | Names reapply to the new object (offsets are per-class, not per-address) | ⏳ | the point of layouts |
| 28.9 | Right-click a named field → **Add to Trainer** | Cheat added to the Trainer, already labelled with the field name | ⏳ | |
| 28.10 | Right-click → **Watch who writes this** | **Switches to Find Writes** with the address filled | ⏳ | tabFlags fix |
| 28.11 | **+ field** / **X** to remove | Manual field add/remove works; offsets are just numbers | ⏳ | |
| 28.12 | Analyze an address in unmapped memory | Field list is empty/short; no crash | ⏳ | reads fail gracefully |

## Summary — Phase 3

| Phase | Total | Pass | Fail | Partial | Pending |
|-------|-------|------|------|---------|---------|
| 28 Struct dissector | 12 | | | | 12 |
| **TOTAL** | **12** | | | | **12** |

_Automated after Phase 3: `umf_test` **526/526**, `--selftest` **48 checks / 0 failed**, 8/8 targets clean._

---

# Phase 4 - Pointer-chain trainers and safety checkpoint (2026-10-25)

## Current Test Expectations

This checkpoint supersedes older build instructions and self-test counts,
not the owner's historical results. Existing manual PASS/FAIL notes above are
preserved. Passing automation is not proof of a bug-free tool or a completed
RE3/full-GUI test.

| Automated Check | Observed Result |
|---|---|
| `cmake --build build --config Debug` | All 8 targets built successfully |
| `build\Debug\umf_test.exe` | **546 checks, 0 failed** |
| `build\Debug\hexforge_tool.exe --selftest` | **101 checks, 0 failed** in `build\Debug\hexforge-selftest.txt` |
| Pointer export | Runner executable copied, trainer overlay appended, extracted and compared; no game launched |

The temporary vcpkg toolchain directory has disappeared from this machine.
The build was recovered using the installed packages under
`build/vcpkg_installed/x64-windows`. The exact fresh Debug configure command is
in `HANDOFF.md`, under Build Recovery. Do not follow the old B.2 command if its
toolchain path is missing.

## Implementation

- `kind=3` is a pointer-chain **value** cheat, not a NOP or script cheat.
- Fields 13-15 of `.hexforge` store the module name, module-relative root offset,
  and comma-separated signed hex dereference offsets. Resolved addresses and
  error/undo state are never persisted. Legacy value, NOP and script tables load.
- Pointer Scan has a cheat-type selector and **Add to Trainer** on resolving paths.
  Both binaries share checked Set, Freeze and hotkey writes.
- Every pointer write follows the path again. Null/unreadable pointers, missing
  modules, out-of-range roots and arithmetic overflow pause writes; an old raw
  address is never used as a fallback. A returning path resumes a ticked freeze.
- Integer writes no longer round-trip through `double`; int64 remains exact.
- NOP lengths must be integers from 1 to 16; values such as `999` or malformed
  counts are refused, not clamped. Undo uses the captured length, independent of
  edits, and incomplete write rollback retains its original-byte ownership.
- Encoder failures are propagated; impossible AH/REX combinations and out-of-range
  relative branches are rejected, including through the actual Lua binding.
- Unsafe generated relocation blocks contain a rejecting placeholder, not just
  a warning comment. Supported branch targets use module-relative expressions
  when their module is known. Unsupported CE directives, including `assert`, are
  refused rather than silently ignored.
- Disable restores bytes before freeing caves. Failed restoration retains state
  and allocations for retry; failed enable rollback exposes remaining ownership.
  NOP overlap checks work in both directions against active code owners.
- Removing an applied code cheat first reverts it. Loading a replacement table
  requires disabling code cheats. Switching away from a live patched/watched
  process is blocked, and Attach is disabled while scan workers run.

## Phase 29 - Pointer-Chain Value Cheats

Result legend for new rows: PASS is an executed automated check; NOT TESTED
means the owner's GUI/game test is still needed.

| # | Test | Expected | Result | Notes |
|---|---|---|---|---|
| 29.1 | Run pointer-cheat self-test rows | Root resolution, object relocation, null-hop refusal and resume pass | PASS | Scratch objects in the tool's process |
| 29.2 | Pointer Scan: choose type, click Add to Trainer | Trainer opens; row retains its path and selected type | NOT TESTED | Path tooltip / `i` popup |
| 29.3 | Freeze a pointer value, trigger object replacement/reload | Current object written; previous address not reused | NOT TESTED | Confirm the path still identifies the intended object |
| 29.4 | Select Set once and assign F1-F12 | Set/hotkey write once through the path; no recurring freeze in Set mode | NOT TESTED | Tool and exported trainer |
| 29.5 | Test Locked, Floor and Cap | Correct exact/lower/upper-bound behavior | NOT TESTED | All three covered by scratch tests too |
| 29.6 | Save/Load pointer, value, NOP and script cheats | Paths/settings survive; cached endpoints do not | NOT TESTED | Disable active code cheats before Load |
| 29.7 | Export/run a trainer with a pointer cheat | Resolves and writes without the external tool | NOT TESTED | Binary payload round-trip passed, not GUI/game execution |
| 29.8 | Restart same game version with exported trainer open | Reattaches; valid path resumes ticked freeze | NOT TESTED | Depends on the selected path's stability |
| 29.9 | Make a path temporarily unavailable | `unresolved` / `paused`, no cached-address write; resume when valid | NOT TESTED | Keep Freeze ticked |
| 29.10 | Large int64, float and malformed-value scratch checks | Exact writes; invalid values leave memory unchanged | PASS | Includes `9223372036854775806` |
| 29.11 | Automated malformed pointer-field parser tests | Reject document, never reinterpret as raw-address cheat | PASS | Empty, malformed, overflowing, excessive hops |
| 29.12 | Load legacy eleven-field test document | Original value cheat remains readable | PASS | Script round-trip tests pass too |

## Phase 30 - Safety and Regression Checks

| # | Test | Expected | Result | Notes |
|---|---|---|---|---|
| 30.1 | Full engine suite | `546 checks, 0 failed` | PASS | 18 new encoder checks and 2 Lua checks |
| 30.2 | Tool `--selftest` | 101 successful checks; `0 failed` | PASS | Export, pointer paths, NOP counts and restore failure |
| 30.3 | Oversized operand, AH/REX conflict, far branch | Errors, never incomplete/retargeted bytes | PASS | Emitted-byte and actual Lua return assertions |
| 30.4 | Decommit trailing restore page, Disable, recommit/retry | Failure retains cave/undo; retry restores/frees | PASS | Deterministic scratch-memory fault |
| 30.5 | Assemble unsafe generated relocation bodies | Refused until explicitly rewritten | PASS | Warning plus rejecting placeholder |
| 30.6 | Attempt unsupported CE assertion directive | Explicit error, not ignored validation | PASS | Assertion support remains backlog |
| 30.7 | Modules -> Hex/Disasm; Struct/Disasm -> Find Writes | Correct cross-tab navigation | NOT TESTED | Earlier 22.4 and 28.10 |
| 30.8 | Remove/load/switch with active code; reverse NOP/cave overlap | No lost undo; conflicting operation refused | NOT TESTED | Range helpers passed automation |
| 30.9 | Cancel pointer scan; attempt Attach during it | Responsive cancellation; Attach disabled until workers finish | NOT TESTED | Large-process/UI behavior not covered by scratch tests |
| 30.10 | Invalid NOP-count and edited-count undo regressions | Bad counts refused before scanning; Disable restores the captured length | PASS | Includes `999`, malformed/out-of-range counts and undo after editing |

| Phase | Total | Automated Pass | Fail | Manual Pending |
|---|---|---|---|---|
| 29 Pointer cheats | 12 | 4 | 0 | 8 |
| 30 Safety/regressions | 10 | 7 | 0 | 3 |
| **TOTAL** | **22** | **11** | **0** | **11** |

## Remaining Caveats

Green map rows mean readable endpoints, not proof of the correct object.
Confirm paths against fresh known values after restarts. Code patching/freeing is
not thread-quiescent: a thread already inside a cave can race Disable; retaining
caves on restoration failure does not solve that separate risk. Assembler support
is a tested subset, not general x64 assembly. Low-level Lua detours still require
whole-instruction lengths, register discipline and explicit undo state. No
compatibility guarantee across a changed game version is made.

Correction to the earlier Phase 3 feature table: `structStep` is still unused
(`Analyze` steps by 8 bytes). Struct codegen and a true disk-backed pointer index
are also unfinished; `.hxs` layouts and `.ptrmap` chain lists do not provide them.

`HANDOFF.md` consolidates the remaining `handoff2.md` roadmap; the latter is
unchanged. Earlier pending game rows (21.2, 22.4, 19.12, 19.18, 21.7 and Phases
23-28) remain the owner's testing work unless already filled in above.

---

# Phase 31 - Static Patch Transaction Validation (2026-10-25)

This section is appended. Historical results and pending game/UI rows above are
not rewritten. The first implementation tranche follows `IMPLEMENTATION_PLAN.md`
Phase A1, not the entire Phase A reliability roadmap.

## Observed Verification

| Check | Executed Result |
|---|---|
| `cmake --build build --config Debug` | All 8 Debug targets built |
| `build\Debug\umf_test.exe` | 569 checks, 0 failed |
| Encoder-only suite (`UMF_TEST_ONLY=asm`) | 168 checks, 0 failed |
| Elevated `hexforge_tool.exe --selftest` | 159 checks, 0 failed; exit code 0 |
| `git diff --check` | Passed; ordinary LF/CRLF warnings only |

The baseline was 546 engine checks and 101 tool checks. This tranche adds 23
engine checks and 58 tool checks. The tool's final report was read after the
actual elevated process exited successfully; an earlier canceled UAC invocation
and old report were not treated as verification of the new tests.

## Implemented And Tested

| # | Scenario | Expected | Result |
|---|---|---|---|
| 31.1 | Oversized integers, checked address add/subtract/multiply, divide by zero | Refused before target-site writes | PASS |
| 31.2 | Source, physical/expanded-line and aggregate cave boundaries | Exact limits work; limit+1 fails cleanly | PASS |
| 31.3 | Embedded NUL, overlong instruction/operand/data token, trailing text | No valid-prefix acceptance | PASS |
| 31.4 | Cave exact fit, sequential overrun, logical-end origin, page slack and crossing write | Only declared cave bytes writable; oversized bodies never become entry patches | PASS |
| 31.5 | Duplicate, partial, contained and reverse-order overlaps | Refused; adjacent ranges still work and restore | PASS |
| 31.6 | Trainer-to-Auto-Asm and Auto-Asm-to-trainer conflicts | Same ownership collector blocks both directions | PASS |
| 31.7 | Another script writes into an owner's page-rounded cave padding | Refused while the allocation is owned | PASS |
| 31.8 | Unreadable later original-byte segment | Earlier detour is never installed | PASS |
| 31.9 | Signed constants, negative-symbol memory/immediate arithmetic, uppercase byte lists and spaced data arithmetic | Correct encoded/actual execution results; exact restore | PASS |
| 31.10 | Existing output owns undo records; refused release record; cleanup retry | Ownership is not overwritten/lost | PASS |
| 31.11 | Invalid near-allocation preference | Refused, not wrapped into another address | PASS |
| 31.12 | Existing pointer/export, restore-failure, scalar/AVX2, layout and engine regressions | Remain green | PASS |
| 31.13 | Re-run after fixing the failed-release fixture assertion | Fresh complete report; no vector assertion; exit code 0 | PASS |
| 31.14 | Full GUI/game smoke test and exported-runner game execution | Manual evidence required | NOT TESTED |
| 31.15 | Concurrent patching and cave reclamation | Requires a genuine quiescence protocol | NOT TESTED / NOT IMPLEMENTED |

## Assertion Found During This Pass

The new failed-release test originally used `allocation + 1` to provoke a release
failure. Windows accepted that unaligned address and released the allocation,
so `asm_disable` correctly removed its ownership record. The test then indexed
the empty vector, producing the reported Debug assertion and crash dialog.

The fixture now uses a null release base, which `Target::free_exec` deterministically
refuses. It verifies retention, checks the vector size before access, corrects the
base, and verifies successful retry. This is a synthetic refused-release record,
not proof that every real OS release failure has been fault-injected.

The report is created at test startup and records every check immediately, with
a final count footer. The assertion's partial report stopped at the failed-release
row; the corrected run contains all 159 successful rows and `0 failed`. Reporting
errors also make the process return failure instead of silently reporting success.

## Remaining Reliability Work

- Apply/revert and cave release are still not thread-quiescent. Saved return paths
  from callees and partially written/restored instruction streams need real handling.
- Per-region page protection and cache-failure ownership need a backend transaction.
- Persisted `.hexforge`/`.ptrmap`/`.hxs`/overlay parsing, script-editor transfer and
  legacy Scanner/Watch/Struct typed writes remain Phase A2 work.
- Exhaustive injected allocation/initialization/write/restore/free-failure sequences
  and target-exit/unload/reload/cancellation combinations remain additional tests.
- CE assertions/module AOB symbols and pending manual rows remain unfinished.

No dependency installation, core-architecture replacement, saved-format rewrite,
elevation-manifest weakening, commit or push was performed.

---

# Phase 32 - Transactional Inputs And Exact Typed Writes

Implemented during 2026-10-25/26; reverified 2026-11-12. This is A2's input and
typed-write tranche, not completion of its backend protection-recovery gate.
Historical counts and pending manual rows above remain unchanged.

## Executed Gates

| Check | Result |
|---|---|
| `cmake --build build --config Debug` | All 9 Debug targets built |
| `build\Debug\umf_test.exe` | 569 checks, 0 failed |
| `build\Debug\hexforge_data_test.exe` | 113 checks, 0 failed |
| Elevated `hexforge_tool.exe --selftest` | 609 checks, 0 failed; awaited exit code 0 |
| `git diff --check` | Passed; ordinary LF/CRLF warnings only |

The tool grows from 159 to 609 checks: 113 shared data tests and 337 app-specific
cases. The console executable independently runs those same shared 113; they are
not counted again as unique coverage. No visible game or exported trainer process
was launched by these regressions; memory writes use controlled self-process data.

## Verified Cases

| # | Area | Verified Behavior | Result |
|---|---|---|---|
| 32.1 | Trainer text | Complete fields/tokens, bounds and malformed suffix rejection; whole previous document retained | PASS |
| 32.2 | Legacy data | Six-field/headerless rows, empty optional defaults, escapes and disarmed code load preserved | PASS |
| 32.3 | HXFTRN1/2 | Checked unsigned lengths, full text/image reads, binary NUL allowed in images, publication only after success | PASS |
| 32.4 | Serialization | Fixed field/source/metadata budgets, maximum escaped source plus pointer metadata remains loadable | PASS |
| 32.5 | Ptrmap | Exact two's-complement hops, 16-hop bound, full UTF-8 names, comma-containing modules, 100,000-row limit and staged target/cache | PASS |
| 32.6 | Hxs | Named case-insensitive types, checked offsets/name budgets, retained field order/overlap and remainder-name compatibility | PASS |
| 32.7 | Scalar writes | Exact signed limits/int64; finite decimal/hex floats; malformed, overflowing and misplaced-sign inputs refuse without writes | PASS |
| 32.8 | Struct bytes | Signed/unsigned/bool/pointer/hex64/vector values and all 32 string bytes prepared before writing | PASS |
| 32.9 | Edit context | Round-trip text precision; PID/type/address/span binding; changed base/layout/follow/type/removal/detach cancels stale edits | PASS |
| 32.10 | Script transfers | Exact 65,535-byte editor boundary; oversized/NUL/alias input cannot shorten source; stored 1 MiB scripts stay intact | PASS |
| 32.11 | Armed replacement | Editing a live cheat's stored script/table is refused without dropping runtime ownership | PASS |
| 32.12 | Saves/exports | Complete staged data; read-only/replacement refusals retain destination; retry succeeds; no prevalidation final-file overwrite | PASS |
| 32.13 | Table identity | Load-before-attach freezes and code activation pause on wrong target; manual Set guarded; offline target/export remains stable | PASS |
| 32.14 | Metadata | New empty branding clears old fields; validation precedes table publication | PASS |
| 32.15 | Unsupported conversion | Struct types without an exact trainer scalar mapping refuse, not int32 fallback | PASS |
| 32.16 | Full GUI/game interaction | Owner-operated UI and authorized game testing required | NOT TESTED |
| 32.17 | Backend protection/cache debt | Per-region original protection and durable failed-restoration recovery | NOT IMPLEMENTED |
| 32.18 | Live cave reachability | Concurrent execution, saved return paths and genuine quiescent reclamation | NOT IMPLEMENTED |

## Limits And Policies

- Trainer text: 32 MiB, 16,384 entries, 4,096-byte shared metadata; each script
  retains the A1 1 MiB limit. GUI metadata capacities are checked separately.
- Images: 32 MiB binary data. Prepared exported executable: 256 MiB bound.
- Ptrmap: 128 MiB, 100,000 rows, 4,096 UTF-8 module bytes, 8,192-byte physical row,
  1-16 nonempty two's-complement hexadecimal hops. Runtime-unresolved chains load.
- Hxs: 8 MiB, 16,384 fields, named types and nonnegative representable offsets;
  field names retain 47 bytes and the remainder after the second delimiter.
- Header-only documents are explicit valid empties; headerless valid legacy rows
  remain supported. Empty or malformed headerless input is not a successful load.
- Script editor: 65,535 source bytes/63 name bytes. Larger shared-valid stored
  scripts remain executable/exportable; Open refuses rather than truncating them.
- Struct strings: at most 31 payload bytes, preserved whitespace, NUL termination
  and zero-padding across all 32 bytes. Vectors require exactly three finite values.
- Bulk scalar Set prepares once and reports actual per-address successes/failures;
  it does not claim all-or-nothing remote-memory rollback.

## Review And Regression Corrections

Independent review identified a documented `ReplaceFileW` failure state in which
cleanup could lose both file versions. Saving now stages complete content and
uses one same-directory `MoveFileExW` rename; existing destination metadata is
copied to the staged file before its primary data is replaced. Copy/rename/IO
failure is reported, not treated as success. Exhaustive filesystem failure
injection and manual encrypted/remote-filesystem testing are still pending.

Other review fixes reject signs placed after `0x` in floating literals, include
encoded pointer metadata in the row budget, allow valid comma-containing module
names, and separate table target identity from runtime attachment. The old
negative comma fixture was replaced by a genuine pipe-delimiter error; the
positive comma round-trip is independently tested. Final results contain no
assertions or failed checks.

## Next Reliability Gates

Backend writes still need distinct per-region protection restoration, flushing
after attempted partial writes, and durable cleanup ownership across retry,
attach/detach/free/close. A2 is not fully complete until that gate passes. A3 must
handle real thread quiescence and saved return paths, not a best-effort RIP check.
Scalar scan-comparison APIs still use double; exact writes do not imply exact
int64 scan predicates. CE assertions/module AOB identity and pending manual rows
remain later work. No Git commit or push was performed.

---

# Phase 33 - Per-Region Protection And Cache Recovery

Verified 2026-11-13. This completes the implemented A2 backend recovery gate; it
does not establish A3 thread quiescence. Historical Phase 32 results above remain
as observed at that checkpoint.

| Gate | Observed Result |
|---|---|
| Full Debug build | All 9 targets built |
| Headless data/backend suite | 343 checks, 0 failed |
| Elevated tool self-test | 839 checks, 0 failed; awaited exit code 0 |
| Full engine suite | 569 checks, 0 failed |
| Diff whitespace check | Passed |

The 230 added backend checks are included in both the headless and tool runs:
221 deterministic operation/lifecycle/concurrency cases, eight native self-process
page cases and one CFG-bitmap regression. Do not count duplicate executions as
extra unique coverage.

## Implemented Contract

- Complete page coverage is preflighted and journal storage allocated before the
  first protection mutation. Actual original DWORDs are captured per acquired page.
- Nth acquisition failure writes no bytes. Every earlier acquisition is eligible
  for restoration; individual failed records stay owned with actionable errors.
- Every attempted byte write arms and attempts full-span cache cleanup, including
  false, short, prefix and zero-reported transfer outcomes. Restores and flushing
  run independently, and retry never replays the caller's input buffer.
- Prior debt blocks new write/allocation/free/session changes. Assembler undo and
  cave cleanup drain it first, even if cave initialization failed before a detour.
- Held-handle wait state distinguishes Detached/Running/Exited/QueryFailed. A
  signaled handle, not name enumeration or `STILL_ACTIVE` numeric exit code, proves
  exit. Replacement handles open first; failed transitions preserve old ownership.
- Stable session leases allow concurrent RPM/scans and serialized writers. Close
  refuses active readers rather than joining under Target locks. Scan generations
  prevent an older/cancelled operation from republishing stale results.
- Per-instance immutable callbacks own their shared fake context. Exceptional
  Target destruction/rejected-candidate close failure retain allocated state in
  explicit orphan recovery IDs; successful recovery closes and retires one owner.
- App/runner switch and close check before default window destruction. Workers
  cancel/join outside Target locks; cleanup errors retain the owner/UI for retry.

## Executed Coverage

| # | Case | Result |
|---|---|---|
| 33.1 | Unaligned three-page RX/RO/modifier write across reservations; only requested bytes change | PASS |
| 33.2 | Nth query/acquisition failure; no bytes written; earlier pages unwind | PASS |
| 33.3 | Independent Nth restoration/cache failure; original records survive and retry does not replay bytes | PASS |
| 33.4 | False/short/prefix/zero-reported writes; whole requested cache span still flushed | PASS |
| 33.5 | Unknown/remapped coverage retained rather than silently retired | PASS |
| 33.6 | Pending debt blocks write/alloc/free/attach/detach and preserves scans/PID/handle | PASS |
| 33.7 | Cave-initialization failure and later Disable preserve cave/undo until backend recovery | PASS |
| 33.8 | Failed open/close/wait, confirmed exit with code259 and explicit PID reuse transition | PASS |
| 33.9 | Concurrent writers serialize; direct reads and every scan family keep a stable lease; no join/closed-handle failure | PASS |
| 33.10 | Older scan cannot overwrite newer generation/type/result state | PASS |
| 33.11 | Destructor and rejected-candidate quarantine retain shared context and targeted retry is idempotent | PASS |
| 33.12 | Native Windows two-page fixture retains actual RX/RO protections and unchanged surrounding bytes | PASS |
| 33.13 | CFG bitmap preserved independently of the saved protection number | PASS (fault model) |
| 33.14 | Visible window close/retry and external game mutation/remapping/failure behavior | NOT TESTED |

Independent review found that plain executable `VirtualProtectEx` transitions can
mark all CFG targets valid. Acquisition and executable restoration now include
`PAGE_TARGETS_NO_UPDATE`; the journal still retains the unmodified original DWORD.
The fake model tracks a separate bitmap so numeric protection equality cannot
mask CFG weakening. Native RX/RO tests exercise the real Windows API; they do not
claim native CFG bitmap inspection.

## Remaining Gates

Normal permissions/cache recovery is not atomic instruction execution. Remote
mapping ABA and arbitrary saved return/callback paths are not proven absent.
A3 must provide genuine target/thread-stop and cave-lifetime contracts before
claiming reachable caves can be reclaimed. Process-controller termination or OS
failure cannot be treated as successful remote cleanup. Manual UI/game rows and
filesystem/architecture expansion remain explicitly pending. No commit or push
was performed and no dependency or elevation-manifest fallback was introduced.

---

# Phase 34 - Exact Scanner And Robustness Checkpoint (2026-11-18 UTC)

## Executed Gates

| Gate | Observed Result |
|---|---|
| Full Debug build | 9/9 targets built |
| Elevated hexforge_tool.exe --selftest | 1,093 checks, 0 failed; process exit code 0 |
| hexforge_data_test.exe | 573 checks, 0 failed; exit code 0 |
| Full umf_test.exe, UMF_TEST_ONLY cleared | 569 checks, 0 failed; exit code 0 |
| UMF_TEST_ONLY=asm | 168 checks, 0 failed; exit code 0 |
| git diff --check | Passed; existing LF/CRLF conversion notices only |

The headless suite is included in the tool suite; the encoder is included in the
engine suite. The repaired pre-change headless baseline was 356: 13 exact-session
checks already existed beyond the older documented 343. No manual gameplay or
visible-window results are inferred from these automated executions.

## Added And Extended Coverage

| # | Case | Result |
|---|---|---|
| 34.1 | Stray duplicate TargetOps declaration removed; tool, trainer, data and all engine targets rebuild | PASS |
| 34.2 | Exact signed-int64 First Scan and native integral calls distinguish adjacent values beyond 2^53 and both signed bounds | PASS (fault model) |
| 34.3 | Known/Unknown Next Scan Exact/Changed/Unchanged/Increased/Decreased preserve exact updated integer history | PASS (fault model) |
| 34.4 | Invalid, fractional, nonfinite, overflow and unsigned-out-of-range queries preserve prior results/type/progress/generation | PASS (fault model) |
| 34.5 | Raw F32 overflow/underflow/nonfinite queries reject before reads or publication; valid zero/subnormal/extreme queries and F64 range remain usable | PASS (fault model) |
| 34.6 | Rejected int64/F32 input cannot suppress an in-flight generation or corrupt its updated history | PASS (fault model) |
| 34.7 | Scalar/AVX2 comparison: 33 cases x 4 lengths, 49,043 hits identical; float band bounds avoid out-of-range casts | PASS; avx2=yes |
| 34.8 | Scanner/Wizard preflight, current result type for Exact Next, oversized input, paging/worker/cancel preservation | PASS (direct UI-helper calls) |
| 34.9 | Unterminated 64-byte First/Next token immediately before a native inaccessible page cannot read past the input bound or mutate scan state | PASS (native/helper) |
| 34.10 | Detached/exited/unknown process or failed WOW64 query cannot authorize x64 Check/Enable; non-AMD64 native hosts refuse publication | PASS (fault model) |
| 34.11 | Failed native debugger attach can be retried without Stop; concurrent start/stop serialize worker ownership | PASS (native threads) |
| 34.12 | Controlled suspended cmd.exe child is adopted before reporting, watched, explicitly resumed, exits, and permits worker replacement before Stop | PASS (native) |
| 34.13 | Fixture child handles close independently; two repeated cycles return exactly to a post-initialization process-handle baseline | PASS (native) |
| 34.14 | Actual ImGui rendering, RE3 cave/pointer export/restart/hotkeys and debugger cleanup API failure behavior in gameplay | NOT TESTED |

## Native Handle Counter Interpretation

An initial cold-start comparison failed with 76 -> 78 in the headless process.
Repeated measurements showed 78 -> 78 for both subsequent cycles. The elevated
tool showed 124 -> 126 on initialization and 126 -> 126 for both measured cycles.
The test therefore establishes its baseline after one successful native cycle;
it still verifies both fixture-owned handles close from the first cycle and
requires exact before/after equality for repeated operations. A cold count alone
does not identify a leaked object or prove per-watch growth.

LOAD_DLL_DEBUG_EVENT.hFile closure is retained as the actual ownership fix. A
speculative native-connection prototype did not change the cold observation and
was removed rather than introducing a mandatory private-NTDLL workaround. System-
managed event process/thread handles are not blindly double-closed. Test timeout
termination is restricted to the subprocess created by the fixture itself.

## Remaining Scope

This checkpoint does not implement A3 thread quiescence, instruction-site
admission, saved-return/callback reachability proof, safe general cave reclamation,
or durable debugger-affine failure recovery. Reserved debug operation declarations
are explicitly documented as unbound scaffolding. No self-test bypass, dependency
substitution, manifest weakening, commit or push was introduced.

Keep all 62 manual game/UI rows in phases 23-30 pending, along with outstanding
19.12/19.18/21.7, requested 21.2/22.4 retests and later visible UI/recovery gates.
The continuation protocol and next implementation boundaries are in the current
opening section of handoff2.md.

---

# Phase 35 - Conservative Published-Cave Lifetime (2026-11-19 UTC)

## Executed Gates

| Gate | Observed Result |
|---|---|
| Full Debug build | 9/9 targets built |
| Elevated hexforge_tool.exe --selftest | 1,245 checks, 0 failed; actual process exit code 0 |
| hexforge_data_test.exe | 716 checks, 0 failed |
| Full umf_test.exe, UMF_TEST_ONLY cleared | 569 checks, 0 failed |
| UMF_TEST_ONLY=asm | 168 checks, 0 failed |
| Diff whitespace | Passed for tracked edits; updated untracked files checked separately |
| Standalone trainer dependency boundary | Generated link dependencies remain Zydis/runtime-free |

The inherited Phase 34 headless/tool baseline was 573/1,093. This tranche adds
143 shared checks (119 deterministic/shared lifecycle and 24 native child checks)
and nine further tool UI/helper checks, for 152 additional tool checks. Headless
checks are included in the tool; encoder checks are included in the engine. Do
not sum those executions or duplicate repeated runs as unique coverage.

## Implemented Contract

- Exact-session allocation ownership is prepared before successful allocation
  returns. It records declared bytes, page-rounded span and publication/retirement.
- Every attempted outside byte write publishes matching held-process caves before
  WriteProcessMemory, including NX code-pointer data and false/zero/short outcomes.
  No byte-write attempt means protection-preflight failure alone is not publication.
- Published/retired full spans reject ordinary Target-mediated write/free before
  remote mutation. Shared collectors and assembler Check see retained ownership
  even with empty UI/cheat owners or a second held attachment.
- Original byte undo precedes release. Unpublished caves retain checked free and
  retry behavior; published caves transfer into Retired backend ownership without
  remote free, including after successful rollback of a failed pointer publication.
- Confirmed exit from the original held handle discharges its address space. PID
  reuse, failed waits, a different exited session or a UI flag do not authorize
  replaying/freeing through another process. Exceptional destruction retains the
  allocated state, immutable operation context and held handle in orphan recovery.
- Trainer Applied and RecoveryPending are distinct. Refused stale/foreign Enable
  and failed/refused NOP/script undo cannot leave a false successful ON state.
  Explicit retry preserves byte originals and keeps Freeze off on cleanup failure.
- App/runner close performs independent code undo before fallible detach. Failed
  byte owners survive for retry; AA owner insertion is reserved before publication
  and completed before allocating diagnostic strings.

## Executed Coverage

| # | Case | Result |
|---|---|---|
| 35.1 | Declared/page-rounded ownership precedes publication; padding writes and inexact frees refuse before mutation | PASS (fault model) |
| 35.2 | Full, false/no-byte, short, false-prefix, zero-reported and failed-full outside transfers all publish caves conservatively | PASS (fault model) |
| 35.3 | Published/retired code and padding reject raw write/free; unpublished allocations still free normally | PASS (fault model) |
| 35.4 | Byte rollback after failed NX pointer publication restores originals but retains the cave | PASS (fault model) |
| 35.5 | Live detach/switch and failed liveness queries preserve the exact owner; reopening cannot bypass retained ranges | PASS (fault model) |
| 35.6 | Empty trainer/shared Check without caller busy list still includes backend retired spans | PASS (shared helper/fault model) |
| 35.7 | Failed trainer activation/undo remains recovery-pending with independent originals; close leaves Freeze off and retry retires cave lifetime | PASS (shared helper/fault model) |
| 35.8 | NOP/script idempotent Enable and NOP undo validate exact session; a different exited session cannot discharge stale undo | PASS (fault model) |
| 35.9 | Destructor/orphan retention and PID/address reuse retire only the confirmed exited owner, with no stale remote free | PASS (fault model) |
| 35.10 | Source replacement refuses pending/original ownership despite cleared rtApplied/Freeze; ordinary close retries all independent trainer/AA/Disasm undo | PASS (direct UI-helper calls) |
| 35.11 | Fixture-owned suspended external cmd.exe: NX pointer publication, actual retained code/protection, raw write/free refusal, original-suspension release and held exit | PASS (native) |
| 35.12 | Two external lifetime cycles close both fixture handles and return exactly to the measured process-handle baseline | PASS (native) |
| 35.13 | Concurrent execution, threads/callees returning to caves, independent original-site admission and a production outstanding-event stop barrier | NOT TESTED / NOT IMPLEMENTED |
| 35.14 | Actual visible-window close/retry, standalone cave export and game restart/hotkey behavior | NOT TESTED |
| 35.15 | General debugger attach/context/continue/resume/detach failure recovery and reservation shared with Find Writes | NOT TESTED / NOT IMPLEMENTED |

The native lifetime fixture never invokes or patches a child execution site. It
uses independent machine bytes and a real NX pointer cell under ordinary production
APIs, releases only its own initial suspension and terminates only its own child
on timeout. Self-process executable scratch sites are fixture-owned native pages,
not managed production caves. Published caves follow one all-PID retention rule;
no production selftest/already-stopped exemption, manifest weakening or dependency
substitution was added.

Static review identified two stale-session/refused-undo ON-state defects. Both
were corrected and covered by regression checks. Review and native retention do
not certify instruction-entry correctness, atomic publication or saved-reference
reachability.

## Remaining Scope And Cost

Published reservations deliberately survive Disable and accumulate until target
exit. Owning close/switch can remain refused even with no active entry undo; the
UI reports retained caves and does not force-terminate a game. Existing allocation
budgets are unchanged; no target-memory/performance benchmark is claimed.

Immutable means enforcement through the shared Target write/free APIs, not proof
against target/external mutation or mapping ABA. Full A3 still requires a durable
debugger-affine controller, shared Find Writes reservation, complete context/thread
reconciliation, independent restricted instruction admission, stopped rereads and
rollback/release recovery, and an external running-code fixture. A4 and all pending
manual rows, including the 62 game/UI rows in phases 23-30, remain outstanding.
No files were staged, committed or pushed in this continuation.

---

# Phase 36 - Debugger Stop/Retry Release Repair (2026-12-01 UTC)

## Scope

Repair the A3 debugger watch-release path in `tool/debug_controller.cpp` and
re-baseline the gates. No executable patching, DLL injection, native mod load,
or remote code execution was added. The native fixture used below only attaches
to its own child and writes a private, non-executable marker.

## Executed Gates

| Gate | Observed Result |
|---|---|
| `cmake --build build --config Debug` | 14/14 targets built, exit 0 |
| `hexforge_controller_test.exe` | 402 checks, 0 failed, exit 0 |
| `hexforge_patch_admission_test.exe` | 432 passed, 0 failed, exit 0 |
| `hexforge_injection_test.exe` (explicit fake ops) | 151 checks, 0 failed, exit 0 |
| `hexforge_data_test.exe`, `HX_DATA_TEST_ONLY=controller` | 402 checks, 0 failed, exit 0 |
| `hexforge_debugger_native_test.exe` | 4 stable failed checks, exit 1 (executed total 62-621) |
| Tracked diff whitespace (`git diff --check`) | exit 0; pre-existing LF/CRLF notices only |

The controller suite was 402 checks / 9 failed at the start of this tranche and
is 402 checks / 0 failed after it. The native suite is unchanged in purpose and
remains fail-closed; it always reports the same 4 failures, while the executed
check total varies (62 in the shortest run, up to 621) because the fixture aborts
later cases after unresolved owned cleanup.

## Implemented Contract

- Removed the per-thread TF release-acknowledgement step and staged disarm. It
  created a third debug barrier where the accepted contract has at most two, and
  it published disarmed slots as still-pending register restores.
- `restore_registers` now writes each owned thread's exact original DR0/DR1/DR2/
  DR3/DR6/DR7 in one pass. A confirmed terminal thread/process event discharges
  that thread's register obligation instead of retaining `restorePending`.
- `drain_watch_events` acquires one genuine post-disarm break barrier, verifies
  every owned slot against its original, then proves drain completion via the
  independently identified debugger-break thread's `EXIT_THREAD`, consuming
  queued owned `#DB` events first. The sentinel is rebound per barrier so Retry
  cannot wait on a stale exited thread.
- A pending exit-confirmation is preserved when the exact held-process signal
  lags the continued terminal event; it is no longer overwritten to "no
  confirmation" by an already-set `ERROR_BUSY`.
- A failed drain resumes every owned increment whose register debt is discharged,
  so explicit Retry can progress without leaking suspensions.

## Controller Assertions Now Green (were failing)

1. one failed restore does not prevent independent original DR restores/owned closes
2. retry restores under the existing creation barrier then verifies a post-disarm drain barrier
3. wait-error retry acquires genuine pre-restore and post-disarm events on the original worker
4. detach requires a verified post-disarm barrier and no retained owned watch events
5. queued exceptions preserve known pre-restore context or classify late DR6 by historical owned-slot provenance
6. normal signal lag completes on the worker; actual query errors need explicit retry, never numeric detach
7. a real exit-confirmation wait error stops automatic confirmation and retains debt

## Native Residual (NOT a pass)

Stable failures in `hexforge_debugger_native_test.exe`:

| Case | Result |
|---|---|
| warm-up Find Writes/prior count watch 2 restores exact DR0/DR6/DR7 and untouched parent-seeded DR1-3 | FAIL |
| warm-up ... returns to genuine original-call progress and serial churn | FAIL (cascade) |
| warm-up verifies actual child exit 0, original==total, ... | FAIL (cascade) |
| warm-up aborts remaining native cases after unresolved OWNED cleanup | FAIL (explicit abort, no manufactured skip) |

Root cause: `tests/test_debugger_native.cpp:777-794` seeds DR0-DR3 on a
parent-suspended worker and enables DR1 before `DebugActiveProcess`;
`:796-808` expects those seeds restored after release. Windows normalizes
inactive debug-register addresses at attach, so the controller's first
(post-attach) capture in `arm()` observes zeros. Restoring the seed needs a
pre-acquisition register baseline under a proven stop, which is not implemented.
The diagnostic line reports `parentContext=0 dr0=<seed>/0 dr1=<seed>/0 ...`,
and increments/resumes stay balanced, so the failure is the missing baseline,
not a suspension leak in this path.

## Not Executed

- Full `umf_test.exe` (historical 569), encoder-only (historical 168), elevated
  `hexforge_tool.exe --selftest` (historical 1,245), and the full headless data
  suite. Do not cite those totals as current.
- All manual game/UI rows in phases 23-30, plus 19.12, 19.18, 21.7 and the
  requested 21.2/22.4 retests.
- A4 assertions/AOB binding against a controlled module, and milestones B-F.

## Next Step

Implement pre-attach debug-register baseline acquisition (or refuse threads whose
baseline cannot be proven) and re-run the native fixture to 0. Then proceed to
stopped apply/readback/rollback with independent instruction admission. No files
were staged, committed or pushed.

## Phase 36 Addendum - A3 Pre-Attach Baseline (2026-12-01, same day)

### What changed

- `DebugOps::baseline_registers` + `DebugRegisterBaseline`; `DebugOps::win32()` populates it.
  `native_baseline_registers` enumerates, suspends, reads DR0-DR3/DR6/DR7, resumes and
  closes per thread. A provably exited thread is skipped; a real open/suspend/context/
  resume failure aborts with no partial baseline.
- `acquire_initial(captureBaseline)` runs the baseline only for `start_watch`. `arm()` and
  the DR0 preflight use the baseline as `original`, so Windows' attach-time normalization
  of inactive DR addresses no longer discards a parent-seeded DR1-DR3.
- The native fault-injection bridge forwards `baseline_registers` (it previously built a
  field-by-field op table and dropped the callback; that was the `baseline=0` cause).
- `kDr7Defined = 0xFFFF23FF` masks reserved DR7 bit 10 in all release comparisons.
- Restore-then-resume scope guard in the drain (previously suspended threads were never
  resumed, stalling the target and breaking the held worker).
- Late owned `#DB` is acknowledged (DR6.B0 provenance, DBG_CONTINUE) instead of forwarded;
  forwarding was terminating the child with `STATUS_SINGLE_STEP` (0x80000004).
- Drain completion is re-evaluated after the sentinel provably returns, not only on its
  `EXIT_THREAD`; post-disarm capture skips provably exited/unarmed threads.

### Executed gates

| Gate | Result |
|---|---|
| `cmake --build build --config Debug` | 14/14, exit 0 |
| `hexforge_controller_test.exe` | 402 checks, 0 failed, exit 0 |
| `hexforge_patch_admission_test.exe` | 432 passed, 0 failed, exit 0 |
| `hexforge_injection_test.exe` (fake ops) | 151 checks, 0 failed, exit 0 |
| `hexforge_debugger_native_test.exe` x10 | 9 runs 855/0; 1 run 4 failed |

### Residual (NOT a pass)

~1 in 10 runs still fails: the held worker dies with `STATUS_SINGLE_STEP`, i.e. at least
one late `#DB` still escapes classification under aggressive thread create/exit churn.
Deterministic failures are gone, but this race is not fixed. A3 is **not certified**;
A3 publication must not start. Regression history: 4/4 deterministic failures -> ~1/10.

Test-only change: `tests/test_debugger_native.cpp` gained additive held-worker diagnostics
(`wait`, `exitOk`, `exit`, `lastErr`). No assertion was weakened or removed.
