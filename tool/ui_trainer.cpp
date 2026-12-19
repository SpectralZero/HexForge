// ui_trainer.cpp — Trainer tab, trainer document/import/export actions, hotkey
// mapping helpers, and the CT tree editor (moved verbatim out of app.cpp).
#include "ui_trainer.hpp"
#include "app_patch.hpp"
#include "app_state.hpp"
#include "app_utils.hpp"
#include "brand.hpp"
#include "recipe.hpp"
#include "ui_tabs.hpp"

#include "imgui.h"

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

using hx::Cheat;
static int hk_index(int vk) { return hx::hk_key_index(hx::hk_vk_of(vk)); }
static int hk_vk(int index) { return hx::hk_key_vk(index); }

// Build a shareable trainer document from the current table.
bool trainer_doc(const App& app, hx::TrainerDoc& out, std::string* error) {
    std::string_view title, github, discord, author, version;
    if (!ui_buffer_text(app.trainerTitle, sizeof(app.trainerTitle), title) ||
        !ui_buffer_text(app.trainerGithub, sizeof(app.trainerGithub), github) ||
        !ui_buffer_text(app.trainerDiscord, sizeof(app.trainerDiscord), discord) ||
        !ui_buffer_text(app.trainerAuthor, sizeof(app.trainerAuthor), author) ||
        !ui_buffer_text(app.trainerVersion, sizeof(app.trainerVersion), version))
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
        !fits_ui_text(doc.version, sizeof(app.trainerVersion)))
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
    if (load_trainer_text(app, text))
        trainer_feedback(app, "loaded " + w2u(full) + " (" + std::to_string(app.cheats.size()) + " cheats)", false);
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

// ── Trainer Wizard: a guided front-end over the scanner ──────────────────────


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

    size_t added = 0, unresolved = 0;
    for (const auto& ct : result.cheats) {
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
        c.addr = address;
        snprintf(c.label, sizeof(c.label), "%s", ct.description.substr(0, 63).c_str());
        app.cheats.push_back(std::move(c));
        ++added;
    }
    for (const auto& note : result.notes) app.addlog("CT: " + note);
    app.ctLastImport = result;
    app.hotkeysDirty = true;
    std::string summary = "CT import: " + std::to_string(added) + " added";
    if (unresolved) summary += ", " + std::to_string(unresolved) + " awaiting their module";
    if (result.skippedPointer || result.skippedScript || result.skippedOther)
        summary += ", " + std::to_string(result.skippedPointer + result.skippedScript + result.skippedOther) +
                   " skipped (see Log)";
    app.addlog(summary);
    app.toast(summary);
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

