// ui_help.cpp — Help tab renderer (Expert RE reference, workflows, shortcuts, and message catalog).
#include "app_state.hpp"
#include "app_utils.hpp"
#include "ui_tabs.hpp"
#include "imgui.h"

void draw_help_tab(App& app) {
    (void)app;
    ui_section_header("HexForge Reference & Expert RE Guide",
                      "For any Windows process or static PE32/PE32+ binary you own or are authorized to analyze.");

    auto item = [](const char* name, const char* desc) {
        ImGui::Bullet();
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.21f, 0.88f, 0.82f, 1.0f), "%s", name);
        ImGui::SameLine();
        ImGui::TextWrapped("- %s", desc);
    };

    ImGui::BeginChild("helpc", ImVec2(0, 0), true);

    if (ImGui::CollapsingHeader("What each tab does", ImGuiTreeNodeFlags_DefaultOpen)) {
        item("TARGETS (left) & .hxproj",
             "Pick any running Windows process (search by name or PID) or click Open PE file... to load a static "
             "PE32/PE32+ binary (.exe/.dll/.sys) read-only without launching it (ADR-039). Use Open .hxproj / Save "
             ".hxproj / Close project in the header bar (or --project <path> on launch) to manage per-target session "
             "workspaces (ADR-051) — references per-tab files by relative path, binds xref ownership to the project, "
             "and never auto-enables cheats on load. Attach opens a process handle without injecting any DLL. Inject "
             "runtime loads umf_runtime.dll only when you need in-process Lua, trampoline hooks, call tracing, "
             "VEH+DR0 Find Writes, speedhack, or the DX11 overlay.");
        item("Scanner",
             "Typed value scanner (int8/16/32/64, float, double), AOB byte-signature scanner, and UTF-8/UTF-16 string "
             "scanner. int32 and float scans use an AVX2 fast path when available. Unknown first-scan candidate cap is "
             "RAM-aware and configurable in Settings. Results are paged (500/page). Right-click -> Add to Trainer / "
             "Watch / Hex / Disasm.");
        item("Trainer",
             "Manages value, pointer-chain, AOB NOP, code-cave, and Lua entries. Supports multi-select, column sorting, "
             "search/health filtering, Ctrl+Z undo, hotkey map, Health validation with C3 Zydis AOB Migrator (ADR-055), "
             "and parameterized FLiNG-style controls (Toggle, Apply + Value, Stepper < val >, 2-column layout, live "
             "umf.param bindings, optional Update URL, ADR-054). Export produces a single self-contained .exe carrying "
             "the embedded runtime, fonts, #THEME, and #LAYOUT.");
        item("Snapshots",
             "Read-only memory-mapped streaming capture (4 MiB buffer) and sliding-window diff (64 KiB-aligned "
             "MapViewOfFile, peak RAM ~40 MiB even for multi-GB snapshots, ADR-038). Pick A and B, click Diff, switch "
             "Auto / Hex / Int / Float, and Copy or Save diff (.txt / .json). Files persist as HXSNAP01 under "
             "%LOCALAPPDATA%\\HexForge\\snapshots\\.");
        item("Cluster",
             "Weighted read-only peer discovery from a seed object (reachable from Find Writes or Struct). Samples "
             "structural fields around the seed, scans writable memory (cap 200; refuses non-writable seeds), shows "
             "per-field distinctiveness weights, and lets you pick a field offset for Set all / Freeze all / Add all.");
        item("Trace",
             "Observation-only function call tracer running at C speed inside the injected runtime. Records per-register "
             "argument histograms, return histogram, arg->return correlations, and entry-to-entry timing. Use Save as "
             "Baseline A + Diff vs Baseline A (Trace Diff, ADR-044) to isolate action-exclusive or spiked register values "
             "with one-click Struct/Cluster/Lua-filter shortcuts.");
        item("Pointer Scan",
             "Searches for module+offset pointer chains to an address with progress and Cancel. Save map, restart the "
             "target, Load map, and Revalidate. Green means the chain currently reaches readable memory — verify the "
             "live value before promoting to a restart-tolerant pointer cheat.");
        item("Find Writes",
             "Two opt-in backends: Hardware BP (default — external debugger + DR0) and VEH+DR0 (in-process, ADR-053 — "
             "requires injected runtime; uses a permanent lock-free VEH + 15 ms thread-sweep worker with shared "
             "DR0-DR3 arbitration and exact per-thread DR0/DR7 restore, avoiding the external debug-detach window). "
             "Both capture full register + 4-word stack context with one-click Copy and Struct/Hex/Cluster jumps. "
             "Once VEH+DR0 is used in a target, Stage B DLL unload is permanently blocked for that process lifetime "
             "so late #DB exceptions never land on unmapped code.");
        item("Disasm",
             "Zydis x64 disassembler with module+offset navigation, < Back / Fwd > history, Compact density, inline "
             "local PDB symbols (ADR-040), persistent labels/notes, .pdata Functions browser & 2-hop Static Call Tree "
             "(ADR-041), Export .asm / .map, Stage PE NOP (in Static PE mode, ADR-042), and Generate Lua observation / "
             "{mutate=true} hooks (ADR-046).");
        item("Auto Asm",
             "Syntax-highlighted x64 auto-assembler with live per-line byte preview, autocomplete, hover ISA docs, "
             "reference/template sidebar, line-number error jump, and Ctrl+F/H/Z/Y. Check validates caves, labels, "
             "asserts, aobscanmodule, and admission without writing; Enable applies under a thread-stopped debugger "
             "barrier with readback; Disable restores exact original bytes and retains published caves until target exit.");
        item("Hex",
             "Raw memory inspector (256 B..4 KB window), Live change highlighting, Data Inspector (int/float/double), "
             "module+offset Go, inline byte editing, search, and Copy as hex / C array.");
        item("Struct",
             "Live struct dissector with RTTI class detection, editable struct/field names and types, + field modal, "
             "Capture Baseline + Changed only diff, side-by-side Compare B instance view (ADR-045), bounded Region "
             "Timeline & Hard-Logic Finder (0..1 floats / small enums, ADR-056), pointer Follow / < Back, save/load "
             ".hxs layouts, and C++ header export with static_assert sizeof/offsetof.");
        item("Watch",
             "Pin arbitrary addresses for live monitoring and optional freezing without adding them to a trainer document.");
        item("Memory Map",
             "All virtual memory regions of the target (Base, Size, Protection, State, Type, Module). Click a region "
             "to open in Hex or copy the region table.");
        item("Modules",
             "Loaded images (or Static PE) with Exports, PE Import Table (IAT, ADR-048) with one-click FF 15 / FF 25 "
             "indirect-call XREFs (ADR-049), module Strings (UTF-8 / UTF-16LE) with RIP-relative String XREFs "
             "(ADR-047), local PDB loading (ADR-040), and external .map / Ghidra JSON / Il2CppDumper script.json "
             "symbol import (ADR-050).");
        item("Settings",
             "Nine curated dark RE-tool themes (Obsidian default, Dracula, Catppuccin Mocha, One Dark Pro, Midnight "
             "Disasm, Phosphor Dark, Cobalt Navy, Nord, Monokai Pro; fixed brand violet #7D5CFF; per-theme syntax "
             "tokens), hardware-aware limits (snapshot cap, trace ring, scan candidate cap), Expert mode "
             "acknowledgement, experimental speedhack, elevation status, opt-in Check for Update (GitHub Releases), "
             "and OFL licenses.");
        item("Runtime",
             "In-process Lua IDE (syntax highlighting, autocomplete, umf.* API browser, RE cookbook, snippet library, "
             "persisted REPL history) over \\\\.\\pipe\\umf-studio-<pid> (supports up to 4 concurrent clients with "
             "overlay ownership handoff so Studio and an exported Trainer share one runtime, ADR-058). Supports up to "
             "128 hooks, opt-in {mutate=true} register mutation, umf.param/capture_ptr, umf.unhook verification, "
             "mitigations, live log, and fail-closed De-inject runtime (ADR-052: refuses while any patch, cave, hook, "
             "trace, watch, overlay callback, or second IPC client is active). Exported trainers embed this runtime "
             "as RCDATA 201 and extract/inject it to %TEMP%\\hexforge-runtime-<hash>.dll.");
        item("v2.6.0 Highlights",
             "Multi-client IPC with overlay handoff (ADR-058); Pointer Scanner 2 Compare maps (.ptrmap) with deviation "
             "slider & module filter (ADR-059); [Category] 2-column trainer grid & Pre-Flight Readiness Audit (ADR-060); "
             "in-game 1.8s HUD toasts & live < val > overlay steppers (ADR-061); Struct Split Player vs Enemy finder & "
             "team hook codegen (ADR-062); Watch 10 Hz sparklines & Find Writes 1-click +Promote to Trainer (ADR-063).");
        item("Log",
             "Chronological action log mirrored to hexforge.log next to the exe. Unhandled crashes write hexforge-crash.dmp.");
    }

    if (ImGui::CollapsingHeader("Expert RE Workflows")) {
        item("1. Find & patch a shared writer",
             "Attach -> Scanner (narrow target address) -> right-click Watch who writes -> trigger target action -> "
             "inspect hit registers -> Disasm -> right-click Create code cave here -> Check -> Enable (or +NOP cheat).");
        item("2. Reverse an unknown struct & export C++",
             "Capture object base from Find Writes (RCX/RDX) or Pointer Scan -> click Struct[rcx] -> Analyze -> rename "
             "fields and set types -> Follow nested pointers -> Save layout (.hxs) -> Export C++ header.");
        item("3. Diff two process states without guessing types",
             "Snapshots -> choose Module or Writable scope -> Capture (state A) -> trigger state change in target -> "
             "Capture (state B) -> select A and B -> Diff -> switch Auto/Hex/Int/Float -> Inspect in Hex/Struct or Save diff.");
        item("4. Discover peer objects from one known instance",
             "From a known struct base (Find Writes or Struct) -> Cluster [rcx] -> review sampled field weights -> "
             "Scan writable memory -> pick a target field offset -> inspect or bulk-edit peer instances.");
        item("5. Profile a hot function without changing behavior",
             "Inject runtime -> Disasm or Modules -> find function entry -> Trace tab -> Start trace -> exercise target -> "
             "Stop trace -> inspect argument/return histograms, correlations, and entry-to-entry timing -> Save JSON.");
        item("6. Prototype hooks & memory analysis in Lua",
             "Inject runtime -> Runtime tab -> open the Cookbook or umf.* API browser -> test in REPL or editor -> "
             "use umf.hook(addr, fn) for observation or {mutate=true} for register edits -> save reusable snippets.");
        item("7. Package a standalone executable",
             "Trainer tab -> verify Health (Validate All / Record version for AOB cheats) -> review hotkeys & layout -> "
             "Export Trainer / Export As -> confirm in Export Preparation modal -> test the single .exe without Studio.");
    }

    if (ImGui::CollapsingHeader("Keyboard Shortcuts")) {
        if (ImGui::BeginTable("help_keys", 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Shortcut", ImGuiTableColumnFlags_WidthFixed, 150.0f);
            ImGui::TableSetupColumn("Where", ImGuiTableColumnFlags_WidthFixed, 140.0f);
            ImGui::TableSetupColumn("Action");
            ImGui::TableHeadersRow();
            const char* rows[][3] = {
                {"Ctrl+Z / Ctrl+Y", "Auto Asm, Lua", "Undo / Redo in the syntax-highlighted code editor"},
                {"Ctrl+Z", "Trainer", "Undo last row edit / reorder / delete (safe while code cheats active)"},
                {"Ctrl+F / Ctrl+H", "Auto Asm, Lua", "Find / Find & Replace in the code editor"},
                {"Tab / Enter", "Auto Asm, Lua", "Accept autocomplete suggestion"},
                {"Ctrl+Enter", "Runtime REPL", "Execute current Lua snippet"},
                {"Up / Down", "Runtime REPL", "Browse persisted command history"},
                {"Double-click", "Disasm", "Follow branch/call target"},
                {"F1 - F12", "Trainer / Exported", "Trigger bound cheat hotkeys (toggle freeze or set once)"},
                {"Insert", "In-Game / Studio / Trainer", "Hide or show the injected DX11 in-game overlay completely"},
                {"Ctrl+Insert", "Global (Exported Trainer)", "Bring the exported Trainer window to front (topmost toggle)"},
                {"Ctrl+Shift+Insert", "Global (Studio)", "Bring HexForge Studio to front (topmost toggle, zero conflict with Trainer)"},
                {"Ctrl+Click / Shift+Click", "Trainer", "Multi-select rows for bulk Enable / Disable / Delete (click selected row again to unselect)"},
            };
            for (const auto& r : rows) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn(); ImGui::TextUnformatted(r[0]);
                ImGui::TableNextColumn(); ImGui::TextDisabled("%s", r[1]);
                ImGui::TableNextColumn(); ImGui::TextWrapped("%s", r[2]);
            }
            ImGui::EndTable();
        }
    }

    if (ImGui::CollapsingHeader("Message Catalog (What does this refusal mean?)")) {
        item("cave body refused: ...",
             "The cave body violates structural safety rules (e.g., an internal branch leaves the cave, unbalanced RSP, "
             "or non-leaf instructions without Expert mode). Enable Expert mode only if you have audited the instructions, "
             "or pick a non-branching site.");
        item("only mov-eax imm32, rel32 jmp, or 14-byte absolute jmp is supported",
             "Auto Asm entry-form admission only permits certified entry transfers (leaf mov eax, imm32 or jmp to a "
             "verified cave). Use alloc(newmem,...) + jmp newmem rather than raw inline instruction replacement.");
        item("assertion bytes do not match the held target",
             "An assert(addr, bytes) directive failed against live target memory. The target build or address differs "
             "from the script; nothing was written.");
        item("AOB pattern must contain at least one fixed byte",
             "An all-wildcard pattern (e.g. '?? ?? ?? ??') would match every address and is rejected fail-closed.");
        item("snapshot refused: needed > 80% of available RAM / exceeds cap",
             "The selected capture scope exceeds either your Settings snapshot cap or 80% of currently free host RAM. "
             "Raise the cap in Settings or switch to Module / Range scope.");
        item("runtime already active in pid ... - connected to existing pipe",
             "The target already has a HexForge runtime loaded (e.g., from a standalone trainer). Studio reused the "
             "existing IPC pipe instead of injecting a duplicate DLL.");
        item("runtime DLL held by target - scheduled for delete on reboot",
             "Windows cannot delete an extracted %TEMP%\\hexforge-runtime-<hash>.dll while the target still maps it. "
             "Closing the target (or rebooting) releases and removes the file.");
        item("instruction at ... is a branch or RIP-relative - cannot auto-relocate",
             "Create code cave refused to emit a broken template because the chosen instruction uses RIP-relative "
             "addressing or branches out of the cave. Pick an adjacent non-branching instruction.");
    }

    ImGui::EndChild();
}
