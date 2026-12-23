// app_patch.cpp — patch engine, detour installation, address resolution, and
// instruction-block relocation (moved verbatim out of app.cpp).
#include "app_patch.hpp"
#include "app_utils.hpp"
#include "debug_controller.hpp"
#include "hook_expr.hpp"

#include <Zydis/Zydis.h>

#include <cstdint>
#include <cstdio>
#include <new>
#include <string>
#include <string_view>
#include <vector>
bool import_aa_editor(App& app, std::string_view source, std::string_view name,
                             std::string* error) {
    auto fail = [&](const std::string& why) {
        app.aaStatus = "editor import failed: " + why;
        app.aaErr = true;
        app.aaErrLine = 0;
        app.addlog(app.aaStatus);
        return input_error(error, why);
    };
    if (!fits_ui_text(source, sizeof(app.aaCode)))
        return fail("source must be NUL-free and at most 65535 bytes (the shared assembler limit remains 1 MiB)");
    if (!fits_ui_text(name, sizeof(app.aaName)))
        return fail("script name must be NUL-free and at most 63 bytes");
    try {
        // Inputs may alias the old editor. Stage both before publishing either.
        std::string nextSource(source), nextName(name);
        copy_ui_text(app.aaCode, nextSource);
        copy_ui_text(app.aaName, nextName);
    } catch (const std::bad_alloc&) { return fail("not enough memory to import the editor text"); }
    app.aaErr = false;
    app.aaErrLine = 0;
    return true;
}

bool replace_cheat_source(hx::Cheat& cheat, std::string_view source, std::string* error) {
    if (cheat.kind != 2) return input_error(error, "not an auto-assembler cheat");
    if (hx::code_cheat_owns_memory(cheat)) return input_error(error, "disable the active or recovery-pending script before replacing its source");
    if (source.size() > hx::kMaxAsmSource || source.find('\0') != std::string_view::npos)
        return input_error(error, "replacement source is over the shared 1 MiB limit or contains NUL");
    try {
        std::string staged(source);
        cheat.script.swap(staged);
    } catch (const std::bad_alloc&) { return input_error(error, "not enough memory to replace the source"); }
    return true;
}

// Thread-stopped write where the target supports it.
//
// A raw WriteProcessMemory can be observed by a thread executing the bytes being
// replaced and kill the game. write_code suspends the target's threads, proves
// none is parked mid-instruction, writes, and resumes. Models without thread
// control fall back to the ordinary write, which is how the tests drive this.
static bool safe_code_write(App& app, uintptr_t addr, const std::vector<uint8_t>& bytes,
                            const std::vector<uint32_t>& boundaries, std::string& error) {
    if (app.target.can_write_code())
        return app.target.write_code(addr, bytes.data(), bytes.size(), boundaries, &error);
    error.clear();
    return app.target.write(addr, bytes.data(), bytes.size());
}

// Write a patch, saving original bytes for one-click revert. `boundaries` lists
// the offsets inside the range where a suspended thread may sit and still be
// safe: the start of every whole instruction being replaced.
void apply_patch(App& app, uintptr_t addr, const std::vector<uint8_t>& bytes,
                        const std::string& desc,
                        const std::vector<uint32_t>& boundaries) {
    std::vector<hx::ActiveScript> busy = code_patch_owners(app);
    std::string conflict = hx::patch_conflict(addr, bytes.size(), busy);
    if (!conflict.empty()) { app.addlog("patch refused: " + conflict); return; }
    std::vector<uint8_t> orig(bytes.size());
    if (!app.target.read(addr, orig.data(), orig.size())) { app.addlog("patch: read failed"); return; }
    std::string error;
    if (!safe_code_write(app, addr, bytes, boundaries, error)) {
        app.addlog("patch refused: " + (error.empty() ? std::string("the write failed") : error));
        app.toast("patch refused - see Log");
        return;
    }
    app.patches.push_back({addr, orig, desc, boundaries});
    app.toast(desc);
    app.addlog("patched " + desc);
}

