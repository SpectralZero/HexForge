// ui_help.cpp — Help tab renderer (moved verbatim out of app.cpp).
#include "app_state.hpp"
#include "ui_tabs.hpp"
#include "imgui.h"

void draw_help_tab(App& app) {
    (void)app;
    ImGui::TextColored(ImVec4(0.49f, 0.36f, 1.0f, 1.0f), "What each tab does");
    ImGui::Separator();
    auto item = [](const char* name, const char* desc) {
        ImGui::Bullet();
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.21f, 0.88f, 0.82f, 1.0f), "%s", name);
        ImGui::SameLine();
        ImGui::TextWrapped("- %s", desc);
    };
    ImGui::BeginChild("helpc", ImVec2(0, 0), true);
    item("TARGETS (left)", "Pick a process (search by name or PID). Attach = read/write its memory. Inject runtime = load the engine for hooks/overlay (not needed for scanning). Green [runtime] = already injected.");
    item("Wizard", "Start here. A guided 4-step flow: choose Health/Money/Ammo/Speed/Other, enter the in-target number, change it and say up/down/same, then click 'Make cheat' to drop it straight into the Trainer. No scanner knowledge needed.");
    item("Scanner", "Find a value. Set type (int32 first; HP is often float; money often double), type the number, First Scan. Change it in-game, pick increased/decreased, Next Scan. Repeat to a few results. int32 and float scans use an AVX2 fast path when your CPU has it. Results are paged (500 per page) - use the page buttons to see them all. Right-click a result -> Add to Trainer / Watch / Hex / Disasm. 'First Scan (unknown)' when you don't know the number. Switch 'search' to AOB pattern (byte signature, survives updates) or Text string.");
    item("Trainer", "Saved value, AOB NOP, cave-script and pointer-chain cheats. Pointer cheats re-resolve the path before each write; if the path is broken, writes pause rather than reuse an old address. Toggle mode flips Freeze; Set once writes on the hotkey. Locked/floor/cap freezes and F1-F12 hotkeys work in-game. Save/Load preserves paths in .hexforge, and Export Trainer embeds them in a shareable executable that waits for the game.");
    item("Pointer Scan", "Search for module+offset paths to an address using the background scan, progress and Cancel. Save map, restart the game, Load map, then Revalidate. Green means the path currently reaches readable memory, not proof it is the right object; compare it to the value you found again. Choose a cheat type and click Add to Trainer to save a resolving path as a restart-tolerant value cheat.");
    item("Find Writes", "Becomes the target's debugger and arms a CPU hardware breakpoint to catch the exact instructions that write/read an address. This is how you find shared code (e.g. the ammo-decrement that hits every weapon) to NOP in Disasm. Click Stop to detach cleanly. KNOWN LIMITATION: this is the only feature that uses Windows hardware breakpoints; in the debug-detach window under heavy thread churn Windows can deliver a breakpoint exception after detach and terminate the target (STATUS_SINGLE_STEP). Documented Windows debug-API limitation (LLVM PR #115712, GDB windows-nat.c), not a HexForge defect; HexForge fails closed but the target can die. Measured 1/40 idle, 5/40 under contention. Opt-in only.");
    item("Disasm", "CPU instructions at an address (Zydis). Auto-updates when you jump here from elsewhere. Double-click (or right-click Follow) a jump/call to navigate, '< Back' returns. Right-click to NOP/patch (with Revert), Copy as AOB, Show in Hex, Watch who writes, or 'Create code cave here' to build an Auto Asm script for that instruction.");
    item("Auto Asm", "The pro feature: an auto assembler. It allocates a code cave in the target (near the patch site so a 5-byte jmp reaches it), assembles your instructions into it, and redirects the target's code there - so one patch covers EVERY weapon/entity instead of freezing one value. 'Check' validates the whole script (caves, labels, encodings) without writing anything; 'Enable' applies it through a stopped/debugger barrier with entry and cave readback; 'Disable' restores original bytes and retains published caves until target exit. Easiest start: Find Writes -> Disasm -> right-click -> Create code cave here.");
    item("Hex", "Raw bytes at an address. Pick a view size (256 B..4 KB), page with the arrows or mouse wheel. Tick 'Live' to re-read every frame - changed bytes flash red; the Data Inspector shows int/float/double. Click a byte to edit it. Unmapped rows show ??.");
    item("Struct", "A struct-dissector view. Enter a base address (from a Pointer Scan result or Hex) and click Analyze: it guesses the field layout (pointers, floats, ints) and reads the RTTI class name if the object has a vtable. Then NAME the fields you work out, change a field's Type, double-click a value to edit it live, and click Follow on a pointer to walk into the next object ('< Back' returns). Save layout / Load layout store the naming per class, so next session you load it onto any object of that type. Right-click a field for Add to Trainer / Watch who writes / Copy offset.");
    item("Watch", "Pin addresses to see their values live and freeze them, without building a trainer. Right-click a Scanner result -> Add to Watch.");
    item("Memory Map", "All memory regions of the target with protection (RW-, R-X...). Click a region to jump to it in Hex.");
    item("Modules", "Loaded DLLs with base + size. Click a module to list its exported functions (filterable); each export has Disasm/Hex buttons - the fastest way to find a function to hook or patch.");
    item("Settings", "Appearance: five professional themes (Dracula default) with a fixed brand violet, switched live and saved to hexforge.ini. Inter is the UI font and JetBrains Mono is used for code, hex and script surfaces. The selected theme is embedded as #THEME in exported trainers, so the standalone exe matches the Studio.");
    item("Runtime", "Only after Inject runtime: talk to the engine over its pipe - mitigations, hook/mod lists, and sandboxed Lua, with a live log. Lua has read/write/aob/nop/hook plus alloc/assemble/detour, an opt-in {mutate=true} hook whose fifth ctx argument can write captured registers/floats and skip the original, and umf.unhook(id) to restore one hook. umf.unhook returns true only after the target bytes verify restored and false for an already-inactive id; hook ids are slot-based and reused, so clear the id after unhooking. All of this scripts reload-safe, all-weapon and code-cave cheats (see snippets).");
    item("Log", "What the tool did. A full copy is also written to hexforge.log next to the exe. Crashes write hexforge-crash.dmp.");
    ImGui::Separator();
    ImGui::TextWrapped("Quick infinite-ammo recipe: Attach -> Scanner int32 = ammo -> shoot -> Next Scan decreased -> repeat to 1-3 results -> right-click -> Add to Trainer -> set Value + tick Freeze (or assign F1).");
    ImGui::TextWrapped("Values changing too fast? That is normal - lots of memory (positions, timers, animation, RNG) updates every frame. Lock onto the steady one: use 'changed/unchanged' between actions, or open the address in Hex with Live on and watch which bytes stop moving when you act. Health is usually float; ammo/money usually int; big money sometimes double.");
    ImGui::EndChild();
}
