// ui_trainer.cpp — Trainer tab, trainer document/import/export actions, hotkey
// mapping helpers, and the CT tree editor (moved verbatim out of app.cpp).
#include "ui_trainer.hpp"
#include "aob_migrator.hpp"
#include "app_patch.hpp"
#include "app_state.hpp"
#include "app_utils.hpp"
#include "brand.hpp"
#include "recipe.hpp"
#include "ui_tabs.hpp"

#include "imgui.h"
#include <Zydis/Zydis.h>

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cwctype>
#include <iterator>
#include <new>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Resolve a user-typed trainer path: an absolute path (drive letter or UNC) is
// honored as typed; a bare name is resolved next to the tool. `full` always
// receives the canonical absolute path for logs, the status line and Reveal.
static std::wstring resolve_trainer_path(const std::string& file, std::wstring& full) {
    const std::wstring raw = widen(file);
    const bool absolute = (raw.size() >= 3 && raw[1] == L':' && (raw[2] == L'\\' || raw[2] == L'/')) ||
                          (!raw.empty() && (raw[0] == L'\\' || raw[0] == L'/'));
    const std::wstring candidate = absolute ? raw : exe_dir() + raw;
    wchar_t buffer[1024]{};
    const DWORD n = GetFullPathNameW(candidate.c_str(), (DWORD)std::size(buffer), buffer, nullptr);
    full = (n && n < std::size(buffer)) ? std::wstring(buffer, n) : candidate;
    return candidate;
}

// One place for trainer-action feedback: persistent status line + toast + log,
// because a Log-only confirmation is invisible while the Log tab is closed.
static void trainer_feedback(App& app, std::string text, bool error) {
    app.trainerStatus = std::move(text);
    app.trainerStatusError = error;
    app.addlog(app.trainerStatus);
    app.toast(app.trainerStatus);
}

static void reveal_path(const std::wstring& path) {
    if (path.empty()) return;
    const std::wstring args = L"/select,\"" + path + L"\"";
    ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
}

static void trainer_push_undo(App& app) {
    if (app.trainerUndo.size() >= 16) app.trainerUndo.erase(app.trainerUndo.begin());
    app.trainerUndo.push_back(app.cheats);
}

static bool trainer_pop_undo(App& app) {
    if (app.trainerUndo.empty()) return false;
    const auto& prev = app.trainerUndo.back();
    // Allow undo freely for value/name/layout edits; only refuse if an actively
    // applied code cheat owning target memory would be removed or altered.
    for (const auto& cur : app.cheats) {
        if (!hx::code_cheat_owns_memory(cur)) continue;
        bool preserved = false;
        for (const auto& old : prev) {
            if (old.kind == cur.kind && old.rtAddr == cur.rtAddr && old.script == cur.script &&
                strcmp(old.aob, cur.aob) == 0 && old.rtApplied == cur.rtApplied) {
                preserved = true;
                break;
            }
        }
        if (!preserved) {
            app.toast("disable active code cheat '" + std::string(cur.label) + "' before undoing this change");
            return false;
        }
    }
    app.cheats = std::move(app.trainerUndo.back());
    app.trainerUndo.pop_back();
    app.trainerSelected.clear();
    app.hotkeysDirty = true;
    app.toast("trainer edit undone");
    return true;
}

static std::string cheat_category(const hx::Cheat& c) {
    if (c.label[0] == '[') {
        const char* end = strchr(c.label + 1, ']');
        if (end && end > c.label + 1) return std::string(c.label + 1, (size_t)(end - (c.label + 1)));
    }
    return {};
}

using hx::Cheat;
static int hk_index(int vk) { return hx::hk_key_index(hx::hk_vk_of(vk)); }
static int hk_vk(int index) { return hx::hk_key_vk(index); }

// Build a shareable trainer document from the current table.
bool trainer_doc(const App& app, hx::TrainerDoc& out, std::string* error) {
    std::string_view title, github, discord, author, version, updateUrl;
    if (!ui_buffer_text(app.trainerTitle, sizeof(app.trainerTitle), title) ||
        !ui_buffer_text(app.trainerGithub, sizeof(app.trainerGithub), github) ||
        !ui_buffer_text(app.trainerDiscord, sizeof(app.trainerDiscord), discord) ||
        !ui_buffer_text(app.trainerAuthor, sizeof(app.trainerAuthor), author) ||
        !ui_buffer_text(app.trainerVersion, sizeof(app.trainerVersion), version) ||
        !ui_buffer_text(app.trainerUpdateUrl, sizeof(app.trainerUpdateUrl), updateUrl))
        return input_error(error, "unterminated trainer UI metadata");
    if (app.cheats.size() > hx::kMaxTrainerEntries) return input_error(error, "too many trainer entries");
    try {
        hx::TrainerDoc staged;
        staged.title = title.empty() ? "Hexforge Trainer" : std::string(title);
        staged.target = !app.trainerTarget.empty() ? app.trainerTarget :
                        !app.attachedName.empty() ? app.attachedName : app.selectedName;
        std::string gh(github), au(author), av(version);
        // Never ship an exported trainer without credit/community links: fall back
        // to the project identity when the author left branding empty.
        staged.github = gh.empty() ? std::string(hx::kRepoUrl) : gh;
        staged.discord.assign(discord);
        staged.author = au.empty() ? std::string(hx::kAuthor) : au;
        staged.version = av.empty() ? std::string(hx::kVersion) : av;
        staged.updateUrl.assign(updateUrl);
        staged.cheats = app.cheats;
        // Attach the window layout only if it is valid for this cheat list; an
        // invalid layout is saved as default rather than baked broken into an .exe.
        if (hx::validate_layout(app.layout, app.cheats.size()).ok) staged.layout = app.layout;
        else staged.layout = hx::default_layout(app.cheats.size());
        staged.theme = app.theme;
        out = std::move(staged);
        return true;
    } catch (const std::bad_alloc&) { return input_error(error, "not enough memory to prepare the trainer document"); }
}

void save_trainer(App& app) {
    std::string_view file;
    hx::TrainerDoc doc;
    std::string error;
    if (!ui_buffer_text(app.trainerFile, sizeof(app.trainerFile), file) || file.empty()) {
        trainer_feedback(app, "trainer save failed: missing or unterminated filename", true);
        return;
    }
    if (!trainer_doc(app, doc, &error)) {
        trainer_feedback(app, "trainer save failed: " + error, true);
        return;
    }
    std::string text = hx::serialize_trainer(doc);
    if (text.empty()) {
        trainer_feedback(app, "trainer save failed: invalid document or exceeded trainer budgets", true);
        return;
    }
    std::wstring full;
    const std::wstring path = resolve_trainer_path(std::string(file), full);
    if (!hx::save_file(path, text, &error)) {
        trainer_feedback(app, "trainer save failed: " + error + " (" + w2u(full) + ")", true);
        return;
    }
    app.trainerLastPath = full;
    trainer_feedback(app, "saved " + w2u(full) + " (" + std::to_string(app.cheats.size()) + " cheats)", false);
}

static bool publish_trainer_doc(App& app, hx::TrainerDoc&& doc, std::string* error = nullptr) {
    // Check every fixed UI destination before moving the table or copying metadata.
    if (!fits_ui_text(doc.title, sizeof(app.trainerTitle)) ||
        !fits_ui_text(doc.github, sizeof(app.trainerGithub)) ||
        !fits_ui_text(doc.discord, sizeof(app.trainerDiscord)) ||
        !fits_ui_text(doc.author, sizeof(app.trainerAuthor)) ||
        !fits_ui_text(doc.version, sizeof(app.trainerVersion)) ||
        !fits_ui_text(doc.updateUrl, sizeof(app.trainerUpdateUrl)))
        return input_error(error, "trainer metadata does not fit the UI (title/author 63, links 159, version 23 bytes)");
    for (const auto& c : app.cheats) if (hx::code_cheat_owns_memory(c)) {
        return input_error(error, "disable active code cheats before replacing the table");
    }
    try {
        if (app.target.attached() && app.attachedName.empty() && !doc.target.empty())
            return input_error(error, "attached target identity is unknown");
        if (app.target.attached() && !app.attachedName.empty() && !doc.target.empty() && !process_name_equal(doc.target, app.attachedName))
            return input_error(error, "trainer target " + doc.target + " does not match the attached process " + app.attachedName);
        std::string target = doc.target;
        app.cheats.swap(doc.cheats);
        app.trainerTarget.swap(target);
        if (!app.target.attached()) app.attachedName.clear();
        copy_ui_text(app.trainerTitle, doc.title);
        copy_ui_text(app.trainerGithub, doc.github);
        copy_ui_text(app.trainerDiscord, doc.discord);
        copy_ui_text(app.trainerAuthor, doc.author);
        copy_ui_text(app.trainerVersion, doc.version);
        copy_ui_text(app.trainerUpdateUrl, doc.updateUrl);
        if (hx::validate_layout(doc.layout, app.cheats.size()).ok) app.layout = doc.layout;
        if (doc.theme != app.theme) {
            app.trainerLoadedTheme = doc.theme;
            app.trainerThemePromptOpen = true;
        }
    } catch (const std::bad_alloc&) { return input_error(error, "not enough memory to prepare trainer UI metadata"); }
    app.hotkeysDirty = true;
    return true;
}

bool load_trainer_text(App& app, const std::string& text, std::string* error) {
    hx::TrainerDoc doc;
    std::string why;
    if (!hx::parse_trainer(text, doc, &why) || !publish_trainer_doc(app, std::move(doc), &why)) {
        app.addlog("trainer load failed: " + why);
        return input_error(error, why);
    }
    return true;
}

static void load_trainer(App& app) {
    std::string_view file;
    if (!ui_buffer_text(app.trainerFile, sizeof(app.trainerFile), file) || file.empty()) {
        trainer_feedback(app, "trainer load failed: missing or unterminated filename", true);
        return;
    }
    std::wstring full;
    const std::wstring path = resolve_trainer_path(std::string(file), full);
    std::string text, error;
    if (!hx::read_file(path, hx::kMaxTrainerText, text, &error)) {
        trainer_feedback(app, "trainer load failed: " + error + " (" + w2u(full) + ")", true);
        return;
    }
    app.trainerLastPath = full;
    if (load_trainer_text(app, text)) {
        size_t versioned = 0;
        for (const auto& c : app.cheats) if (c.version.present) ++versioned;
        trainer_feedback(app, "Loaded: " + std::to_string(app.cheats.size()) + " cheats, " +
                         std::to_string(versioned) + " versioned, theme " +
                         hx::theme_of(app.theme).name + " (" + w2u(full) + ")", false);
    }
    else
        trainer_feedback(app, "trainer load failed: " + w2u(full) + " (see log for the reason)", true);
}

// The shared exporter prepares runner + overlay and publishes one atomic file.
// `chosen` is the Export As... path; null means the fast path next to the tool.
static void export_trainer(App& app, const std::wstring* chosen = nullptr) {
    if (app.cheats.empty()) { trainer_feedback(app, "export failed: add at least one cheat first", true); return; }
    hx::TrainerDoc d;
    std::string error;
    if (!trainer_doc(app, d, &error)) {
        trainer_feedback(app, "trainer export failed: " + error, true);
        return;
    }
    // Apply Export Preparation checkboxes (Area 4.2).
    {
        std::vector<hx::Cheat> filtered;
        filtered.reserve(d.cheats.size());
        for (auto& c : d.cheats) {
            if (c.kind == 5 && !app.trainerExportIncludeLua) continue;
            if ((c.kind == 0 || c.kind == 3) && !app.trainerExportIncludeValue) continue;
            if ((c.kind == 1 || c.kind == 2 || c.kind == 4) && !app.trainerExportIncludeCode) continue;
            if (!app.trainerExportEmbedVersion) c.version = hx::CheatVersion{};
            filtered.push_back(std::move(c));
        }
        if (filtered.empty()) {
            trainer_feedback(app, "export failed: export filters excluded every cheat", true);
            return;
        }
        d.cheats = std::move(filtered);
        if (!app.trainerExportEmbedTheme) d.theme = hx::ThemeId::Obsidian;
        if (!app.trainerExportEmbedLayout || !hx::validate_layout(d.layout, d.cheats.size()).ok)
            d.layout = hx::default_layout(d.cheats.size());
    }
    if (d.target.empty()) {
        trainer_feedback(app, "attach to the target first so the trainer knows which process to find", true);
        return;
    }
    std::wstring base = exe_dir() + L"hexforge_trainer.exe";
    if (GetFileAttributesW(base.c_str()) == INVALID_FILE_ATTRIBUTES) {
        trainer_feedback(app, "export failed: hexforge_trainer.exe not found next to the tool (rebuild to generate it)", true);
        return;
    }
    // Output filename from the title, stripped to filesystem-safe characters.
    std::string safe;
    for (char c : d.title)
        safe += (isalnum((unsigned char)c) || c == ' ' || c == '-' || c == '_') ? c : '_';
    if (safe.empty()) safe = "Hexforge Trainer";
    std::wstring outPath = chosen && !chosen->empty() ? *chosen : exe_dir() + widen(safe) + L".exe";

    // Embed an optional cover image (read the raw PNG/JPG bytes).
    std::string_view imagePath;
    if (!ui_buffer_text(app.trainerImage, sizeof(app.trainerImage), imagePath)) {
        trainer_feedback(app, "trainer export failed: unterminated cover image path", true);
        return;
    }
    if (!imagePath.empty()) {
        std::string bytes;
        if (!hx::read_file(widen(std::string(imagePath)), hx::kMaxTrainerImage, bytes, &error) || bytes.empty()) {
            trainer_feedback(app, "image read failed: " + (error.empty() ? "empty image file" : error), true);
            return;
        }
        try {
            d.image.assign(bytes.begin(), bytes.end()); // Binary image data may contain NUL.
            size_t slash = imagePath.find_last_of("\\/");
            d.imageName.assign(slash == std::string_view::npos ? imagePath : imagePath.substr(slash + 1));
        } catch (const std::bad_alloc&) {
            trainer_feedback(app, "trainer export failed: not enough memory to prepare the cover image", true);
            return;
        }
    }

    if (!hx::export_trainer(outPath, base, d, &error)) {
        trainer_feedback(app, "trainer export failed: " + error + " (" + w2u(outPath) + ")", true);
        return;
    }
    app.trainerLastPath = outPath;
    size_t absCount = 0;
    for (const auto& c : d.cheats) if (c.kind == 0) ++absCount;
    app.exportStatus = "exported " + w2u(outPath) + "  (targets " + d.target + ", " +
                       std::to_string(d.cheats.size()) + " cheats" +
                       (d.image.empty() ? "" : ", +image") + ", theme " +
                       hx::theme_of(d.theme).name + ")";
    if (absCount > 0) {
        std::string warn = "Warning: " + std::to_string(absCount) +
                           " absolute-address value cheat(s) do not survive restart - use pointer or AOB cheats.";
        app.addlog(warn);
        app.exportStatus += " | " + warn;
    }
    trainer_feedback(app, app.exportStatus, false);
}