void revert_patch(App& app, size_t idx) {
    if (idx >= app.patches.size()) return;
    auto& p = app.patches[idx];
    std::string error;
    if (p.cave) {
        // A detour: restore the entry through the same thread-stopped path the
        // installer used, then retire the cave it owns.
        hx::DetourResult detour;
        detour.ok = true;
        detour.site = p.addr;
        detour.total = p.orig.size();
        detour.original = p.orig;
        detour.boundaries = p.boundaries;
        detour.cave = p.cave;
        if (!hx::revert_detour(app.target, detour, &error)) {
            app.addlog("revert failed; patch retained for retry: " + p.desc +
                       (error.empty() ? "" : " - " + error));
            return;
        }
    } else if (!safe_code_write(app, p.addr, p.orig, p.boundaries, error)) {
        app.addlog("revert failed; patch retained for retry: " + p.desc +
                   (error.empty() ? "" : " - " + error));
        return;
    }
    app.addlog("reverted " + p.desc);
    app.patches.erase(app.patches.begin() + idx);
}

// UI wrapper: install the verified detour through the shared implementation in
// autoasm (so the probe and the tests exercise the exact product path), record
// it in the patch list, and report the outcome.
bool install_auto_detour(App& app, uintptr_t site) {
    // A live Find Writes watch holds the debugger mutation barrier, so a code
    // patch cannot be installed until it is stopped. Say so plainly instead of
    // letting the allocator fail with an opaque "could not allocate a cave".
    if (app.vehWatchRunning) {
        app.addlog("detour refused: an in-process VEH+DR0 Find Writes watch is active; stop the watch first");
        app.toast("stop VEH+DR0 watch first");
        return false;
    }
    if (hx::debugger_process_reserved(app.target.pid())) {
        app.addlog("detour: a Find Writes/debugger session is still active; stop the watch first "
                   "(the target must be free of a live hardware-watch barrier before patching code)");
    }
    auto detour = hx::install_detour(app.target, site);
    if (!detour.ok) {
        app.addlog("detour refused: " + detour.error);
        app.toast("detour refused - see Log");
        return false;
    }
    char desc[96];
    snprintf(desc, sizeof(desc), "detour %016llX (%zu bytes -> cave %llX)",
             (unsigned long long)site, detour.total, (unsigned long long)detour.cave);
    app.patches.push_back({site, detour.original, desc, detour.boundaries, detour.cave});
    app.toast(desc);
    app.addlog("installed " + std::string(desc));
    return true;
}

// Returns the module containing `address`, its current stamp, and the RVA.
const hx::ModuleEntry* module_of(const App& app, uintptr_t address, uint32_t& rva) {
    for (const auto& m : app.modules) {
        if (address >= m.base && address - m.base < m.size) {
            rva = static_cast<uint32_t>(address - m.base);
            return &m;
        }
    }
    return nullptr;
}

// Parse an address box entry into an absolute address. Accepts a bare hex address,
// 0x-hex, a decimal, or module+hexOffset resolved against the loaded modules (the
// same shapes the Quick Hook accepts). On a module+offset whose module is not
// loaded, returns 0 and sets `err`. This is what makes "re3.exe+CD41E1" work in the
// Disasm box instead of clearing to 0.
uintptr_t resolve_addr_input(App& app, const char* raw, std::string* err) {
    std::vector<hx::NamedBase> mods;
    mods.reserve(app.modules.size());
    for (const auto& m : app.modules) {
        std::string name;
        for (wchar_t wc : m.name) name.push_back((char)wc);   // module names are ASCII
        mods.push_back({name, m.base});
    }
    return hx::resolve_addr_with_modules(raw ? raw : "", mods, err);
}