void draw_trainer_tab(App& app) {
    bool attached = app.target.attached();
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
        ImGui::SetTooltip("Import value cheats from an external .CT table.\n"
                          "Fixed-address and module-relative entries are added;\n"
                          "pointer chains and scripts are reported, not converted.");
    draw_ct_tree(app);

    if (ImGui::Button("Add blank")) { app.cheats.push_back(Cheat{}); app.hotkeysDirty = true; }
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
    if (ImGui::Button("Export Trainer (.exe)")) export_trainer(app);
    ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Fast path: writes next to this tool.");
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
            const std::wstring chosen = widen(picked);
            export_trainer(app, &chosen);
        }
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Pick a destination folder and file name.");
    ImGui::SameLine();
    const char* tgt = !app.attachedName.empty() ? app.attachedName.c_str()
                      : (app.selectedName.empty() ? "(attach a target)" : app.selectedName.c_str());
    ImGui::TextDisabled("target: %s", tgt);
    ImGui::TextDisabled("Theme: %s (change it in Settings before exporting)", hx::theme_of(app.theme).name);

    // Branding that gets baked into the exported trainer.
    ImGui::SetNextItemWidth(150); ImGui::InputTextWithHint("##gh", "GitHub URL", app.trainerGithub, sizeof(app.trainerGithub));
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
        for (const auto& c : app.cheats) if (c.kind == 0) ++absValueCount;
        if (absValueCount > 0) {
            ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1.0f),
                               "Note: %zu absolute-address value cheat(s) will not survive a game restart - use pointer or AOB cheats for exported trainers.",
                               absValueCount);
        }
    }
    const char* types[] = { "int8", "int16", "int32", "int64", "float", "double" };
    const char* hks[] = { "none", "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12", "Numpad1", "Numpad2", "Numpad3", "Numpad4", "Numpad5", "Numpad6", "Numpad7", "Numpad8", "Numpad9" };
    const char* modes[] = { "Toggle", "Set once" };
    int removeIdx = -1;
    ImGui::BeginChild("trainerc", ImVec2(0, 0), true);
    if (ImGui::BeginTable("tr", 10, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders |
                                       ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY |
                                       ImGuiTableFlags_Resizable)) {
        ImGui::TableSetupColumn("Health", ImGuiTableColumnFlags_WidthFixed, 118);
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthFixed, 130);
        ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_WidthFixed, 110);
        ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 70);
        ImGui::TableSetupColumn("Current", ImGuiTableColumnFlags_WidthFixed, 75);
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthFixed, 75);
        ImGui::TableSetupColumn("Mode", ImGuiTableColumnFlags_WidthFixed, 80);
        ImGui::TableSetupColumn("Freeze", ImGuiTableColumnFlags_WidthFixed, 55);
        ImGui::TableSetupColumn("Key", ImGuiTableColumnFlags_WidthFixed, 65);
        ImGui::TableSetupColumn("");
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < app.cheats.size(); ++i) {
            if (healthFilter != 0 && i < app.healthReports.size()) {
                const hx::CheatHealth h = app.healthReports[i].health;
                if (healthFilter == 1 && h != hx::CheatHealth::Healthy) continue;
                if (healthFilter == 2 && h != hx::CheatHealth::Changed && h != hx::CheatHealth::Broken) continue;
            }
            Cheat& c = app.cheats[i];
            ImGui::TableNextRow();
            ImGui::PushID((int)i);
            ImGui::TableSetColumnIndex(0);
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
                    ImGui::SetNextItemWidth(160);
                    bool enter = ImGui::InputText("##editaddr", app.trainerAddrEdit,
                                                  sizeof(app.trainerAddrEdit),
                                                  ImGuiInputTextFlags_EnterReturnsTrue |
                                                  ImGuiInputTextFlags_CharsHexadecimal);
                    if (ImGui::Button("Apply") || enter) {
                        uint64_t parsed = 0;
                        if (parse_hex_uint(app.trainerAddrEdit, parsed) && parsed) {
                            if (c.freeze && hx::is_value_cheat(c)) c.freeze = false;
                            c.addr = (uintptr_t)parsed;
                            app.hotkeysDirty = true;
                            app.addlog("cheat address updated @ " + std::string(app.trainerAddrEdit));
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
            else if (c.kind == 5) ImGui::TextDisabled("lua");
            else if (c.kind == 4 && !cheat_declares_dynamic_var(c)) ImGui::TextDisabled("author code");
            else ImGui::InputText(c.kind == 1 ? "##noplen" : "##v", c.value, sizeof(c.value));
            ImGui::TableSetColumnIndex(6);
            if (hx::is_code_cheat(c) || c.kind == 5) {
                ImGui::TextDisabled("toggle");
            } else {
                ImGui::SetNextItemWidth(-1);
                ImGui::Combo("##m", &c.mode, modes, 2);
            }
            ImGui::TableSetColumnIndex(7);
            if (c.mode == 1 && hx::is_value_cheat(c)) ImGui::BeginDisabled();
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
            } else ImGui::Checkbox("##f", &c.freeze);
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
            if (c.mode == 1 && hx::is_value_cheat(c)) ImGui::EndDisabled();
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
                if (c.kind == 2) {
                    ImGui::TextDisabled("Auto-assembler script cheat (%zu chars).", c.script.size());
                    ImGui::TextDisabled("Re-applied from source each session, so it survives restarts.");
                    if (ImGui::Button("Open in Auto Asm")) {
                        std::string_view name;
                        if (!ui_buffer_text(c.label, sizeof(c.label), name)) app.addlog("script open failed: unterminated cheat label");
                        else if (import_aa_editor(app, c.script, name)) app.pendingTab = "Auto Asm";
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
    if (removeIdx >= 0 && (size_t)removeIdx < app.cheats.size()) {
        auto& c = app.cheats[removeIdx];
        std::string error;
        if (hx::code_cheat_owns_memory(c) && !hx::apply_patch_cheat(app.target, c, false, &error))
            app.addlog("remove refused: " + error);
        else { app.cheats.erase(app.cheats.begin() + removeIdx); app.hotkeysDirty = true; }
    }
}
