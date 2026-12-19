// ui_help.cpp — Help tab renderer (Expert RE reference, workflows, shortcuts, and message catalog).
#include "app_state.hpp"
#include "ui_tabs.hpp"
#include "imgui.h"

void draw_help_tab(App& app) {
    (void)app;
    ImGui::TextColored(ImVec4(0.49f, 0.36f, 1.0f, 1.0f), "HexForge Reference & Expert RE Guide");
    ImGui::TextDisabled("For any Windows process you own or are authorized to analyze. "
                        "Live-process analysis only (static PE file mode without a running process is on the roadmap).");
    ImGui::Separator();

    auto item = [](const char* name, const char* desc) {
        ImGui::Bullet();
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.21f, 0.88f, 0.82f, 1.0f), "%s", name);
        ImGui::SameLine();
        ImGui::TextWrapped("- %s", desc);
    };

    ImGui::BeginChild("helpc", ImVec2(0, 0), true);

    if (ImGui::CollapsingHeader("What each tab does", ImGuiTreeNodeFlags_DefaultOpen)) {
        item("TARGETS (left)",
             "Pick any running Windows process (search by name or PID). Attach opens a handle for memory reading, "
             "scanning, disassembly, snapshots, and external patches without injecting any DLL. Inject runtime loads "
             "umf_runtime.dll into the target only when you need in-process Lua, trampoline hooks, call tracing, "
             "speedhack, or the DX11 overlay. Green [runtime] indicates the pipe is connected.");
        item("Wizard",
             "Guided 4-step workflow for quickly isolating a changing numeric value (e.g. a counter, health, or balance) "
             "and promoting it into the Trainer without configuring scanner options manually.");
        item("Scanner",
             "Typed value scanner (int8/16/32/64, float, double), AOB byte-signature scanner, and UTF-8/UTF-16 string "
             "scanner. int32 and float scans use an AVX2 fast path when available. Unknown first-scan candidate cap is "
             "RAM-aware and configurable in Settings. Results are paged (500/page). Right-click -> Add to Trainer / "
             "Watch / Hex / Disasm.");
        item("Trainer",
             "Manages value, pointer-chain, AOB NOP, code-cave, and Lua entries. Supports multi-select, column sorting, "
             "search/health filtering, Ctrl+Z undo, hotkey map, and Health validation (OK / Changed / Broken / Paused / "
             "Unknown) with #VERSION build records. Export Trainer / Export As produces a single self-contained .exe "
             "carrying the embedded runtime, fonts, #THEME, and #LAYOUT — all five cheat kinds, overlay, and speedhack "
             "work standalone with no Studio installed.");
        item("Snapshots",
             "Read-only capture of target memory and semantic diff of two snapshots (Module, Writable, All, or Range "
             "{base,size} scope; hardware-aware size cap in Settings). Pick A (older) and B (newer), click Diff, switch "
             "between Auto / Hex / Int / Float display modes, and Copy or Save diff (.txt / .json). Snapshots persist "
             "as HXSNAP01 files under %LOCALAPPDATA%\\HexForge\\snapshots\\ with a Load button per on-disk row.");
        item("Cluster",
             "Weighted read-only peer discovery from a seed object (reachable from Find Writes or Struct). Samples "
             "structural fields around the seed, scans writable memory (cap 200; refuses non-writable seeds), shows "
             "per-field distinctiveness weights, and lets you pick a field offset for Set all / Freeze all / Add all.");
        item("Trace",
             "Observation-only function call tracer running inside the injected runtime. Records per-register argument "
             "histograms, return value histogram, strong arg->return correlations, and entry-to-entry timing (gap "
             "between consecutive calls) in a configurable lock-free ring (4096-65536 in Settings). Recording is manual "
             "Start / Stop; stopping saves JSON under %LOCALAPPDATA%\\HexForge\\traces\\ with Reveal in Explorer.");
        item("Pointer Scan",
             "Searches for module+offset pointer chains to an address with progress and Cancel. Save map, restart the "
             "target, Load map, and Revalidate. Green means the chain currently reaches readable memory — verify the "
             "live value before promoting to a restart-tolerant pointer cheat.");
        item("Find Writes",
             "Attaches as the target's debugger and arms a CPU hardware breakpoint to catch exact instructions writing "
             "or reading an address, capturing full register + stack context with one-click Copy and Struct/Hex/Cluster "
             "jumps. Click Stop to detach cleanly. KNOWN LIMITATION: in the debug-detach window under heavy thread "
             "churn, Windows can deliver a queued breakpoint exception after detach and terminate the target "
             "(STATUS_SINGLE_STEP — documented Windows debug-API limitation, LLVM PR #115712). Opt-in only.");
        item("Disasm",
             "Zydis x64 disassembler with module+offset navigation, < Back / Fwd > history, Compact row density, "
             "labels/notes (persisted per module+RVA), Export .asm / .map, and Show callers (static rel32 xrefs). "
             "Right-click to Follow, NOP/patch (with Revert), Copy as AOB, Show in Hex, Watch writes, or Create code cave.");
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
             "pointer Follow / < Back, save/load .hxs layouts, and C++ header export with static_assert sizeof/offsetof.");
        item("Watch",
             "Pin arbitrary addresses for live monitoring and optional freezing without adding them to a trainer document.");
        item("Memory Map",
             "All virtual memory regions of the target (Base, Size, Protection, State, Type, Module). Click a region "
             "to open in Hex or copy the region table.");
        item("Modules",
             "Loaded images with base, size, path, and filterable exported functions (Disasm/Hex buttons per export).");
        item("Settings",
             "Nine curated dark RE-tool themes (Dracula default, Catppuccin Mocha, One Dark Pro, Obsidian, Midnight "
             "Disasm, Phosphor Dark, Cobalt Navy, Nord, Monokai Pro; fixed brand violet #7D5CFF; per-theme syntax "
             "tokens), hardware-aware limits (snapshot cap, trace ring, scan candidate cap), Expert mode "
             "acknowledgement, experimental speedhack, elevation status, and OFL licenses.");
        item("Runtime",
             "In-process Lua IDE (syntax highlighting, autocomplete, umf.* API browser, RE cookbook, snippet library, "
             "persisted REPL history) over \\\\.\\pipe\\umf-studio-<pid>. Supports up to 128 hooks, opt-in {mutate=true} "
             "register mutation, umf.unhook verification, mitigations, and live log. Exported trainers embed this runtime "
             "as RCDATA 201 and extract/inject it to %TEMP%\\hexforge-runtime-<hash>.dll on demand.");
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
                {"Ctrl+Click / Shift+Click", "Trainer", "Multi-select rows for bulk Enable / Disable / Delete"},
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