// Re-express the instructions in [addr, addr+len) as lines that are safe to
// execute from a code cave.
//
// Copying raw bytes into a cave is only correct for position-independent
// instructions. A relative jmp/call/jcc stores its target as a delta from its
// OWN address, so the identical bytes executed from the cave land somewhere
// else entirely - a silent wrong-branch or a crash. Those are re-emitted as
// `<mnemonic> 0x<absolute target>`: the assembler recomputes rel32 for wherever
// the line ends up, which is correct by construction.
//
// RIP-relative memory operands cannot be fixed that way (the encoder has no
// RIP-relative form), so they are flagged loudly instead of silently breaking.
std::string relocate_block(uintptr_t addr, const uint8_t* code, int len,
                                  int& relocated, int& unsafe,
                                  const std::vector<hx::ModuleEntry>* modules) {
    relocated = 0;
    unsafe = 0;
    std::string out;
    ZydisDecoder dec;
    ZydisFormatter fmt;
    ZydisDecoderInit(&dec, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    ZydisFormatterInit(&fmt, ZYDIS_FORMATTER_STYLE_INTEL);

    int off = 0;
    while (off < len) {
        ZydisDecodedInstruction ins;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, code + off, (size_t)(len - off), &ins, ops))) {
            out += "  #error incomplete instruction at this site - rewrite manually or pick a different site\n";
            unsafe++;
            break;
        }
        uintptr_t ia = addr + (uintptr_t)off;

        char text[220];
        ZydisFormatterFormatInstruction(&fmt, &ins, ops, ins.operand_count_visible,
                                        text, sizeof(text), ia, ZYAN_NULL);

        // relative branch target (if any)
        uintptr_t tgt = 0;
        for (int k = 0; k < ins.operand_count_visible; ++k) {
            if (ops[k].type == ZYDIS_OPERAND_TYPE_IMMEDIATE && ops[k].imm.is_relative) {
                ZyanU64 abs = 0;
                if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&ins, &ops[k], ia, &abs)))
                    tgt = (uintptr_t)abs;
                break;
            }
        }
        // RIP-relative memory operand?
        bool riprel = false;
        for (int k = 0; k < ins.operand_count_visible; ++k) {
            if (ops[k].type == ZYDIS_OPERAND_TYPE_MEMORY &&
                ops[k].mem.base == ZYDIS_REGISTER_RIP) { riprel = true; break; }
        }

        char line[400];
        if (tgt) {
            if (tgt >= addr && tgt < addr + (uintptr_t)len) {
                snprintf(line, sizeof(line),
                         "  // CHECK: this branch targeted %llX, inside the patched region -\n"
                         "  //        from the cave it now jumps back into your detour.\n",
                         (unsigned long long)tgt);
                out += line;
                unsafe++;
                out += "  #error branch into overwritten code - rewrite manually or pick a different site\n";
                off += ins.length;
                continue;
            }
            char absolute[32];
            snprintf(absolute, sizeof(absolute), "0x%llX", (unsigned long long)tgt);
            std::string expression = absolute;
            if (modules) for (const auto& m : *modules) {
                if (tgt < m.base || tgt - m.base >= m.size) continue;
                char offset[32];
                snprintf(offset, sizeof(offset), "0x%llX", (unsigned long long)(tgt - m.base));
                expression = "\"" + w2u(m.name) + "\"+" + offset;
                break;
            }
            snprintf(line, sizeof(line), "  %s %s      // was %s (relocated)\n",
                     ZydisMnemonicGetString(ins.mnemonic), expression.c_str(), text);
            out += line;
            relocated++;
        } else {
            if (riprel) {
                snprintf(line, sizeof(line),
                         "  // UNSAFE TO MOVE: %s\n"
                         "  //   This reads/writes RIP-relative data, so the same bytes point\n"
                         "  //   somewhere else from the cave. Load the absolute address into a\n"
                         "  //   register first, or choose a different patch site.\n", text);
                out += line;
                unsafe++;
                out += "  #error rewrite this RIP-relative instruction or pick a different site\n";
                off += ins.length;
                continue;
            }
            std::string bytes;
            for (int b = 0; b < ins.length; ++b) {
                char hb[8];
                snprintf(hb, sizeof(hb), "%02X ", code[off + b]);
                bytes += hb;
            }
            while (!bytes.empty() && bytes.back() == ' ') bytes.pop_back();
            snprintf(line, sizeof(line), "  db %-18s // %s\n", bytes.c_str(), text);
            out += line;
        }
        off += ins.length;
    }
    return out;
}