// ── Trainer tab ─────────────────────────────────────────────────────────────


// Import value cheats from an external .CT table. Fixed-address entries become
// absolute value cheats; module-relative entries are resolved against the attached
// modules' current base when possible. Pointer chains and scripts are reported,
// never silently converted, because they need the user's own verification.
static void import_ct_table(App& app) {
    const std::string path = pick_file(false, L"Table file (*.CT)\0*.CT\0All files\0*.*\0", L"CT");
    if (path.empty()) return;
    std::string bytes;
    std::string error;
    if (!hx::read_file(widen(path), 4u << 20, bytes, &error)) {
        app.addlog("CT import failed: " + error);
        return;
    }
    auto result = hx::parse_ct(bytes);
    if (!result.ok()) {
        app.addlog("CT import failed: " + result.error);
        app.toast("CT import failed - see Log");
        return;
    }

    size_t added = 0, addedPtr = 0, addedAobNop = 0, addedBytePatch = 0, unresolved = 0;
    for (const auto& ct : result.cheats) {
        if (ct.isPointer) {
            Cheat c;
            c.kind = 3;
            c.type = ct.type;
            c.freeze = false;
            c.pointer.module = ct.module;
            c.pointer.module_offset = ct.value;
            c.pointer.offsets = ct.offsets;
            snprintf(c.label, sizeof(c.label), "%s", ct.description.substr(0, 47).c_str());
            app.cheats.push_back(std::move(c));
            ++added;
            ++addedPtr;
            continue;
        }
        uintptr_t address = ct.value;
        if (ct.moduleRelative) {
            address = 0;
            for (const auto& m : app.modules) {
                std::wstring name = m.name;
                for (wchar_t& c : name) c = (wchar_t)towlower(c);
                std::wstring want = ct.module;
                for (wchar_t& c : want) c = (wchar_t)towlower(c);
                if (name == want) { address = m.base + ct.value; break; }
            }
            if (!address) { ++unresolved; continue; }   // module not loaded yet
        }
        Cheat c;
        c.kind = 0;
        c.type = ct.type;
        c.freeze = false;
        c.addr = address;
        snprintf(c.label, sizeof(c.label), "%s", ct.description.substr(0, 47).c_str());
        app.cheats.push_back(std::move(c));
        ++added;
    }
    // Tier 1 (ADR-065): pure AOB-NOP scripts imported as Kind 1, always sanitized OFF.
    for (const auto& np : result.aobNops) {
        Cheat c;
        c.kind = 1;
        c.mode = 0;
        c.freeze = false;
        snprintf(c.label, sizeof(c.label), "%s", np.description.substr(0, 47).c_str());
        snprintf(c.aob, sizeof(c.aob), "%s", np.aobPattern.c_str());
        snprintf(c.value, sizeof(c.value), "%d", np.nopLength);
        if (!np.module.empty()) snprintf(c.module, sizeof(c.module), "%s", np.module.c_str());
        app.cheats.push_back(std::move(c));
        ++added;
        ++addedAobNop;
    }
    // Tier 1C (ADR-066): proven non-NOP byte patches imported as certified Kind 2
    // Auto Asm scripts with exact original-byte assert() + exact byte undo, always OFF.
    for (const auto& bp : result.bytePatches) {
        Cheat c;
        c.kind = 2;
        c.mode = 0;
        c.freeze = false;
        c.advanced = false;
        snprintf(c.label, sizeof(c.label), "%s", bp.description.substr(0, 47).c_str());
        auto fmt_hex = [](const std::vector<uint8_t>& v) {
            std::string s;
            char buf[8];
            for (size_t k = 0; k < v.size(); ++k) {
                if (k) s.push_back(' ');
                snprintf(buf, sizeof(buf), "%02X", (unsigned)v[k]);
                s += buf;
            }
            return s;
        };
        std::string origHex = fmt_hex(bp.origBytes);
        std::string patchHex = fmt_hex(bp.patchBytes);
        std::string siteExpr = "hx_patch";
        if (bp.siteOffset > 0) {
            char ob[32];
            snprintf(ob, sizeof(ob), "+0x%X", (unsigned)bp.siteOffset);
            siteExpr += ob;
        }
        std::string scanLine = bp.module.empty()
            ? ("aobscan(hx_patch, " + bp.aobPattern + ")\n")
            : ("aobscanmodule(hx_patch, " + bp.module + ", " + bp.aobPattern + ")\n");
        c.script = "[ENABLE]\n" + scanLine +
                   "assert(" + siteExpr + ", " + origHex + ")\n" +
                   siteExpr + ":\n  db " + patchHex + "\n"
                   "[DISABLE]\n" +
                   siteExpr + ":\n  db " + origHex + "\n";
        app.cheats.push_back(std::move(c));
        ++added;
        ++addedBytePatch;
    }
    for (const auto& note : result.notes) app.addlog("CT: " + note);
    // Cancel any previous CT live-validation worker before replacing ctLastImport.
    app.ctValCancel = true;
    if (app.ctValThread.joinable()) app.ctValThread.join();
    app.ctValBusy = false;
    app.ctValDone = false;
    app.ctValProgress = 0.0f;
    app.ctLastImport = result;
    app.hotkeysDirty = true;
    std::string summary = "CT import: " + std::to_string(added) + " added";
    if (addedPtr) summary += " (" + std::to_string(addedPtr) + " ptr)";
    if (addedAobNop) summary += " (" + std::to_string(addedAobNop) + " AOB NOP)";
    if (addedBytePatch) summary += " (" + std::to_string(addedBytePatch) + " byte patch)";
    if (!result.blueprints.empty())
        summary += ", " + std::to_string(result.blueprints.size()) + " AOB blueprint(s)";
    if (!result.symbolFields.empty())
        summary += ", " + std::to_string(result.symbolFields.size()) + " symbol field(s)";
    if (unresolved) summary += ", " + std::to_string(unresolved) + " awaiting module";
    app.addlog(summary);
    app.toast(summary);
    app.ctSummaryText = std::to_string(added) + " cheat(s) imported (OFF)";
    if (addedPtr) app.ctSummaryText += " (" + std::to_string(addedPtr) + " pointer chain(s))";
    if (addedAobNop) app.ctSummaryText += " (" + std::to_string(addedAobNop) + " pure AOB NOP)";
    if (addedBytePatch) app.ctSummaryText += " (" + std::to_string(addedBytePatch) + " byte patch)";
    if (!result.blueprints.empty())
        app.ctSummaryText += "; " + std::to_string(result.blueprints.size()) + " AOB blueprint(s) extracted";
    if (!result.symbolFields.empty())
        app.ctSummaryText += "; " + std::to_string(result.symbolFields.size()) + " dynamic symbol field(s) extracted";
    if (unresolved) app.ctSummaryText += "; " + std::to_string(unresolved) + " awaiting module";
    if (result.skippedPointer) app.ctSummaryText += "; " + std::to_string(result.skippedPointer) + " pointer(s) skipped";
    if (result.skippedScript) app.ctSummaryText += "; " + std::to_string(result.skippedScript) + " complex script(s) skipped";
    if (result.skippedOther) app.ctSummaryText += "; " + std::to_string(result.skippedOther) + " other skipped";
    app.ctSummaryModalOpen = true;
}

// True when a raw-detour script declares a dynamic variable with alloc(NAME,SIZE),
// i.e. a Value/Apply should be shown for it. Pure parse; no target needed, so the
// row can render the editable box before the detour is applied.
static bool cheat_declares_dynamic_var(const Cheat& c) {
    if (c.kind != 4 || c.script.empty()) return false;
    std::vector<hx::DynamicVarSpec> vars;
    std::string code, error;
    return hx::parse_dynamic_allocs(c.script, vars, code, error) && !vars.empty();
}

// Add one imported CT entry to the live Trainer, resolving a module-relative
// address against the modules currently attached. Returns false (and logs) when
// the module is not loaded yet. Tree editing itself never touches the Trainer;
// this is the explicit promote step.
static bool promote_ct_cheat(App& app, const hx::CtCheat& ct) {
    if (ct.isPointer) {
        Cheat c;
        c.kind = 3;
        c.type = ct.type;
        c.pointer.module = ct.module;
        c.pointer.module_offset = ct.value;
        c.pointer.offsets = ct.offsets;
        snprintf(c.label, sizeof(c.label), "%s", ct.description.substr(0, 47).c_str());
        app.cheats.push_back(std::move(c));
        app.hotkeysDirty = true;
        return true;
    }
    uintptr_t address = ct.value;
    if (ct.moduleRelative) {
        address = 0;
        std::wstring want = ct.module;
        for (wchar_t& c : want) c = (wchar_t)towlower(c);
        for (const auto& m : app.modules) {
            std::wstring name = m.name;
            for (wchar_t& c : name) c = (wchar_t)towlower(c);
            if (name == want) { address = m.base + ct.value; break; }
        }
        if (!address) {
            app.addlog("CT tree: '" + ct.description + "' waits for its module to load");
            return false;
        }
    }
    Cheat c;
    c.kind = 0;
    c.type = ct.type;
    c.addr = address;
    snprintf(c.label, sizeof(c.label), "%s", ct.description.substr(0, 63).c_str());
    app.cheats.push_back(std::move(c));
    app.hotkeysDirty = true;
    return true;
}

// Draw one node and its subtree. Buttons live in a context menu so the tree stays
// readable even with many entries.
static void draw_ct_node(App& app, int id, bool* removedSelf) {
    const hx::CtTreeNode* n = app.ctTree.find(id);
    if (!n || n->removed) return;
    ImGui::PushID(id);
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth |
                               ImGuiTreeNodeFlags_DefaultOpen;
    if (!n->folder) flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
    const char* icon = n->folder ? "[D] " : "";
    const bool open = ImGui::TreeNodeEx("##node", flags, "%s%s", icon, n->name.c_str());

    // Drag a node: folders and items can both be dragged.
    if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceNoDisableHover)) {
        ImGui::SetDragDropPayload("CT_NODE", &id, sizeof(int));
        ImGui::Text("Move: %s", n->name.c_str());
        ImGui::EndDragDropSource();
    }
    // Drop onto a node: a folder receives children; an item means "same folder as
    // this item", which is how you reorder or move next to a sibling.
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("CT_NODE")) {
            const int src = *(const int*)p->Data;
            if (src != id) {
                if (n->folder) app.ctTree.move(src, id, 0);
                else {
                    const hx::CtTreeNode* srcNode = app.ctTree.find(src);
                    const hx::CtTreeNode* dstNode = app.ctTree.find(id);
                    if (srcNode && dstNode) {
                        // Insert just before the target within its parent.
                        auto sibs = app.ctTree.children_of(dstNode->parent);
                        int at = 0;
                        for (size_t k = 0; k < sibs.size(); ++k) if (sibs[k] == id) { at = (int)k; break; }
                        app.ctTree.move(src, dstNode->parent, at);
                    }
                }
            }
        }
        ImGui::EndDragDropTarget();
    }
    if (ImGui::BeginPopupContextItem("##ctx")) {
        if (ImGui::MenuItem("Rename")) {
            app.ctTreeRenaming = id;
            snprintf(app.ctTreeRename, sizeof(app.ctTreeRename), "%s", n->name.c_str());
        }
        if (ImGui::MenuItem("Move up")) app.ctTree.move_up(id);
        if (ImGui::MenuItem("Move down")) app.ctTree.move_down(id);
        if (n->folder && ImGui::BeginMenu("Move into")) {
            for (int fid : app.ctTree.folders()) {
                if (fid == id) continue;
                const hx::CtTreeNode* f = app.ctTree.find(fid);
                if (!f || f->removed) continue;
                if (ImGui::MenuItem(f->name.c_str())) app.ctTree.move(id, fid, 0);
            }
            ImGui::EndMenu();
        }
        if (n->folder && ImGui::MenuItem("New subfolder"))
            app.ctTree.add_folder(id, "New folder");
        if (!n->folder && ImGui::MenuItem("Add to Trainer")) promote_ct_cheat(app, n->item);
        if (ImGui::MenuItem("Delete")) {
            app.ctTree.remove(id);
            *removedSelf = true;
        }
        ImGui::EndPopup();
    }

    if (open) {
        if (n->folder) {
            for (int child : app.ctTree.children_of(id)) {
                bool removed = false;
                draw_ct_node(app, child, &removed);
                if (removed) break;   // the child vector is stale after a removal
            }
            ImGui::TreePop();
        }
    }
    ImGui::PopID();
}

static void draw_ct_tree(App& app) {
    if (!ImGui::CollapsingHeader("CT tree editor")) return;
    ImGui::TextDisabled("Group imported .CT entries into folders, then promote them to the Trainer.");
    if (ImGui::Button("Build tree from last .CT import")) {
        if (app.ctLastImport.cheats.empty()) app.addlog("CT tree: import a .CT file first");
        else {
            app.ctTree.build_from_import(app.ctLastImport, "Imported");
            app.ctTreeBuilt = true;
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Add top-level folder")) {
        app.ctTree.add_folder(-1, "New folder");
        app.ctTreeBuilt = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear tree")) { app.ctTree = hx::CtTreeEditor(); app.ctTreeBuilt = false; }
    if (!app.ctTreeBuilt) { ImGui::TextDisabled("(no tree yet)"); return; }

    // Rename editor is a single active field, applied on Enter or Apply.
    if (app.ctTreeRenaming >= 0) {
        ImGui::SetNextItemWidth(240);
        const bool enter = ImGui::InputText("##rename", app.ctTreeRename, sizeof(app.ctTreeRename),
                                            ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        const bool apply = ImGui::Button("Apply");
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) app.ctTreeRenaming = -1;
        else if (enter || apply) {
            if (app.ctTreeRename[0]) app.ctTree.rename(app.ctTreeRenaming, app.ctTreeRename);
            app.ctTreeRenaming = -1;
        }
    }

    ImGui::BeginChild("cttree", ImVec2(0, 260), true);
    for (int root : app.ctTree.children_of(-1)) {
        bool removed = false;
        draw_ct_node(app, root, &removed);
        if (removed) break;
    }
    // Dropping on the empty area below the tree moves the node to the root, so
    // you can promote an entry out of a folder by dragging it to blank space.
    ImGui::Dummy(ImVec2(-1, 24));
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("CT_NODE")) {
            const int src = *(const int*)p->Data;
            app.ctTree.move(src, -1, 1 << 20);
        }
        ImGui::EndDragDropTarget();
    }
    ImGui::EndChild();
}

// ADR-066: decode one instruction at `addr` with Zydis to determine exact byte
// length (for +NOP) and auto-detect any memory base register (for +Capture Ptr).
static bool ct_decode_site_info(const App& app, uint64_t addr, int& outLen,
                                int& outRegIdx, std::string& outInstText) {
    outLen = 0;
    outRegIdx = 1; // default rcx
    outInstText.clear();
    if (!app.target.attached() || !addr) return false;
    uint8_t buf[16] = {};
    if (!app.target.read((uintptr_t)addr, buf, sizeof(buf))) return false;
    ZydisDecoder dec;
    const bool is32 = (app.target.architecture() == hx::TargetArchitecture::X86);
    if (!ZYAN_SUCCESS(ZydisDecoderInit(&dec,
            is32 ? ZYDIS_MACHINE_MODE_LEGACY_32 : ZYDIS_MACHINE_MODE_LONG_64,
            is32 ? ZYDIS_STACK_WIDTH_32 : ZYDIS_STACK_WIDTH_64)))
        return false;
    ZydisDecodedInstruction inst;
    ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
    if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, buf, sizeof(buf), &inst, ops)))
        return false;
    outLen = (int)inst.length;
    ZydisFormatter fmt;
    if (ZYAN_SUCCESS(ZydisFormatterInit(&fmt, ZYDIS_FORMATTER_STYLE_INTEL))) {
        char line[128] = "";
        if (ZYAN_SUCCESS(ZydisFormatterFormatInstruction(&fmt, &inst, ops, inst.operand_count_visible,
                                                         line, sizeof(line), addr, ZYAN_NULL)))
            outInstText = line;
    }
    auto map_reg = [](ZydisRegister r) -> int {
        switch (r) {
            case ZYDIS_REGISTER_RAX: case ZYDIS_REGISTER_EAX: return 0;
            case ZYDIS_REGISTER_RCX: case ZYDIS_REGISTER_ECX: return 1;
            case ZYDIS_REGISTER_RDX: case ZYDIS_REGISTER_EDX: return 2;
            case ZYDIS_REGISTER_R8:  case ZYDIS_REGISTER_R8D: return 3;
            case ZYDIS_REGISTER_R9:  case ZYDIS_REGISTER_R9D: return 4;
            default: return -1;
        }
    };
    for (ZyanU8 k = 0; k < inst.operand_count_visible; ++k) {
        if (ops[k].type == ZYDIS_OPERAND_TYPE_MEMORY) {
            int mapped = map_reg(ops[k].mem.base);
            if (mapped >= 0) { outRegIdx = mapped; break; }
            mapped = map_reg(ops[k].mem.index);
            if (mapped >= 0) { outRegIdx = mapped; break; }
        }
    }
    return outLen > 0;
}

// ADR-066: start background live AOB validation across all extracted blueprints.
static void ct_start_live_validation(App& app) {
    if (!app.target.attached() || app.ctLastImport.blueprints.empty()) return;
    app.ctValCancel = true;
    if (app.ctValThread.joinable()) app.ctValThread.join();

    struct JobItem {
        size_t index;
        std::string pattern;
        uintptr_t lo;
        uintptr_t hi;
    };
    std::vector<JobItem> jobs;
    jobs.reserve(app.ctLastImport.blueprints.size());
    for (size_t i = 0; i < app.ctLastImport.blueprints.size(); ++i) {
        const auto& bp = app.ctLastImport.blueprints[i];
        uintptr_t lo = 0, hi = 0;
        if (!bp.module.empty()) {
            for (const auto& m : app.modules) {
                std::string mn = w2u(m.name);
                if (_stricmp(mn.c_str(), bp.module.c_str()) == 0) {
                    lo = m.base;
                    hi = m.base + m.size;
                    break;
                }
            }
        }
        jobs.push_back({i, bp.aobPattern, lo, hi});
    }
    auto modsCopy = app.modules;
    app.ctValCancel = false;
    app.ctValDone = false;
    app.ctValProgress = 0.0f;
    app.ctValBusy = true;

    app.ctValThread = std::thread([&app, jobs = std::move(jobs), modsCopy = std::move(modsCopy)]() {
        std::vector<App::CtValOutcome> out;
        out.reserve(jobs.size());
        const size_t total = jobs.size();
        for (size_t k = 0; k < total; ++k) {
            if (app.ctValCancel.load()) break;
            const auto& j = jobs[k];
            App::CtValOutcome r;
            r.index = j.index;
            std::vector<uint8_t> pat;
            std::vector<bool> mask;
            if (!hx::parse_aob(j.pattern, pat, mask)) {
                r.status = 3;
            } else {
                size_t matchCount = 0;
                uintptr_t hit = app.target.pattern_find(pat, mask, j.lo, j.hi, 2, true, &matchCount);
                r.matchCount = matchCount;
                if (matchCount == 1 && hit != 0) {
                    r.status = 1;
                    r.addr = (uint64_t)hit;
                    for (const auto& m : modsCopy) {
                        if (hit >= m.base && hit < m.base + m.size) {
                            char buf[160];
                            snprintf(buf, sizeof(buf), "%s+0x%llX",
                                     w2u(m.name).c_str(), (unsigned long long)(hit - m.base));
                            r.modOff = buf;
                            break;
                        }
                    }
                } else if (matchCount > 1) {
                    r.status = 2;
                    r.addr = (uint64_t)hit;
                } else {
                    r.status = 3;
                }
            }
            out.push_back(std::move(r));
            app.ctValProgress.store((float)(k + 1) / (float)total);
        }
        {
            std::lock_guard<std::mutex> lk(app.ctValMtx);
            app.ctValPending = std::move(out);
        }
        app.ctValBusy = false;
        app.ctValDone = true;
    });
}

static void ct_poll_live_validation(App& app) {
    if (!app.ctValDone.exchange(false)) return;
    if (app.ctValThread.joinable()) app.ctValThread.join();
    std::vector<App::CtValOutcome> done;
    {
        std::lock_guard<std::mutex> lk(app.ctValMtx);
        done = std::move(app.ctValPending);
    }
    size_t nUnique = 0, nAmbig = 0, nMissing = 0;
    for (const auto& r : done) {
        if (r.index >= app.ctLastImport.blueprints.size()) continue;
        auto& bp = app.ctLastImport.blueprints[r.index];
        bp.liveStatus = r.status;
        bp.liveAddr = r.addr;
        bp.liveMatchCount = r.matchCount;
        bp.liveModOff = r.modOff;
        if (r.status == 1) ++nUnique;
        else if (r.status == 2) ++nAmbig;
        else if (r.status == 3) ++nMissing;
    }
    std::string msg = "CT live check: " + std::to_string(nUnique) + " unique, " +
                      std::to_string(nAmbig) + " ambiguous, " +
                      std::to_string(nMissing) + " missing";
    app.addlog(msg);
    app.toast(msg);
}

void draw_trainer_tab(App& app) {
    ct_poll_live_validation(app);
    bool attached = app.target.attached();
    ui_section_header("Trainer Authoring & Export", "Value, pointer-chain, AOB NOP, code-cave, and Lua entries");
    ImGui::SetNextItemWidth(170);
    ImGui::InputText("title", app.trainerTitle, sizeof(app.trainerTitle));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(170);
    ImGui::InputText("file", app.trainerFile, sizeof(app.trainerFile));
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Bare names save next to this tool; a full path (C:\\folder\\cheats.hexforge)\nsaves there. The resolved absolute path is logged and shown below.");
    ImGui::SameLine(); if (ImGui::Button("Save")) save_trainer(app);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Save to the path in the 'file' box.");
    ImGui::SameLine();
    if (ImGui::Button("Save As...")) {
        const std::string picked = pick_file(true, L"HexForge Trainer (*.hexforge)\0*.hexforge\0All files\0*.*\0",
                                             L"hexforge", L"cheats.hexforge");
        if (!picked.empty() && copy_ui_text(app.trainerFile, picked)) save_trainer(app);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Choose a folder and file name to save this .hexforge trainer.");
    ImGui::SameLine(); if (ImGui::Button("Load")) load_trainer(app);
    ImGui::SameLine();
    if (ImGui::Button("Load...")) {
        const std::string picked = pick_file(false, L"HexForge Trainer (*.hexforge)\0*.hexforge\0All files\0*.*\0",
                                             L"hexforge");
        if (!picked.empty() && copy_ui_text(app.trainerFile, picked)) load_trainer(app);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Browse for a .hexforge trainer file to load.");
    ImGui::SameLine();
    if (ImGui::Button("Import .CT")) import_ct_table(app);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Import values, pointer chains, and pure AOB-NOP scripts from a .CT table (always OFF).\n"
                          "Complex scripts and dynamic symbols are extracted as read-only AOB / Struct blueprints.");
    if (app.ctLastImport.entries > 0) {
        ImGui::SameLine();
        char ctBtn[64];
        const size_t bpCount = app.ctLastImport.blueprints.size() + app.ctLastImport.symbolFields.size();
        if (bpCount > 0) snprintf(ctBtn, sizeof(ctBtn), "CT Summary (%zu)", bpCount);
        else snprintf(ctBtn, sizeof(ctBtn), "CT Summary");
        if (ImGui::Button(ctBtn)) app.ctSummaryModalOpen = true;
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Reopen the last .CT Import Summary (AOB Blueprints, Symbol Structs, and Notes) without re-importing.");
        ImGui::SameLine(0, 3);
        if (ImGui::SmallButton("x##clear_ct_sum")) {
            app.ctValCancel = true;
            if (app.ctValThread.joinable()) app.ctValThread.join();
            app.ctValBusy = false;
            app.ctValDone = false;
            app.ctLastImport = {};
            app.ctSummaryText.clear();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Clear the loaded .CT summary from this session.");
    }
    draw_ct_tree(app);

    if (ImGui::Button("Add blank")) {
        Cheat c;
        c.value[0] = '\0';
        app.cheats.push_back(c);
        app.hotkeysDirty = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Add AOB NOP")) {
        Cheat c;
        c.kind = 1;
        c.mode = 0;
        c.freeze = false;
        strcpy_s(c.label, "AOB NOP");
        strcpy_s(c.value, "1");
        app.cheats.push_back(c);
        app.hotkeysDirty = true;
        app.addlog("AOB NOP cheat added: open its 'i' popup and paste the code signature (hex bytes + ?? wildcards)");
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Creates an AOB NOP cheat; open its 'i' popup to set the signature.");
    ImGui::SameLine();
    if (ImGui::Button("Add raw detour")) {
        // Unproven injection: defaults to NOT acknowledged, so Enable refuses until
        // the operator ticks the box in the cheat's editor. In expert mode the
        // one-time acceptance already covers it, so it starts acknowledged.
        Cheat c;
        c.kind = 4;
        c.advanced = app.expertMode;
        strcpy_s(c.label, "raw detour");
        app.cheats.push_back(c);
        app.hotkeysDirty = true;
        app.addlog(app.expertMode
            ? "raw detour added (expert mode: pre-acknowledged)"
            : "raw detour added: fill in location pattern + code, then tick the acknowledgement");
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Inject your own code at a pattern-resolved site. Unproven; requires\n"
                          "an explicit acknowledgement and is labelled as the author's responsibility.");
    ImGui::SameLine();
    if (ImGui::Button("Add Lua cheat")) {
        Cheat c;
        c.kind = 5;
        strcpy_s(c.label, "Lua cheat");
        app.cheats.push_back(c);
        app.hotkeysDirty = true;
        app.addlog("Lua cheat added: open its 'i' popup and paste the enable/disable chunks");
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Toggle a Lua script from the Trainer (and the in-game overlay).\n"
                          "Runs through the injected runtime in Studio and standalone exported trainers.");
    ImGui::SameLine();
    if (!attached) ImGui::BeginDisabled();
    if (ImGui::Button("Diagnose recipe")) {
        // Report which saved anchors no longer resolve, so a patched game shows
        // "this signature broke" instead of a wall of unresolved cheats.
        hx::TrainerDoc doc;
        doc.cheats = app.cheats;
        auto report = hx::diagnose_recipe(app.target, doc, nullptr);
        app.addlog("recipe diagnosis: " + report.summary());
        for (const auto& issue : report.issues)
            app.addlog("  " + issue.label + ": " + hx::recipe_issue_name(issue.kind) +
                       (issue.matchCount ? " (" + std::to_string(issue.matchCount) + " matches)" : "") +
                       (issue.detail.empty() ? "" : " - " + issue.detail));
        if (report.clean()) app.toast("all cheats resolve in this build");
        else app.toast(std::to_string(report.issues.size()) + " cheat(s) need attention - see log");
    }
    if (!attached) ImGui::EndDisabled();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Check every AOB and pointer cheat against the attached target.\n"
                          "Shows which ones broke and why. Script cheats need a live apply to check.");
    ImGui::SameLine();
    if (!attached) ImGui::BeginDisabled();
    if (ImGui::Button("Validate All")) health_validate_all(app);
    if (!attached) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("Check every cheat's AOB against the live game build.");
    static int healthFilter = 0; // 0 = All, 1 = Healthy only, 2 = Issues only
    ImGui::SameLine();
    ImGui::SetNextItemWidth(115);
    const char* healthFilterNames[] = { "Health: All", "Healthy only", "Issues only" };
    ImGui::Combo("##health-filter", &healthFilter, healthFilterNames, 3);
    ImGui::SameLine(); if (ImGui::Button("All OFF")) { for (auto& c : app.cheats) c.freeze = false; }
    // Export row on its own line so toolbar buttons never clip at 1280x720.
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.55f, 0.33f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.27f, 0.70f, 0.42f, 1.0f));
    if (ImGui::Button("Export Trainer (.exe)")) {
        app.trainerExportChosenPath.clear();
        if (attached && !app.healthValidated) health_validate_all(app);
        app.trainerExportModalOpen = true;
    }
    ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Fast path: writes next to this tool (opens export check & options).");
    ImGui::SameLine();
    if (ImGui::Button("Export As...")) {
        std::string defaultName;
        for (const char* p = app.trainerTitle; *p; ++p)
            defaultName += (isalnum((unsigned char)*p) || *p == ' ' || *p == '-' || *p == '_') ? *p : '_';
        if (defaultName.empty()) defaultName = "Hexforge Trainer";
        defaultName += ".exe";
        const std::string picked = pick_file(true, L"Trainer executable (*.exe)\0*.exe\0All files\0*.*\0",
                                             L"exe", widen(defaultName).c_str());
        if (!picked.empty()) {
            app.trainerExportChosenPath = widen(picked);
            if (attached && !app.healthValidated) health_validate_all(app);
            app.trainerExportModalOpen = true;
        }
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Pick a destination folder and file name (opens export check & options).");

    if (app.trainerExportModalOpen) {
        ImGui::OpenPopup("Export Trainer Preparation");
        app.trainerExportModalOpen = false;
    }
    if (ImGui::BeginPopupModal("Export Trainer Preparation", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        size_t nOk = 0, nChg = 0, nBrk = 0, nPau = 0, nUnk = 0, nAbs = 0;
        for (size_t ci = 0; ci < app.cheats.size(); ++ci) {
            if (app.cheats[ci].kind == 0) ++nAbs;
            hx::CheatHealth h = ci < app.healthReports.size() ? app.healthReports[ci].health : hx::CheatHealth::Unknown;
            if (h == hx::CheatHealth::Healthy) ++nOk;
            else if (h == hx::CheatHealth::Changed) ++nChg;
            else if (h == hx::CheatHealth::Broken) ++nBrk;
            else if (h == hx::CheatHealth::Paused) ++nPau;
            else ++nUnk;
        }
        ImGui::Text("Health summary: %zu OK, %zu Changed, %zu Broken, %zu Paused, %zu Unknown",
                    nOk, nChg, nBrk, nPau, nUnk);
        if (nBrk > 0) {
            ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f),
                               "%zu cheat(s) are Broken - the exported trainer will start with them disabled.", nBrk);
        }
        if (nAbs > 0) {
            ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1.0f),
                               "%zu absolute-address value cheat(s) will not survive a restart - use pointer or AOB cheats.", nAbs);
        }
        {
            hx::TrainerDoc previewDoc;
            if (trainer_doc(app, previewDoc)) {
                auto audit = hx::audit_trainer_readiness(previewDoc, app.target.attached() ? &app.target : nullptr);
                ImGui::Separator();
                ImGui::TextColored(audit.errorCount ? ImVec4(1.0f, 0.4f, 0.4f, 1)
                                  : audit.warningCount ? ImVec4(1.0f, 0.78f, 0.3f, 1)
                                                       : ImVec4(0.24f, 0.86f, 0.52f, 1),
                                   "Pre-Flight Audit (%s): %zu clean, %zu warning(s), %zu error(s)",
                                   audit.checkedLive ? "live" : "offline - not attached",
                                   audit.okCount, audit.warningCount, audit.errorCount);
                if (!audit.findings.empty()) {
                    ImGui::BeginChild("##preflight", ImVec2(480, 96), ImGuiChildFlags_Borders);
                    for (const auto& f : audit.findings) {
                        ImVec4 col = f.severity == hx::AuditSeverity::Error ? ImVec4(1.0f, 0.42f, 0.42f, 1)
                                   : ImVec4(1.0f, 0.75f, 0.32f, 1);
                        ImGui::TextColored(col, "[%s] %s: %s",
                                           f.severity == hx::AuditSeverity::Error ? "ERR" : "WARN",
                                           f.cheatLabel.c_str(), f.message.c_str());
                    }
                    ImGui::EndChild();
                }
            }
        }
        ImGui::Separator();
        ImGui::TextUnformatted("Export options:");
        ImGui::Checkbox("Include Lua cheats (uses embedded runtime)", &app.trainerExportIncludeLua);
        ImGui::Checkbox("Include value / pointer cheats", &app.trainerExportIncludeValue);
        ImGui::Checkbox("Include AOB NOP / code cheats", &app.trainerExportIncludeCode);
        ImGui::Checkbox(("Embed active theme (" + std::string(hx::theme_of(app.theme).name) + ")").c_str(),
                        &app.trainerExportEmbedTheme);
        ImGui::Checkbox("Embed window layout", &app.trainerExportEmbedLayout);
        ImGui::Checkbox("Embed health #VERSION records", &app.trainerExportEmbedVersion);
        ImGui::Separator();
        if (ImGui::Button("Cancel", ImVec2(100, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::SameLine();
        if (ui_primary_button("Export now", ImVec2(120, 0))) {
            export_trainer(app, app.trainerExportChosenPath.empty() ? nullptr : &app.trainerExportChosenPath);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (app.ctSummaryModalOpen) {
        ImGui::OpenPopup("CT Import Summary");
        app.ctSummaryModalOpen = false;
    }
    if (ImGui::BeginPopupModal("CT Import Summary", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextWrapped("%s", app.ctSummaryText.c_str());
        ImGui::Separator();

        auto map_ct_type_to_struct = [](int t) -> int {
            switch (t) {
                case 0: return 8; // int8
                case 1: return 6; // int16
                case 2: return 0; // int32
                case 3: return 3; // int64
                case 4: return 2; // float
                case 5: return 4; // double
                default: return 0;
            }
        };

        if (ImGui::BeginTabBar("##ct_summary_tabs")) {
            if (!app.ctLastImport.blueprints.empty()) {
                char tabLbl[64];
                snprintf(tabLbl, sizeof(tabLbl), "AOB Blueprints (%zu)", app.ctLastImport.blueprints.size());
                if (ImGui::BeginTabItem(tabLbl)) {
                    ImGui::TextDisabled("Read-only AOB hook sites extracted from scripts (nothing auto-executed):");
                    static char ctBpFilter[96] = "";
                    ImGui::SetNextItemWidth(220);
                    ImGui::InputTextWithHint("##ct_bp_filter", "Filter by cheat name or symbol...", ctBpFilter, sizeof(ctBpFilter));
                    ImGui::SameLine();
                    if (app.ctValBusy.load()) {
                        ImGui::SetNextItemWidth(140);
                        ImGui::ProgressBar(app.ctValProgress.load(), ImVec2(140, 0));
                        ImGui::SameLine();
                        if (ImGui::SmallButton("Cancel##ctval")) app.ctValCancel = true;
                    } else {
                        const bool canCheck = app.target.attached();
                        if (!canCheck) ImGui::BeginDisabled();
                        if (ImGui::SmallButton("Check All on Target")) ct_start_live_validation(app);
                        if (!canCheck) ImGui::EndDisabled();
                        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                            ImGui::SetTooltip(canCheck
                                ? "Scan executable sections in the background for every AOB blueprint (UNIQUE / AMBIGUOUS / MISSING)."
                                : "Attach to a target process or Static PE first.");
                    }
                    auto icontains = [](const std::string& hay, const char* needle) -> bool {
                        if (!needle || !needle[0]) return true;
                        std::string h = hay, n = needle;
                        for (char& ch : h) ch = (char)std::tolower((unsigned char)ch);
                        for (char& ch : n) ch = (char)std::tolower((unsigned char)ch);
                        return h.find(n) != std::string::npos;
                    };
                    if (ImGui::BeginTable("##ct_bp_tbl", 6,
                                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                          ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX |
                                          ImGuiTableFlags_SizingFixedFit,
                                          ImVec2(1080, 280))) {
                        ImGui::TableSetupScrollFreeze(0, 1);
                        ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed, 68);
                        ImGui::TableSetupColumn("Cheat Name", ImGuiTableColumnFlags_WidthFixed, 175);
                        ImGui::TableSetupColumn("AOB Symbol", ImGuiTableColumnFlags_WidthFixed, 155);
                        ImGui::TableSetupColumn("Module", ImGuiTableColumnFlags_WidthFixed, 80);
                        ImGui::TableSetupColumn("AOB Pattern", ImGuiTableColumnFlags_WidthFixed, 185);
                        ImGui::TableSetupColumn("Actions", ImGuiTableColumnFlags_WidthFixed, 385);
                        ImGui::TableHeadersRow();

                        for (size_t bi = 0; bi < app.ctLastImport.blueprints.size(); ++bi) {
                            const auto& bp = app.ctLastImport.blueprints[bi];
                            std::string usedAll;
                            for (size_t ui = 0; ui < bp.usedBy.size(); ++ui) {
                                if (!usedAll.empty()) usedAll += ", ";
                                usedAll += bp.usedBy[ui];
                            }
                            if (ctBpFilter[0] &&
                                !icontains(usedAll, ctBpFilter) &&
                                !icontains(bp.symbol, ctBpFilter) &&
                                !icontains(bp.module, ctBpFilter) &&
                                !icontains(bp.aobPattern, ctBpFilter)) {
                                continue;
                            }
                            ImGui::TableNextRow();
                            ImGui::PushID((int)(50000 + bi));
                            ImGui::TableSetColumnIndex(0);
                            if (bp.liveStatus == 1) {
                                ImGui::TextColored(ImVec4(0.24f, 0.86f, 0.52f, 1.0f), "UNIQUE");
                                if (ImGui::IsItemHovered())
                                    ImGui::SetTooltip("Unique match @ 0x%llX%s%s",
                                                      (unsigned long long)bp.liveAddr,
                                                      bp.liveModOff.empty() ? "" : " (",
                                                      bp.liveModOff.empty() ? "" : (bp.liveModOff + ")").c_str());
                            } else if (bp.liveStatus == 2) {
                                ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1.0f), "AMBIG");
                                if (ImGui::IsItemHovered())
                                    ImGui::SetTooltip("Matched >1 sites in target; narrow in Scanner before patching.");
                            } else if (bp.liveStatus == 3) {
                                ImGui::TextColored(ImVec4(1.0f, 0.42f, 0.42f, 1.0f), "MISSING");
                                if (ImGui::IsItemHovered())
                                    ImGui::SetTooltip("0 matches in current target (game may have updated).");
                            } else {
                                ImGui::TextDisabled("?");
                            }
                            ImGui::TableSetColumnIndex(1);
                            std::string used;
                            for (size_t ui = 0; ui < bp.usedBy.size() && ui < 2; ++ui) {
                                if (!used.empty()) used += ", ";
                                used += bp.usedBy[ui];
                            }
                            if (bp.usedBy.size() > 2) used += " +" + std::to_string(bp.usedBy.size() - 2);
                            ImGui::TextUnformatted(used.c_str());
                            if (ImGui::IsItemHovered() && !bp.usedBy.empty()) {
                                std::string tip;
                                for (const auto& u : bp.usedBy) tip += u + "\n";
                                ImGui::SetTooltip("%s", tip.c_str());
                            }
                            ImGui::TableSetColumnIndex(2);
                            ImGui::TextDisabled("%s", bp.symbol.c_str());
                            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", bp.symbol.c_str());
                            ImGui::TableSetColumnIndex(3);
                            ImGui::TextDisabled("%s", bp.module.empty() ? "(any)" : bp.module.c_str());
                            ImGui::TableSetColumnIndex(4);
                            ImGui::TextUnformatted(bp.aobPattern.c_str());
                            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", bp.aobPattern.c_str());
                            ImGui::TableSetColumnIndex(5);
                            if (ImGui::SmallButton("Scan")) {
                                snprintf(app.aobText, sizeof(app.aobText), "%s", bp.aobPattern.c_str());
                                app.scanKind = 1;
                                app.pendingTab = "Scanner";
                                app.toast("AOB loaded into Scanner");
                                ImGui::CloseCurrentPopup();
                            }
                            ImGui::SameLine();
                            if (ImGui::SmallButton("Disasm")) {
                                if (!app.target.attached()) {
                                    app.toast("attach to a target or Static PE first");
                                } else if (bp.liveStatus == 1 && bp.liveAddr != 0) {
                                    snprintf(app.disasmAddr, sizeof(app.disasmAddr), "%llX",
                                             (unsigned long long)bp.liveAddr);
                                    app.pendingTab = "Disasm";
                                    app.toast("jumped to unique AOB match in Disasm");
                                    ImGui::CloseCurrentPopup();
                                } else {
                                    std::vector<uint8_t> pat;
                                    std::vector<bool> mask;
                                    if (!hx::parse_aob(bp.aobPattern, pat, mask)) {
                                        app.toast("invalid AOB pattern");
                                    } else {
                                        uintptr_t lo = 0, hi = 0;
                                        if (!bp.module.empty()) {
                                            for (const auto& m : app.modules) {
                                                std::string mn = w2u(m.name);
                                                if (_stricmp(mn.c_str(), bp.module.c_str()) == 0) {
                                                    lo = m.base; hi = m.base + m.size; break;
                                                }
                                            }
                                        }
                                        size_t matchCount = 0;
                                        uintptr_t hit = app.target.pattern_find(pat, mask, lo, hi, 2, true, &matchCount);
                                        if (matchCount == 1 && hit != 0) {
                                            snprintf(app.disasmAddr, sizeof(app.disasmAddr), "%llX",
                                                     (unsigned long long)hit);
                                            app.pendingTab = "Disasm";
                                            app.toast("jumped to unique AOB match in Disasm");
                                            ImGui::CloseCurrentPopup();
                                        } else if (matchCount == 0) {
                                            app.addlog("CT blueprint Disasm: 0 matches for " + bp.symbol + " (" + bp.aobPattern + ")");
                                            app.toast("AOB not found in target (0 matches)");
                                        } else {
                                            app.addlog("CT blueprint Disasm: ambiguous (>1 matches) for " + bp.symbol);
                                            app.toast("AOB ambiguous (>1 matches) - inspect in Scanner");
                                        }
                                    }
                                }
                            }
                            if (bp.liveStatus == 1 && bp.liveAddr != 0) {
                                ImGui::SameLine();
                                if (ImGui::SmallButton("+NOP")) {
                                    int instLen = 0, dummyReg = 1;
                                    std::string instText;
                                    if (!ct_decode_site_info(app, bp.liveAddr, instLen, dummyReg, instText) || instLen <= 0 || instLen > 15) {
                                        app.toast("Zydis decode failed at matched site - inspect in Disasm");
                                    } else {
                                        Cheat c;
                                        c.kind = 1;
                                        c.mode = 0;
                                        c.freeze = false; // always OFF
                                        snprintf(c.label, sizeof(c.label), "[CT] %s", bp.symbol.substr(0, 41).c_str());
                                        snprintf(c.aob, sizeof(c.aob), "%s", bp.aobPattern.c_str());
                                        snprintf(c.value, sizeof(c.value), "%d", instLen);
                                        if (!bp.module.empty()) snprintf(c.module, sizeof(c.module), "%s", bp.module.c_str());
                                        app.cheats.push_back(std::move(c));
                                        const size_t newIdx = app.cheats.size() - 1;
                                        health_record_version(app, newIdx);
                                        app.hotkeysDirty = true;
                                        app.addlog("added CT AOB NOP '" + bp.symbol + "' (" + std::to_string(instLen) +
                                                   " bytes: " + instText + ") to Trainer (OFF)");
                                        app.toast("added AOB NOP (" + std::to_string(instLen) + " bytes, OFF)");
                                    }
                                }
                                if (ImGui::IsItemHovered())
                                    ImGui::SetTooltip("Decode exact instruction length with Zydis, record #VERSION, and add Kind 1 AOB NOP (OFF).");
                                ImGui::SameLine();
                                if (ImGui::SmallButton("+Capture")) {
                                    int instLen = 0, regIdx = 1;
                                    std::string instText;
                                    ct_decode_site_info(app, bp.liveAddr, instLen, regIdx, instText);
                                    app.ctCapBpIdx = bi;
                                    app.ctCapRegIdx = regIdx;
                                    snprintf(app.ctCapSym, sizeof(app.ctCapSym), "%s", bp.symbol.c_str());
                                    snprintf(app.ctCapInstText, sizeof(app.ctCapInstText), "%s",
                                             instText.empty() ? "(could not decode instruction)" : instText.c_str());
                                    app.ctCapModalOpen = true;
                                }
                                if (ImGui::IsItemHovered())
                                    ImGui::SetTooltip("Pick register (auto-detected via Zydis) and add a Lua umf.capture_ptr() hook (OFF).");
                            }
                            ImGui::SameLine();
                            if (ImGui::SmallButton("+Lua")) {
                                Cheat c;
                                c.kind = 5;
                                c.mode = 0;
                                c.freeze = false; // always sanitized OFF
                                std::string safeSym;
                                for (char ch : bp.symbol)
                                    safeSym.push_back((std::isalnum((unsigned char)ch) || ch == '_') ? ch : '_');
                                if (safeSym.empty()) safeSym = "site";
                                snprintf(c.label, sizeof(c.label), "[CT] %s", bp.symbol.substr(0, 41).c_str());
                                std::string varName = "_hx_ct_" + safeSym;
                                std::string aobCall = bp.module.empty()
                                    ? ("umf.aob(\"" + bp.aobPattern + "\")")
                                    : ("umf.aob(\"" + bp.aobPattern + "\", \"" + bp.module + "\")");
                                c.script = "-- CT Blueprint Hook (ADR-066): " + bp.symbol + "\n"
                                           "local addr = " + aobCall + "\n"
                                           "if not addr then umf.log(\"AOB not found: " + bp.symbol + "\") return end\n"
                                           + varName + " = umf.hook(addr, function(rcx, rdx, r8, r9)\n"
                                           "  -- Observational hook; capture a struct base with:\n"
                                           "  -- umf.capture_ptr(\"" + safeSym + "\", rcx)\n"
                                           "end)\n"
                                           "umf.log(string.format(\"hooked " + bp.symbol + " @ 0x%X\", addr))\n";
                                c.scriptOff = "if " + varName + " then umf.unhook(" + varName + "); " + varName + " = nil end\n";
                                app.cheats.push_back(std::move(c));
                                app.hotkeysDirty = true;
                                app.addlog("added CT Lua hook blueprint '" + bp.symbol + "' to Trainer (OFF)");
                                app.toast("added Lua hook blueprint (OFF)");
                            }
                            if (ImGui::IsItemHovered())
                                ImGui::SetTooltip("Add a ready-to-edit Lua hook Trainer row using umf.aob() (always added OFF).");
                            if (bp.liveStatus == 3) {
                                ImGui::SameLine();
                                if (ImGui::SmallButton("Migrate")) {
                                    std::vector<uint8_t> pat;
                                    std::vector<bool> mask;
                                    std::vector<uint8_t> concrete;
                                    if (hx::parse_aob(bp.aobPattern, pat, mask)) {
                                        for (size_t k = 0; k < pat.size(); ++k) {
                                            if (!mask[k]) break;
                                            concrete.push_back(pat[k]);
                                        }
                                    }
                                    std::vector<uint8_t> semPat, semMask;
                                    std::string relaxed = bp.aobPattern;
                                    std::string semText;
                                    if (concrete.size() >= 6 &&
                                        hx::build_semantic_aob(concrete,
                                                               app.target.architecture() == hx::TargetArchitecture::X86,
                                                               semPat, semMask, semText) &&
                                        !semText.empty()) {
                                        relaxed = semText;
                                    }
                                    snprintf(app.aobText, sizeof(app.aobText), "%s", relaxed.c_str());
                                    app.scanKind = 1;
                                    app.pendingTab = "Scanner";
                                    app.addlog("CT Migrate (read-only): loaded relaxed semantic AOB for '" + bp.symbol + "' into Scanner");
                                    app.toast("loaded relaxed AOB into Scanner (read-only)");
                                    ImGui::CloseCurrentPopup();
                                }
                                if (ImGui::IsItemHovered())
                                    ImGui::SetTooltip("Relax displacements with Zydis semantic AOB and load into Scanner (read-only).");
                            }
                            ImGui::PopID();
                        }
                        ImGui::EndTable();
                    }
                    ImGui::EndTabItem();
                }
            }

            if (!app.ctLastImport.symbolFields.empty()) {
                char tabLbl[64];
                snprintf(tabLbl, sizeof(tabLbl), "Symbol Structs (%zu)", app.ctLastImport.symbolFields.size());
                if (ImGui::BeginTabItem(tabLbl)) {
                    ImGui::TextDisabled("Dynamic script symbols & offsets extracted from table. Click 'Load into Struct', then paste the live base pointer:");
                    // Group fields by symbol name (preserving first-seen order).
                    std::vector<std::string> symOrder;
                    for (const auto& sf : app.ctLastImport.symbolFields) {
                        if (std::find(symOrder.begin(), symOrder.end(), sf.symbol) == symOrder.end())
                            symOrder.push_back(sf.symbol);
                    }
                    ImGui::BeginChild("##ct_sym_structs", ImVec2(820, 230), true);
                    for (size_t si = 0; si < symOrder.size(); ++si) {
                        const std::string& sym = symOrder[si];
                        std::vector<const hx::CtSymbolField*> grp;
                        for (const auto& sf : app.ctLastImport.symbolFields)
                            if (sf.symbol == sym) grp.push_back(&sf);
                        ImGui::PushID((int)(60000 + si));
                        ImGui::TextColored(ImVec4(0.49f, 0.36f, 1.0f, 1.0f), "%s", sym.c_str());
                        ImGui::SameLine();
                        ImGui::TextDisabled("(%zu field(s))", grp.size());
                        ImGui::SameLine();
                        if (ImGui::SmallButton("Load into Struct")) {
                            app.structFields.clear();
                            app.structClass = sym;
                            for (const auto* f : grp) {
                                if (f->offset < 0 || f->offset > 0x100000) continue;
                                StructField sf;
                                sf.offset = (int)f->offset;
                                sf.type = map_ct_type_to_struct(f->type);
                                snprintf(sf.name, sizeof(sf.name), "%s", f->description.substr(0, 47).c_str());
                                app.structFields.push_back(sf);
                            }
                            std::sort(app.structFields.begin(), app.structFields.end(),
                                      [](const StructField& a, const StructField& b) { return a.offset < b.offset; });
                            app.pendingTab = "Struct";
                            app.addlog("loaded " + std::to_string(app.structFields.size()) +
                                       " CT symbol fields for '" + sym + "' into Struct Dissector");
                            app.toast("loaded '" + sym + "' fields into Struct (paste live base)");
                            ImGui::CloseCurrentPopup();
                        }
                        for (const auto* f : grp) {
                            ImGui::BulletText("+0x%llX  %-28s  (%s)%s",
                                              (unsigned long long)f->offset,
                                              f->description.c_str(),
                                              hx::scan_type_name(f->type),
                                              f->derefChain ? "  [ptr deref]" : "");
                        }
                        ImGui::Separator();
                        ImGui::PopID();
                    }
                    ImGui::EndChild();
                    ImGui::EndTabItem();
                }
            }

            if (!app.ctLastImport.notes.empty()) {
                char tabLbl[64];
                snprintf(tabLbl, sizeof(tabLbl), "Notes / Skipped (%zu)", app.ctLastImport.notes.size());
                if (ImGui::BeginTabItem(tabLbl)) {
                    ImGui::BeginChild("##ctnotes", ImVec2(820, 220), true);
                    for (const auto& note : app.ctLastImport.notes)
                        ImGui::BulletText("%s", note.c_str());
                    ImGui::EndChild();
                    ImGui::EndTabItem();
                }
            }
            ImGui::EndTabBar();
        }
        ImGui::Separator();
        if (ImGui::Button("OK", ImVec2(100, 0))) ImGui::CloseCurrentPopup();

        // ADR-066: nested +Capture Ptr register-picker modal (Zydis auto-detected base reg)
        if (app.ctCapModalOpen) {
            ImGui::OpenPopup("CT Capture Pointer");
            app.ctCapModalOpen = false;
        }
        if (ImGui::BeginPopupModal("CT Capture Pointer", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            if (app.ctCapBpIdx < app.ctLastImport.blueprints.size()) {
                const auto& bp = app.ctLastImport.blueprints[app.ctCapBpIdx];
                ImGui::Text("Site: %s%s%s", bp.symbol.c_str(),
                            bp.liveModOff.empty() ? "" : "  (",
                            bp.liveModOff.empty() ? "" : (bp.liveModOff + ")").c_str());
                ImGui::TextColored(ImVec4(0.62f, 0.72f, 1.0f, 1.0f), "Decoded: %s", app.ctCapInstText);
                ImGui::Separator();
                static const char* kCapRegs[] = { "rax (ctx.rax)", "rcx", "rdx", "r8", "r9" };
                ImGui::SetNextItemWidth(160);
                ImGui::Combo("Base register", &app.ctCapRegIdx, kCapRegs, 5);
                ImGui::SetNextItemWidth(220);
                ImGui::InputText("Capture symbol", app.ctCapSym, sizeof(app.ctCapSym));
                ImGui::TextDisabled("Stores the register value itself via umf.capture_ptr(sym, reg) (no mutation).");
                ImGui::Separator();
                if (ImGui::Button("Cancel", ImVec2(90, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape))
                    ImGui::CloseCurrentPopup();
                ImGui::SameLine();
                if (ui_primary_button("Add Lua Capture (OFF)", ImVec2(170, 0))) {
                    Cheat c;
                    c.kind = 5;
                    c.mode = 0;
                    c.freeze = false; // always OFF
                    std::string symName = app.ctCapSym[0] ? std::string(app.ctCapSym) : bp.symbol;
                    std::string safeSym;
                    for (char ch : symName)
                        safeSym.push_back((std::isalnum((unsigned char)ch) || ch == '_') ? ch : '_');
                    if (safeSym.empty()) safeSym = "ptr";
                    snprintf(c.label, sizeof(c.label), "[CT] Capture %s", symName.substr(0, 33).c_str());
                    std::string varName = "_hx_cap_" + safeSym;
                    std::string aobCall = bp.module.empty()
                        ? ("umf.aob(\"" + bp.aobPattern + "\")")
                        : ("umf.aob(\"" + bp.aobPattern + "\", \"" + bp.module + "\")");
                    std::string hookBody;
                    if (app.ctCapRegIdx == 0) {
                        // rax is exposed on ctx with {mutate = true}; no fields are modified (observational).
                        hookBody = varName + " = umf.hook(addr, function(ctx)\n"
                                   "  if ctx.rax and ctx.rax ~= 0 then umf.capture_ptr(\"" + safeSym + "\", ctx.rax) end\n"
                                   "end, {mutate = true})\n";
                    } else {
                        static const char* kRegNames[] = { "rax", "rcx", "rdx", "r8", "r9" };
                        const char* rn = kRegNames[std::clamp(app.ctCapRegIdx, 1, 4)];
                        hookBody = varName + " = umf.hook(addr, function(rcx, rdx, r8, r9)\n"
                                   "  if " + std::string(rn) + " and " + std::string(rn) + " ~= 0 then umf.capture_ptr(\"" + safeSym + "\", " + std::string(rn) + ") end\n"
                                   "end)\n";
                    }
                    c.script = "-- CT Capture Pointer (ADR-066): " + bp.symbol + " (" + std::string(app.ctCapInstText) + ")\n"
                               "local addr = " + aobCall + "\n"
                               "if not addr then umf.log(\"AOB not found: " + bp.symbol + "\") return end\n" +
                               hookBody +
                               "umf.log(string.format(\"capturing " + safeSym + " @ 0x%X\", addr))\n";
                    c.scriptOff = "if " + varName + " then umf.unhook(" + varName + "); " + varName + " = nil end\n";
                    app.cheats.push_back(std::move(c));
                    app.hotkeysDirty = true;
                    app.addlog("added CT Lua pointer capture '" + safeSym + "' to Trainer (OFF)");
                    app.toast("added Lua pointer capture (OFF)");
                    ImGui::CloseCurrentPopup();
                }
            } else {
                ImGui::TextDisabled("Blueprint no longer available.");
                if (ImGui::Button("Close")) ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }

        ImGui::EndPopup();
    }

    if (app.trainerThemePromptOpen) {
        ImGui::OpenPopup("Switch Theme?");
        app.trainerThemePromptOpen = false;
    }
    if (ImGui::BeginPopupModal("Switch Theme?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextWrapped("This document was authored in %s. Switch Studio's active theme to match?",
                           hx::theme_of(app.trainerLoadedTheme).name);
        ImGui::Separator();
        if (ImGui::Button("Keep current", ImVec2(120, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::SameLine();
        if (ui_primary_button("Switch theme", ImVec2(120, 0))) {
            app.theme = app.trainerLoadedTheme;
            hx::apply_theme(app.theme);
            save_settings(app);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    const char* tgt = !app.attachedName.empty() ? app.attachedName.c_str()
                      : (app.selectedName.empty() ? "(attach a target)" : app.selectedName.c_str());
    ImGui::TextDisabled("target: %s", tgt);
    ImGui::TextDisabled("Theme: %s (change it in Settings before exporting)", hx::theme_of(app.theme).name);

    // Branding that gets baked into the exported trainer.
    ImGui::SetNextItemWidth(150); ImGui::InputTextWithHint("##gh", "GitHub URL", app.trainerGithub, sizeof(app.trainerGithub));
    ImGui::SameLine(); ImGui::SetNextItemWidth(170); ImGui::InputTextWithHint("##updurl", "Update URL (optional https)", app.trainerUpdateUrl, sizeof(app.trainerUpdateUrl));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Optional HTTPS GitHub Releases URL for the Trainer 'Check for update' button (hidden if blank).");
    ImGui::SameLine(); ImGui::SetNextItemWidth(150); ImGui::InputTextWithHint("##dc", "Discord URL", app.trainerDiscord, sizeof(app.trainerDiscord));
    ImGui::SameLine(); ImGui::SetNextItemWidth(120); ImGui::InputTextWithHint("##au", "author", app.trainerAuthor, sizeof(app.trainerAuthor));
    ImGui::SameLine(); ImGui::SetNextItemWidth(70); ImGui::InputTextWithHint("##ver", "ver", app.trainerVersion, sizeof(app.trainerVersion));
    ImGui::SameLine(); ImGui::SetNextItemWidth(230); ImGui::InputTextWithHint("##img", "cover image path (.png/.jpg)", app.trainerImage, sizeof(app.trainerImage));
    ImGui::SameLine();
    if (ImGui::Button("Browse")) {
        std::string p = pick_file(false, L"Images\0*.png;*.jpg;*.jpeg;*.bmp\0All\0*.*\0", L"png");
        if (!p.empty() && !copy_ui_text(app.trainerImage, p)) app.addlog("image selection failed: path exceeds 299 UTF-8 bytes");
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear img")) app.trainerImage[0] = 0;

    // ── Trainer window layout (Phase F) ─────────────────────────────────────
    if (ImGui::CollapsingHeader("Trainer window layout")) {
        ImGui::SetNextItemWidth(90);
        if (ImGui::SliderInt("columns", &app.layout.columns, 1, 4)) app.layoutDirty = true;
        ImGui::SameLine(); ImGui::SetNextItemWidth(110);
        if (ImGui::SliderInt("button width", &app.layout.buttonWidth, 80, 600)) app.layoutDirty = true;
        ImGui::SameLine(); ImGui::SetNextItemWidth(110);
        if (ImGui::SliderInt("button height", &app.layout.buttonHeight, 20, 120)) app.layoutDirty = true;
        ImGui::SameLine(); ImGui::SetNextItemWidth(80);
        if (ImGui::SliderInt("spacing", &app.layout.spacing, 0, 40)) app.layoutDirty = true;
        float accent[4] = {
            ((app.layout.accent >> 24) & 0xFF) / 255.0f, ((app.layout.accent >> 16) & 0xFF) / 255.0f,
            ((app.layout.accent >> 8) & 0xFF) / 255.0f, (app.layout.accent & 0xFF) / 255.0f };
        if (ImGui::ColorEdit4("accent", accent, ImGuiColorEditFlags_NoInputs)) {
            app.layout.accent = ((uint32_t)(accent[0] * 255) << 24) | ((uint32_t)(accent[1] * 255) << 16) |
                                ((uint32_t)(accent[2] * 255) << 8) | (uint32_t)(accent[3] * 255);
            app.layoutDirty = true;
        }
        ImGui::TextDisabled("Cheat order and visibility:");

        // Keep the layout's item list in sync with the cheat list (append new).
        if (app.layout.items.size() != app.cheats.size()) {
            auto fresh = hx::default_layout(app.cheats.size());
            // Preserve user-set order/hidden for cheats that still exist.
            for (auto& item : fresh.items)
                for (const auto& old : app.layout.items)
                    if (old.cheat == item.cheat) { item.order = old.order; item.hidden = old.hidden; }
            app.layout.items = std::move(fresh.items);
            app.layoutDirty = true;
        }
        // Rows are drawn in layout order (hidden included), so up/down moves the
        // row the user sees instead of silently editing an order field. The move
        // itself is applied once after the loop: it rewrites the item vector, so
        // applying it mid-iteration would invalidate the row references.
        int moveRow = -1, moveDelta = 0;
        const auto rows = hx::layout_sorted_items(app.layout);
        for (size_t row = 0; row < rows.size(); ++row) {
            hx::TrainerLayout::Item& item = app.layout.items[rows[row]];
            const size_t cheat = item.cheat;
            ImGui::PushID((int)cheat);
            ImGui::Text("%2zu", row);
            ImGui::SameLine();
            bool hidden = item.hidden;
            if (ImGui::Checkbox("hidden", &hidden)) { item.hidden = hidden; app.layoutDirty = true; }
            ImGui::SameLine();
            if (ImGui::SmallButton("up")) { moveRow = (int)row; moveDelta = -1; }
            ImGui::SameLine();
            if (ImGui::SmallButton("down")) { moveRow = (int)row; moveDelta = 1; }
            ImGui::SameLine();
            ImGui::TextDisabled("%s", cheat < app.cheats.size() ? app.cheats[cheat].label : "(removed)");
            ImGui::PopID();
        }
        if (moveRow >= 0 && hx::move_layout_item(app.layout, (size_t)moveRow, moveDelta))
            app.layoutDirty = true;
        auto check = hx::validate_layout(app.layout, app.cheats.size());
        if (!check.ok)
            ImGui::TextColored(ImVec4(1, 0.5f, 0.5f, 1), "layout invalid: %s", check.error.c_str());
        else
            ImGui::TextDisabled("layout valid; the exported trainer uses it");
        ImGui::SameLine();
        if (ImGui::Button("Reset layout")) { app.layout = hx::default_layout(app.cheats.size()); app.layoutDirty = true; }
    }
    ImGui::SameLine();
    if (app.trainerImage[0]) {
        bool ok = GetFileAttributesW(widen(app.trainerImage).c_str()) != INVALID_FILE_ATTRIBUTES;
        ImGui::TextColored(ok ? ImVec4(0.24f, 0.86f, 0.52f, 1) : ImVec4(1, 0.4f, 0.4f, 1),
                           ok ? "image ok" : "image not found");
    } else {
        ImGui::TextDisabled("image: none");
    }

    // Persistent action feedback: the Log tab is usually closed, so the last
    // Save/Load/Export (and its absolute path) stays visible here.
    ImGui::Separator();
    if (app.trainerStatus.empty()) {
        ImGui::TextDisabled("Last: no trainer action yet.");
    } else {
        ImGui::TextColored(app.trainerStatusError ? ImVec4(1.0f, 0.45f, 0.45f, 1.0f)
                                                  : ImVec4(0.24f, 0.86f, 0.52f, 1.0f),
                           "Last: %s", app.trainerStatus.c_str());
    }
    if (!app.trainerLastPath.empty()) {
        ImGui::SameLine();
        if (ImGui::SmallButton("Reveal in Explorer")) reveal_path(app.trainerLastPath);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Open the folder and select the file.\n%s", w2u(app.trainerLastPath).c_str());
        const bool isExe = app.trainerLastPath.size() >= 4 &&
                           _wcsicmp(app.trainerLastPath.c_str() + app.trainerLastPath.size() - 4, L".exe") == 0;
        if (isExe) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Run now"))
                ShellExecuteW(nullptr, L"open", app.trainerLastPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Launch the exported standalone trainer executable.");
        }
    }
    ImGui::TextDisabled("To change an amount (e.g. ammo), just edit its Value box and click Set - keep the same cheat, no need to add a new one. "
                        "Mode Toggle = Freeze/hotkey locks the value on/off (god mode, infinite ammo). Mode Set once = hotkey writes it one time. "
                        "Per-row [i] adds a note (e.g. in-game caps). Double-click an Address to edit it. GitHub/Discord/image are baked into the exported .exe.");
    ImGui::Separator();

    if (app.cheats.empty()) {
        ImGui::TextDisabled("No cheats yet. Right-click a Scanner result -> Add to Trainer, or click Add blank.");
        return;
    }

    health_draw_banner(app);
    {
        size_t absValueCount = 0;
        std::unordered_map<int, int> liveKeyCounts;
        std::vector<int> liveKeyOrder;
        for (const auto& c : app.cheats) {
            if (c.kind == 0) ++absValueCount;
            if (c.hotkey) {
                if (liveKeyCounts[c.hotkey] == 0) liveKeyOrder.push_back(c.hotkey);
                ++liveKeyCounts[c.hotkey];
            }
        }
        if (absValueCount > 0) {
            ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1.0f),
                               "Note: %zu absolute-address value cheat(s) will not survive a game restart - use pointer or AOB cheats for exported trainers.",
                               absValueCount);
        }
        std::string dupSummary;
        for (int hk : liveKeyOrder) {
            if (liveKeyCounts[hk] > 1) {
                if (!dupSummary.empty()) dupSummary += ", ";
                dupSummary += hx::hk_name(hk) + " (" + std::to_string(liveKeyCounts[hk]) + " rows)";
            }
        }
        if (!dupSummary.empty()) {
            ImGui::TextColored(ImVec4(1.0f, 0.32f, 0.36f, 1.0f),
                               "Warning: duplicate hotkey binding(s): %s - pressing a shared key triggers all bound rows together.",
                               dupSummary.c_str());
        }
    }
    // Hotkey map panel (Area 4.5): lists assigned hotkeys, detects conflicts,
    // and provides a per-row Test hotkey button.
    if (ImGui::CollapsingHeader("Hotkey map")) {
        std::unordered_map<int, int> keyCounts;
        for (const auto& c : app.cheats) if (c.hotkey) ++keyCounts[c.hotkey];
        bool anyHk = false;
        for (size_t hi = 0; hi < app.cheats.size(); ++hi) {
            auto& c = app.cheats[hi];
            if (!c.hotkey) continue;
            anyHk = true;
            ImGui::PushID((int)(80000 + hi));
            const bool dup = keyCounts[c.hotkey] > 1;
            if (dup)
                ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1.0f), "[CONFLICT] %s -> %s",
                                   hx::hk_name(c.hotkey).c_str(), c.label);
            else
                ImGui::Text("%s -> %s", hx::hk_name(c.hotkey).c_str(), c.label);
            ImGui::SameLine();
            if (ImGui::SmallButton("Test hotkey")) {
                if (c.mode == 1 && hx::is_value_cheat(c)) set_cheat_value(app, c);
                else c.freeze = !c.freeze;
                app.toast(std::string("hotkey fired: ") + c.label);
            }
            ImGui::PopID();
        }
        if (!anyHk) ImGui::TextDisabled("(no hotkeys assigned yet - pick a Key in the table below)");
    }

    // Search / filter / category / multi-select / Undo bar (Area 4.1).
    const ImGuiIO& io = ImGui::GetIO();
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) && io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z, false))
        trainer_pop_undo(app);
    ImGui::SetNextItemWidth(200);
    ImGui::InputTextWithHint("##trsearch", "filter by name or address...", app.trainerSearch, sizeof(app.trainerSearch));
    ImGui::SameLine();
    ImGui::Checkbox("Group by [Category]", &app.trainerGroupByCategory);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Group rows whose Name starts with [Category] (e.g. [Ammo] Infinite).");
    ImGui::SameLine();
    const bool undoEmpty = app.trainerUndo.empty();
    if (undoEmpty) ImGui::BeginDisabled();
    if (ImGui::SmallButton("Undo")) trainer_pop_undo(app);
    if (undoEmpty) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("Undo last row edit/delete (Ctrl+Z).");
    if (!app.trainerSelected.empty()) {
        ImGui::SameLine();
        if (ImGui::SmallButton(("Delete selected (" + std::to_string(app.trainerSelected.size()) + ")").c_str())) {
            ImGui::OpenPopup("Delete Selected Cheats?");
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Clear selection")) {
            app.trainerSelected.clear();
            app.trainerLastSelected = -1;
        }
    }
    if (ImGui::BeginPopupModal("Delete Selected Cheats?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1.0f), "Delete %zu selected cheat(s)?", app.trainerSelected.size());
        ImGui::TextWrapped("Active code cheats will be disabled first; if disabling fails, those entries are kept.");
        ImGui::Separator();
        if (ImGui::Button("Delete", ImVec2(110, 0))) {
            trainer_push_undo(app);
            std::vector<size_t> del(app.trainerSelected.begin(), app.trainerSelected.end());
            std::sort(del.rbegin(), del.rend());
            for (size_t idx : del) {
                if (idx >= app.cheats.size()) continue;
                std::string error;
                if (hx::code_cheat_owns_memory(app.cheats[idx]) && !hx::apply_patch_cheat(app.target, app.cheats[idx], false, &error))
                    app.addlog("remove refused: " + error);
                else
                    app.cheats.erase(app.cheats.begin() + (ptrdiff_t)idx);
            }
            app.trainerSelected.clear();
            app.hotkeysDirty = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(110, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // Build display order (filter + optional display-only sort/grouping).
    std::vector<size_t> order;
    order.reserve(app.cheats.size());
    std::string searchLow = app.trainerSearch;
    for (char& ch : searchLow) ch = (char)tolower((unsigned char)ch);
    for (size_t i = 0; i < app.cheats.size(); ++i) {
        if (healthFilter != 0 && i < app.healthReports.size()) {
            const hx::CheatHealth h = app.healthReports[i].health;
            if (healthFilter == 1 && h != hx::CheatHealth::Healthy) continue;
            if (healthFilter == 2 && h != hx::CheatHealth::Changed && h != hx::CheatHealth::Broken) continue;
        }
        if (!searchLow.empty()) {
            std::string nm = app.cheats[i].label;
            for (char& ch : nm) ch = (char)tolower((unsigned char)ch);
            char abuf[24];
            snprintf(abuf, sizeof(abuf), "%llx", (unsigned long long)app.cheats[i].addr);
            if (nm.find(searchLow) == std::string::npos && std::string(abuf).find(searchLow) == std::string::npos)
                continue;
        }
        order.push_back(i);
    }
    if (app.trainerGroupByCategory) {
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            return cheat_category(app.cheats[a]) < cheat_category(app.cheats[b]);
        });
    } else if (app.trainerSortCol >= 0) {
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            int cmp = 0;
            if (app.trainerSortCol == 0) {
                int ha = a < app.healthReports.size() ? (int)app.healthReports[a].health : 4;
                int hb = b < app.healthReports.size() ? (int)app.healthReports[b].health : 4;
                cmp = ha - hb;
            } else if (app.trainerSortCol == 1) {
                cmp = _stricmp(app.cheats[a].label, app.cheats[b].label);
            } else if (app.trainerSortCol == 2) {
                cmp = app.cheats[a].addr < app.cheats[b].addr ? -1 : (app.cheats[a].addr > app.cheats[b].addr ? 1 : 0);
            } else if (app.trainerSortCol == 3) {
                cmp = app.cheats[a].kind != app.cheats[b].kind ? (app.cheats[a].kind - app.cheats[b].kind)
                                                               : (app.cheats[a].type - app.cheats[b].type);
            }
            return app.trainerSortAsc ? (cmp < 0) : (cmp > 0);
        });
    }

    const char* types[] = { "int8", "int16", "int32", "int64", "float", "double" };
    const char* hks[] = { "none", "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12", "Numpad1", "Numpad2", "Numpad3", "Numpad4", "Numpad5", "Numpad6", "Numpad7", "Numpad8", "Numpad9" };
    const char* modes[] = { "Toggle", "Set once" };
    int removeIdx = -1, dupIdx = -1, moveUpIdx = -1, moveDownIdx = -1;
    ImGui::BeginChild("trainerc", ImVec2(0, 0), true);
    if (ImGui::BeginTable("tr", 10, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders |
                                       ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY |
                                       ImGuiTableFlags_Resizable)) {
        ImGui::TableSetupColumn("Health", ImGuiTableColumnFlags_WidthFixed, 138);
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthFixed, 150);
        ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_WidthFixed, 115);
        ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 72);
        ImGui::TableSetupColumn("Current", ImGuiTableColumnFlags_WidthFixed, 75);
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthFixed, 75);
        ImGui::TableSetupColumn("Mode", ImGuiTableColumnFlags_WidthFixed, 80);
        ImGui::TableSetupColumn("Freeze", ImGuiTableColumnFlags_WidthFixed, 55);
        ImGui::TableSetupColumn("Key", ImGuiTableColumnFlags_WidthFixed, 68);
        ImGui::TableSetupColumn("Actions");
        ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
        const char* colHeaders[10] = {"Health", "Name", "Address", "Type", "Current", "Value", "Mode", "Freeze", "Key", "Actions"};
        for (int col = 0; col < 10; ++col) {
            ImGui::TableSetColumnIndex(col);
            if (col <= 3) {
                std::string hdr = colHeaders[col];
                if (app.trainerSortCol == col) hdr += app.trainerSortAsc ? " ^" : " v";
                if (ImGui::Selectable((hdr + "##sort" + std::to_string(col)).c_str(), false)) {
                    if (app.trainerSortCol == col) app.trainerSortAsc = !app.trainerSortAsc;
                    else { app.trainerSortCol = col; app.trainerSortAsc = true; }
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Click to sort by %s (display-only - export preserves original order).", colHeaders[col]);
            } else {
                ImGui::TableHeader(colHeaders[col]);
            }
        }
        for (size_t rowPos = 0; rowPos < order.size(); ++rowPos) {
            const size_t i = order[rowPos];
            Cheat& c = app.cheats[i];
            ImGui::TableNextRow();
            if (app.trainerSelected.count(i))
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(125, 92, 255, 48));
            ImGui::PushID((int)i);
            ImGui::TableSetColumnIndex(0);
            if (ImGui::Selectable("##rowsel", app.trainerSelected.count(i) != 0,
                                  ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap, ImVec2(0, 0))) {
                if (io.KeyShift && app.trainerLastSelected >= 0) {
                    int lo = (std::min)(app.trainerLastSelected, (int)rowPos);
                    int hi = (std::max)(app.trainerLastSelected, (int)rowPos);
                    for (int k = lo; k <= hi && k < (int)order.size(); ++k)
                        app.trainerSelected.insert(order[(size_t)k]);
                } else if (io.KeyCtrl) {
                    if (app.trainerSelected.count(i)) app.trainerSelected.erase(i);
                    else app.trainerSelected.insert(i);
                } else {
                    const bool wasOnlySelected = (app.trainerSelected.size() == 1 && app.trainerSelected.count(i) != 0);
                    app.trainerSelected.clear();
                    if (!wasOnlySelected) app.trainerSelected.insert(i);
                }
                app.trainerLastSelected = (int)rowPos;
            }
            if (ImGui::BeginPopupContextItem("trrowctx")) {
                if (ImGui::MenuItem("Duplicate")) dupIdx = (int)i;
                if (ImGui::MenuItem("Copy row")) {
                    char rbuf[256];
                    snprintf(rbuf, sizeof(rbuf), "%s\t0x%llX\t%s\t%s", c.label,
                             (unsigned long long)c.addr, types[std::clamp(c.type, 0, 5)], c.value);
                    ImGui::SetClipboardText(rbuf);
                    app.toast("row copied");
                }
                if (ImGui::MenuItem("Disable")) c.freeze = false;
                if (attached && ImGui::MenuItem("Validate")) health_validate_one(app, i);
                if (attached && c.kind == 1 && ImGui::MenuItem("Record version (AOB + bytes)"))
                    health_record_version(app, i);
                if (c.hotkey && ImGui::MenuItem("Clear hotkey")) { c.hotkey = 0; app.hotkeysDirty = true; }
                ImGui::Separator();
                if (i > 0 && ImGui::MenuItem("Move up")) moveUpIdx = (int)i;
                if (i + 1 < app.cheats.size() && ImGui::MenuItem("Move down")) moveDownIdx = (int)i;
                if (ImGui::MenuItem("Delete")) removeIdx = (int)i;
                ImGui::EndPopup();
            }
            ImGui::SameLine(0.0f, 0.0f);
            health_row_controls(app, i);
            ImGui::TableSetColumnIndex(1);
            ImGui::SetNextItemWidth(-1);
            ImGui::InputText("##n", c.label, sizeof(c.label));
            ImGui::TableSetColumnIndex(2);
            char ab[20];
            uintptr_t valueAddr = c.kind == 3 ? (attached ? c.rtAddr : 0) : c.addr;
            snprintf(ab, sizeof(ab), "%llX", (unsigned long long)(c.kind == 1 ? c.rtAddr : valueAddr));
            if (c.kind == 1) {
                ImGui::TextUnformatted(c.rtApplied ? ab : "AOB");
            } else if (c.kind == 2) {
                ImGui::TextDisabled("script");
            } else if (c.kind == 5) {
                ImGui::TextColored(ImVec4(0.62f, 0.72f, 1.0f, 1), "Lua script");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Runs a Lua enable chunk when switched on and a disable chunk when\n"
                                      "switched off, through the injected runtime (Studio and standalone trainers).");
            } else if (c.kind == 4) {
                ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.3f, 1),
                                   c.advanced ? "raw detour" : "raw (unacknowledged)");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Unproven author code injected at an AOB-resolved site.\n"
                                      "Not certified. Enable requires the acknowledgement in the 'i' popup.");
            } else if (c.kind == 3 && !valueAddr) {
                ImGui::TextColored(ImVec4(1, 0.55f, 0.3f, 1), "unresolved");
            } else {
                bool openEdit = false;
                if (ImGui::Selectable(ab, false, ImGuiSelectableFlags_AllowDoubleClick)) {
                    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && c.kind == 0) {
                        snprintf(app.trainerAddrEdit, sizeof(app.trainerAddrEdit), "%llX",
                                 (unsigned long long)c.addr);
                        openEdit = true;
                    } else {
                        snprintf(app.hexAddr, sizeof(app.hexAddr), "%s", ab);
                        snprintf(app.disasmAddr, sizeof(app.disasmAddr), "%s", ab);
                        app.pendingTab = "Hex";
                    }
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Click: browse in Hex. Double-click or right-click: edit address.");
                if (ImGui::BeginPopupContextItem("addrctx")) {
                    if (ImGui::MenuItem("Edit address...", nullptr, false, c.kind == 0)) {
                        snprintf(app.trainerAddrEdit, sizeof(app.trainerAddrEdit), "%llX",
                                 (unsigned long long)c.addr);
                        openEdit = true;
                    }
                    if (ImGui::MenuItem("Browse in Hex")) {
                        snprintf(app.hexAddr, sizeof(app.hexAddr), "%s", ab);
                        snprintf(app.disasmAddr, sizeof(app.disasmAddr), "%s", ab);
                        app.pendingTab = "Hex";
                    }
                    ImGui::EndPopup();
                }
                if (openEdit) ImGui::OpenPopup("edit_addr");
                if (ImGui::BeginPopup("edit_addr")) {
                    ImGui::TextUnformatted("Edit cheat address (hex)");
                    ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1.0f),
                                       "Caution: manual addresses are not verified by the scanner and do not survive restart.");
                    ImGui::SetNextItemWidth(160);
                    bool enter = ImGui::InputText("##editaddr", app.trainerAddrEdit,
                                                  sizeof(app.trainerAddrEdit),
                                                  ImGuiInputTextFlags_EnterReturnsTrue |
                                                  ImGuiInputTextFlags_CharsHexadecimal);
                    if (ImGui::Button("Apply anyway") || enter) {
                        uint64_t parsed = 0;
                        if (parse_hex_uint(app.trainerAddrEdit, parsed) && parsed) {
                            trainer_push_undo(app);
                            if (c.freeze && hx::is_value_cheat(c)) c.freeze = false;
                            c.addr = (uintptr_t)parsed;
                            app.hotkeysDirty = true;
                            app.addlog("cheat address updated manually @ 0x" + std::string(app.trainerAddrEdit));
                            ImGui::CloseCurrentPopup();
                        } else {
                            ImGui::TextColored(ImVec4(1, 0.55f, 0.3f, 1), "enter a nonzero hex address");
                        }
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
                    ImGui::EndPopup();
                }
            }
            if (c.kind == 3 && ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", hx::format_pointer_chain(c.pointer).c_str());
            ImGui::TableSetColumnIndex(3);
            if (c.kind == 2) {
                ImGui::TextColored(ImVec4(0.72f, 0.55f, 1.0f, 1), "script");
            } else if (c.kind == 5) {
                ImGui::TextColored(ImVec4(0.62f, 0.72f, 1.0f, 1), "lua");
            } else if (c.kind == 1) {
                ImGui::TextColored(ImVec4(0.3f, 0.66f, 1.0f, 1), "patch");
            } else {
                ImGui::SetNextItemWidth(-1);
                ImGui::Combo("##t", &c.type, types, 6);
            }
            ImGui::TableSetColumnIndex(4);
            if (hx::is_code_cheat(c))
                ImGui::TextColored(c.rtRecoveryPending ? ImVec4(1, 0.71f, 0.33f, 1) :
                                   c.rtApplied ? ImVec4(0.24f, 0.86f, 0.52f, 1) : ImVec4(0.6f, 0.6f, 0.65f, 1),
                                   c.rtRecoveryPending ? "undo pending" : c.rtApplied ? "ON" : "off");
            else if (c.kind == 5)
                ImGui::TextColored(c.rtLuaPending ? ImVec4(1, 0.71f, 0.33f, 1) :
                                   c.rtLuaOn ? ImVec4(0.24f, 0.86f, 0.52f, 1) : ImVec4(0.6f, 0.6f, 0.65f, 1),
                                   c.rtLuaPending ? "running" : c.rtLuaOn ? "ON" : "off");
            else
                ImGui::TextUnformatted(attached && valueAddr ? fmtValueAt(app.target, valueAddr, scanTypeOf(c.type)).c_str() : "??");
            if (!c.rtError.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", c.rtError.c_str());
            ImGui::TableSetColumnIndex(5);
            ImGui::SetNextItemWidth(-1);
            if (c.kind == 2) ImGui::TextDisabled("script");
            else if (c.kind == 5 && c.uiControl == 0 && c.paramName[0] == '\0') ImGui::TextDisabled("lua");
            else if (c.kind == 4 && !cheat_declares_dynamic_var(c)) ImGui::TextDisabled("author code");
            else ImGui::InputTextWithHint(c.kind == 1 ? "##noplen" : "##v",
                                          c.kind == 1 ? "bytes" : (c.kind == 5 ? "default param" : "live / value"),
                                          c.value, sizeof(c.value));
            ImGui::TableSetColumnIndex(6);
            if (hx::is_code_cheat(c) || c.kind == 5) {
                ImGui::TextDisabled("toggle");
            } else {
                ImGui::SetNextItemWidth(-1);
                ImGui::Combo("##m", &c.mode, modes, 2);
            }
            ImGui::TableSetColumnIndex(7);
            const bool setOnceDisabled = (c.mode == 1 && hx::is_value_cheat(c));
            if (setOnceDisabled) ImGui::BeginDisabled();
            // An unacknowledged raw detour cannot be switched on at all: the
            // checkbox is disabled rather than being allowed ON for a frame and
            // then reverted, so the gate cannot be mistaken for success.
            const bool ackRequired = hx::cheat_requires_acknowledgement(c);
            if (ackRequired) ImGui::BeginDisabled();
            const bool luaNeedsRuntime = c.kind == 5 && !app.rt.connected();
            if (luaNeedsRuntime) ImGui::BeginDisabled();
            if (c.rtRecoveryPending && hx::is_code_cheat(c)) {
                if (ImGui::SmallButton("Retry")) hx::apply_patch_cheat(app.target, c, false, &c.rtError);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Retry exact byte undo. Published caves remain retained until target exit.");
            } else if (ImGui::Checkbox("##f", &c.freeze) && c.freeze && hx::is_value_cheat(c)) {
                auto is_blank = [](const char* s) {
                    while (*s) { if (!std::isspace((unsigned char)*s)) return false; ++s; }
                    return true;
                };
                if (is_blank(c.value)) {
                    std::string live = (attached && valueAddr)
                        ? fmtValueAt(app.target, valueAddr, scanTypeOf(c.type)) : std::string();
                    if (!live.empty() && live != "??") {
                        copy_ui_text(c.value, live);
                        app.addlog("freeze: captured live value (" + live + ") for '" + std::string(c.label) + "'");
                    } else {
                        c.freeze = false;
                        app.addlog("freeze refused: enter a value first for '" + std::string(c.label) + "'");
                        app.toast("enter a value before freezing");
                    }
                }
            }
            if (ackRequired) {
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Tick the acknowledgement in this row's 'i' popup before enabling a raw detour.");
            }
            if (luaNeedsRuntime) {
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Connect to the injected runtime first; a Lua cheat runs through it.");
            }
            if (setOnceDisabled) ImGui::EndDisabled();
            ImGui::TableSetColumnIndex(8);
            int hi = hk_index(c.hotkey);
            int hmod = hx::hk_mods_index(hx::hk_mods_of(c.hotkey));
            ImGui::SetNextItemWidth(-1);
            if (ImGui::Combo("##h", &hi, hks, 22)) {
                c.hotkey = hx::hk_pack(hx::hk_mods_value(hmod), hk_vk(hi));
                app.hotkeysDirty = true;
            }
            // Modifier for the hotkey (Ctrl/Alt/Shift combinations).
            static const char* modLabels[] = { "no mod", "Ctrl", "Alt", "Shift",
                                               "Ctrl+Alt", "Ctrl+Shift", "Alt+Shift", "Ctrl+Alt+Shift" };
            ImGui::SetNextItemWidth(-1);
            if (ImGui::Combo("##hm", &hmod, modLabels, 8)) {
                c.hotkey = hx::hk_pack(hx::hk_mods_value(hmod), hk_vk(hi));
                app.hotkeysDirty = true;
            }
            if (c.hotkey && ImGui::IsItemHovered())
                ImGui::SetTooltip("Bound as: %s", hx::hk_name(c.hotkey).c_str());
            ImGui::TableSetColumnIndex(9);
            if (hx::is_value_cheat(c)) {
                if (ImGui::SmallButton("Set")) set_cheat_value(app, c);
                ImGui::SameLine();
                if (ImGui::SmallButton("Stick?")) {
                    // Writes the user's own Value once (the same write Set does),
                    // waits, and reads back. If the game replaces it, the value is
                    // restored and the log says to use a code patch instead.
                    auto result = hx::test_value_stick(app.target, c, 80);
                    app.addlog(std::string("stick test for '") + c.label + "': " +
                               hx::stick_verdict_name(result.verdict) +
                               (result.detail.empty() ? "" : " - " + result.detail));
                    if (!result.advice.empty()) app.addlog("  " + result.advice);
                    app.toast(std::string("stick test: ") + hx::stick_verdict_name(result.verdict));
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Writes your Value once and reads it back after a moment.\n"
                                      "If the target restores its own number, freezing will not work -\n"
                                      "use Find Writes and a code patch instead.");
                ImGui::SameLine();
            }
            // Kind 4 dynamic value: apply the typed number to the script's variable.
            // Shown as soon as the script declares alloc(NAME,SIZE); enabled once the
            // detour is applied (that is when the variable address exists).
            if (c.kind == 4 && cheat_declares_dynamic_var(c)) {
                if (!c.rtApplied) ImGui::BeginDisabled();
                if (ImGui::SmallButton("Apply##dyn")) {
                    int32_t typed = 0;
                    std::string perr;
                    if (!c.rtApplied) {
                        app.addlog("apply: enable the detour first so its variable exists");
                    } else if (c.rtVars.empty()) {
                        app.addlog("apply: this detour has no allocated variable yet; re-enable it");
                    } else if (!hx::parse_typed_value(hx::ScanType::I32, c.value, &typed, &perr)) {
                        app.addlog("apply refused: '" + std::string(c.value) + "' is not a 32-bit number");
                    } else if (!app.target.write(c.rtVars[0].addr, &typed, sizeof(typed))) {
                        app.addlog("apply failed: could not write the variable in the target");
                    } else {
                        app.addlog(std::string("set '") + c.label + "' = " + c.value +
                                   " (variable " + c.rtVars[0].name + ")");
                    }
                }
                if (!c.rtApplied) ImGui::EndDisabled();
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip(c.rtApplied
                        ? "Write this number to the script's variable in the target."
                        : "Enable the detour (Freeze) first; the variable is allocated when it applies.");
                ImGui::SameLine();
            }
            // Note editor: "i" (filled if a note exists) opens a small popup.
            if (ImGui::SmallButton(c.note[0] ? "i*" : "i")) ImGui::OpenPopup("note");
            if (ImGui::IsItemHovered() && c.note[0]) ImGui::SetTooltip("%s", c.note);
            if (ImGui::BeginPopup("note")) {
                ImGui::TextDisabled("Tip shown in the trainer (e.g. the target caps this at 60):");
                ImGui::SetNextItemWidth(340);
                ImGui::InputText("##note", c.note, sizeof(c.note));
                ImGui::Separator();
                ImGui::TextDisabled("Exported Trainer UI control (ADR-054):");
                static const char* uiCtrls[] = { "Toggle (ON/OFF)", "Apply + Value", "Stepper (< val >)" };
                ImGui::SetNextItemWidth(160);
                ImGui::Combo("Control##uic", &c.uiControl, uiCtrls, 3);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(140);
                ImGui::InputTextWithHint("##pname", "Lua param (umf.param)", c.paramName, sizeof(c.paramName));
                if (c.uiControl == 2) {
                    ImGui::SetNextItemWidth(80); ImGui::InputFloat("Min", &c.paramMin, 0, 0, "%.3g");
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(80); ImGui::InputFloat("Max", &c.paramMax, 0, 0, "%.3g");
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(80); ImGui::InputFloat("Step", &c.paramStep, 0, 0, "%.3g");
                }
                ImGui::Separator();
                if (c.kind == 2) {
                    ImGui::TextDisabled("Auto-assembler script cheat (%zu chars).", c.script.size());
                    ImGui::TextDisabled("Re-applied from source each session, so it survives restarts.");
                    ImGui::Checkbox("Expert cave (allow non-leaf registers/calls)", &c.advanced);
                    if (ImGui::Button("Open in Auto Asm")) {
                        std::string_view name;
                        if (!ui_buffer_text(c.label, sizeof(c.label), name)) {
                            app.addlog("script open failed: unterminated cheat label");
                            app.toast("script open failed: invalid label");
                        } else if (import_aa_editor(app, c.script, name)) {
                            app.aaExpert = c.advanced;
                            app.pendingTab = "Auto Asm";
                            ImGui::CloseCurrentPopup();
                        } else {
                            app.toast("could not load script into Auto Asm (see Log)");
                        }
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Replace from Auto Asm")) {
                        std::string_view source;
                        std::string error;
                        if (!ui_buffer_text(app.aaCode, sizeof(app.aaCode), source) || !replace_cheat_source(c, source, &error))
                            app.addlog("script replace failed: " + (error.empty() ? "unterminated editor source" : error));
                        else {
                            app.addlog("script updated from Auto Asm: " + std::string(c.label));
                            app.toast("script updated from the Auto Asm tab");
                        }
                    }
                } else if (c.kind == 5) {
                    ImGui::TextDisabled("Lua script cheat: the ON chunk runs when you switch the cheat on;");
                    ImGui::TextDisabled("the OFF chunk runs when you switch it off. Runs in the injected runtime.");
                    static char luaOnBuf[hx::kMaxAsmSource];
                    static char luaOffBuf[hx::kMaxAsmSource];
                    snprintf(luaOnBuf, sizeof(luaOnBuf), "%s", c.script.c_str());
                    snprintf(luaOffBuf, sizeof(luaOffBuf), "%s", c.scriptOff.c_str());
                    ImGui::TextUnformatted("ENABLE (required):");
                    if (ImGui::InputTextMultiline("##luaon", luaOnBuf, sizeof(luaOnBuf), ImVec2(360, 80)))
                        c.script.assign(luaOnBuf);
                    ImGui::TextUnformatted("DISABLE (optional):");
                    if (ImGui::InputTextMultiline("##luaoff", luaOffBuf, sizeof(luaOffBuf), ImVec2(360, 60)))
                        c.scriptOff.assign(luaOffBuf);
                    if (c.script.empty())
                        ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1),
                                           "An enable chunk is required before this cheat can be enabled.");
                    ImGui::TextDisabled("Tip: use umf.on_frame(...) in ENABLE and umf.off_frame(id) in DISABLE.");
                } else if (c.kind == 4) {
                    // Raw detour: author code + AOB location + acknowledgement.
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.55f, 0.3f, 1));
                    ImGui::TextWrapped("Unproven / author's responsibility. This injects your own logic "
                                       "at a pattern-resolved site. It cannot be mathematically certified; "
                                       "a mistake can corrupt the target.");
                    ImGui::PopStyleColor();
                    ImGui::SetNextItemWidth(340);
                    ImGui::InputTextWithHint("##raob", "location pattern, e.g. 89 41 20 48 8B 7C 24 40",
                                             c.aob, sizeof(c.aob));
                    ImGui::SetNextItemWidth(340);
                    ImGui::InputTextWithHint("##rmod", "module to scan (empty = whole process)", c.module,
                                             sizeof(c.module));
                    static char rawBuf[hx::kMaxAsmSource];
                    snprintf(rawBuf, sizeof(rawBuf), "%s", c.script.c_str());
                    if (ImGui::InputTextMultiline("##rcode2", rawBuf, sizeof(rawBuf), ImVec2(340, 60))) {
                        c.script.assign(rawBuf);
                    }
                    ImGui::TextDisabled("Your code replaces the instruction(s) at the match, then jumps back.");
                    bool ack = c.advanced;
                    if (ImGui::Checkbox("I understand this injects custom logic and cannot be certified", &ack))
                        c.advanced = ack;
                    if (!c.advanced)
                        ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1),
                                           "Enable is refused until this box is ticked.");
                } else if (c.kind == 1) {
                    ImGui::TextDisabled("Code SIGNATURE - hex bytes + ?? wildcards, not an address.");
                    ImGui::SetNextItemWidth(340);
                    ImGui::InputText("##aob", c.aob, sizeof(c.aob));
                    if (ImGui::Button("Record version (AOB + bytes)")) health_record_version(app, i);
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Saves a #VERSION block with the module TimeDateStamp and the matched bytes\n"
                                          "so a future game build change is detected.");
                    if (c.version.present)
                        ImGui::TextDisabled("recorded %s, stamp %08X, bytes %s", c.version.tag.c_str(),
                                            (unsigned)c.version.moduleTimeDateStamp,
                                            hx::format_aob_bytes(c.version.bytesAtMatch).c_str());
                    ImGui::TextDisabled("NOPs %s byte(s) at the match. Get this from Find Writes -> 'Make AOB'.", c.value);
                    ImGui::TextDisabled("Restart-proof: the pattern is re-found each session, then NOP'd.");
                    ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1),
                                       "Must match exactly once in executable memory, or it is refused.");
                } else {
                    if (c.kind == 3) {
                        ImGui::TextWrapped("Pointer path: %s", hx::format_pointer_chain(c.pointer).c_str());
                        ImGui::TextDisabled("Each arrow dereferences first, then adds its signed offset.");
                        ImGui::TextDisabled("A broken path pauses writes; no old address is reused.");
                        if (ImGui::SmallButton("Copy path"))
                            ImGui::SetClipboardText(hx::format_pointer_chain(c.pointer).c_str());
                        if (!c.rtError.empty()) ImGui::TextWrapped("%s", c.rtError.c_str());
                    }
                    const char* fz[] = { "Locked (exact)", "No less than (floor)", "No more than (cap)" };
                    ImGui::SetNextItemWidth(340);
                    ImGui::Combo("freeze mode", &c.freezeMode, fz, 3);
                    ImGui::TextDisabled("Floor keeps HP/ammo from dropping below Value but lets it rise.");
                }
                ImGui::EndPopup();
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("X")) removeIdx = (int)i;
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();
    if (dupIdx >= 0 && (size_t)dupIdx < app.cheats.size()) {
        trainer_push_undo(app);
        std::vector<Cheat> one{app.cheats[(size_t)dupIdx]};
        one[0].freeze = false;
        hx::reset_code_cheat_state(one);
        Cheat copy = std::move(one[0]);
        copy.rtLuaOn = false;
        copy.rtLuaPending = false;
        copy.rtError.clear();
        std::string nm = std::string(copy.label) + " copy";
        snprintf(copy.label, sizeof(copy.label), "%s", nm.c_str());
        app.cheats.insert(app.cheats.begin() + dupIdx + 1, std::move(copy));
        app.hotkeysDirty = true;
    }
    if (moveUpIdx > 0 && (size_t)moveUpIdx < app.cheats.size()) {
        trainer_push_undo(app);
        std::swap(app.cheats[(size_t)moveUpIdx], app.cheats[(size_t)(moveUpIdx - 1)]);
        app.hotkeysDirty = true;
    }
    if (moveDownIdx >= 0 && (size_t)moveDownIdx + 1 < app.cheats.size()) {
        trainer_push_undo(app);
        std::swap(app.cheats[(size_t)moveDownIdx], app.cheats[(size_t)(moveDownIdx + 1)]);
        app.hotkeysDirty = true;
    }
    if (removeIdx >= 0 && (size_t)removeIdx < app.cheats.size()) {
        auto& c = app.cheats[removeIdx];
        std::string error;
        if (hx::code_cheat_owns_memory(c) && !hx::apply_patch_cheat(app.target, c, false, &error))
            app.addlog("remove refused: " + error);
        else {
            trainer_push_undo(app);
            app.cheats.erase(app.cheats.begin() + removeIdx);
            app.trainerSelected.clear();
            app.hotkeysDirty = true;
        }
    }
}
