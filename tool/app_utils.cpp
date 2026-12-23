// app_utils.cpp — shared helpers moved out of app.cpp (bodies unchanged).
#include "app_utils.hpp"
#include "app_state.hpp"
#include "imgui.h"

#include <Zydis/Zydis.h>
#include <commdlg.h>
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

extern HWND g_hwnd;

using hx::Cheat;

std::wstring exe_dir() {
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    std::wstring s(p);
    size_t slash = s.find_last_of(L"\\/");
    if (slash != std::wstring::npos) s.resize(slash + 1);
    return s;
}

std::string w2u(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)tolower(c); });
    return s;
}

std::wstring u2w(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

bool input_error(std::string* error, const std::string& message) {
    if (error) *error = message;
    return false;
}

std::string_view trim_input(std::string_view s) {
    while (!s.empty() && isspace((unsigned char)s.front())) s.remove_prefix(1);
    while (!s.empty() && isspace((unsigned char)s.back())) s.remove_suffix(1);
    return s;
}

bool text_equal_ci(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
    return true;
}

bool decode_utf8(std::string_view text, std::wstring& out) {
    if (text.empty() || text.size() > INT_MAX || text.find('\0') != std::string_view::npos) return false;
    int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), (int)text.size(), nullptr, 0);
    if (!count) return false;
    std::wstring staged((size_t)count, 0);
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), (int)text.size(), staged.data(), count) != count) return false;
    out.swap(staged);
    return true;
}

bool process_name_equal(std::string_view a, std::string_view b) {
    std::wstring wa, wb;
    return decode_utf8(a, wa) && decode_utf8(b, wb) &&
           CompareStringOrdinal(wa.data(), (int)wa.size(), wb.data(), (int)wb.size(), TRUE) == CSTR_EQUAL;
}

bool fits_ui_text(std::string_view text, size_t capacity) {
    return text.size() < capacity && text.find('\0') == std::string_view::npos;
}

bool ui_buffer_text(const char* buffer, size_t capacity, std::string_view& out) {
    const char* end = (const char*)memchr(buffer, 0, capacity);
    if (!end) return false;
    out = std::string_view(buffer, (size_t)(end - buffer));
    return true;
}

bool checked_span(uintptr_t base, size_t offset, size_t extent, uintptr_t& out) {
    if (!base || !extent || offset > UINTPTR_MAX - base) return false;
    uintptr_t address = base + offset;
    if (extent > UINTPTR_MAX - address) return false;
    out = address;
    return true;
}

bool parse_hex_uint(std::string_view text, uint64_t& out) {
    text = trim_input(text);
    if (text.empty() || text.front() == '+' || text.front() == '-') return false;
    return hx::parse_uint64(text, 16, out);
}

std::string json_escape(const std::string& in) {
    std::string o;
    o.reserve(in.size() + 8);
    for (char c : in) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default:
                if ((unsigned char)c < 0x20) { char b[8]; snprintf(b, 8, "\\u%04x", c); o += b; }
                else o += c;
        }
    }
    return o;
}

hx::ScanType scanTypeOf(int i) { return hx::scan_type_of(i); }

std::string fmtValueAt(hx::Target& t, uintptr_t addr, hx::ScanType ty) {
    return hx::fmt_value_at(t, addr, ty);
}

void cancel_scalar_edit(App& app) {
    app.editAddr = 0;
    app.editPid = 0;
    app.editBuf[0] = 0;
    app.wantEditPopup = false;
}

static bool valid_scan_type(hx::ScanType type) {
    switch (type) {
        case hx::ScanType::I8: case hx::ScanType::I16: case hx::ScanType::I32:
        case hx::ScanType::I64: case hx::ScanType::F32: case hx::ScanType::F64: return true;
        default: return false;
    }
}

static std::string scalar_edit_text(const hx::Target& target, uintptr_t addr, hx::ScanType type) {
    uintptr_t at = 0;
    uint8_t bytes[8] = {};
    if (!valid_scan_type(type) || !checked_span(addr, 0, hx::type_size(type), at) ||
        !target.read(at, bytes, hx::type_size(type))) return "??";
    char text[64] = {};
    switch (type) {
        case hx::ScanType::I8: snprintf(text, sizeof(text), "%d", unpack_value<int8_t>(bytes)); break;
        case hx::ScanType::I16: snprintf(text, sizeof(text), "%d", unpack_value<int16_t>(bytes)); break;
        case hx::ScanType::I32: snprintf(text, sizeof(text), "%d", unpack_value<int32_t>(bytes)); break;
        case hx::ScanType::I64: snprintf(text, sizeof(text), "%lld", (long long)unpack_value<int64_t>(bytes)); break;
        case hx::ScanType::F32: snprintf(text, sizeof(text), "%.9g", unpack_value<float>(bytes)); break;
        case hx::ScanType::F64: snprintf(text, sizeof(text), "%.17g", unpack_value<double>(bytes)); break;
        default: return "??";
    }
    return text;
}

void open_scalar_edit(App& app, uintptr_t addr, hx::ScanType type) {
    uintptr_t at = 0;
    if (!valid_scan_type(type) || !checked_span(addr, 0, hx::type_size(type), at)) {
        app.addlog("value edit refused: invalid type or address span");
        return;
    }
    std::string text = scalar_edit_text(app.target, addr, type);
    if (!copy_ui_text(app.editBuf, text)) { app.addlog("value edit refused: text is too long"); return; }
    app.editAddr = addr;
    app.editType = type;
    app.editPid = app.target.pid();
    app.wantEditPopup = true;
}

bool writeTyped(App& app, uintptr_t addr, hx::ScanType ty, std::string_view text) {
    std::string error;
    bool ok = hx::write_typed(app.target, addr, ty, text, &error);
    char address[32];
    snprintf(address, sizeof(address), "%llX", (unsigned long long)addr);
    app.addlog(ok ? "wrote live " + std::string(address) + " = " + std::string(text)
                  : "value write failed @ " + std::string(address) + ": " + error);
    if (!ok) app.toast("value write failed - see Log");
    return ok;
}

bool write_scalar_edit(App& app) {
    uintptr_t at = 0;
    if (!app.target.attached() || app.editPid != app.target.pid() || !valid_scan_type(app.editType) ||
        !checked_span(app.editAddr, 0, hx::type_size(app.editType), at)) {
        app.addlog("value write failed: stale target, type, or address context");
        cancel_scalar_edit(app);
        return false;
    }
    if (!writeTyped(app, at, app.editType, app.editBuf)) return false;
    cancel_scalar_edit(app);
    return true;
}

bool write_scalar_batch(const hx::Target& target, const std::vector<uintptr_t>& addresses,
                               hx::ScanType type, std::string_view text, size_t& successes,
                               size_t& failures, std::string* error) {
    successes = failures = 0;
    uint8_t bytes[8] = {};
    if (!valid_scan_type(type)) return input_error(error, "invalid scalar type");
    if (!hx::parse_typed_value(type, text, bytes, error)) return false;
    const size_t size = hx::type_size(type);
    for (uintptr_t address : addresses) {
        uintptr_t at = 0;
        if (checked_span(address, 0, size, at) && target.write(at, bytes, size)) ++successes;
        else ++failures;
    }
    if (failures && error) *error = "one or more address spans or writes failed";
    return true;
}

void add_cheat_from(App& app, uintptr_t addr, int type) {
    Cheat c;
    c.addr = addr;
    c.type = type;
    std::string cur = app.target.attached() ? fmtValueAt(app.target, addr, scanTypeOf(type)) : "0";
    snprintf(c.value, sizeof(c.value), "%s", cur.c_str());
    snprintf(c.label, sizeof(c.label), "cheat %zu", app.cheats.size() + 1);
    app.cheats.push_back(c);
    app.addlog("added cheat @ " + std::string([&] { char b[20]; snprintf(b, 20, "%llX", (unsigned long long)addr); return std::string(b); }()));
}

ImVec4 accent_color(int /*a*/) {
    // The brand violet is fixed across every theme; the old accent selector is
    // gone, but call sites still ask for "the accent".
    return hx::brand_accent();
}

std::vector<hx::ActiveScript> code_patch_owners(const App& app) {
    std::vector<hx::ActiveScript> busy = hx::armed_code_patches(app.target, app.cheats);
    busy.insert(busy.end(), app.aaActive.begin(), app.aaActive.end());
    hx::ActiveScript dis;
    dis.name = "Disasm patch list";
    for (const auto& p : app.patches) dis.restore.push_back({p.addr, p.orig});
    if (!dis.restore.empty()) busy.push_back(std::move(dis));
    return busy;
}

void disassemble_at(App& app, uintptr_t a) {
    app.disasmLines.clear();
    app.disasmMeta.clear();
    app.disasmTarget.clear();
    app.disasmLast = a;
    snprintf(app.disasmAddr, sizeof(app.disasmAddr), "%llX", (unsigned long long)a);
    if (!a || !app.target.attached()) return;
    uint8_t code[256];
    size_t have = 0;
    for (size_t chunk = 256; chunk >= 16; chunk -= 16)
        if (app.target.read(a, code, chunk)) { have = chunk; break; }
    if (!have) { app.addlog("disasm: read failed @ " + std::string(app.disasmAddr)); return; }
    ZydisDecoder dec;
    ZydisFormatter fmt;
    ZydisDecoderInit(&dec, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    ZydisFormatterInit(&fmt, ZYDIS_FORMATTER_STYLE_INTEL);
    size_t off = 0;
    for (int i = 0; i < 48 && off < have; ++i) {
        ZydisDecodedInstruction ins;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, code + off, have - off, &ins, ops))) break;
        char text[256];
        ZydisFormatterFormatInstruction(&fmt, &ins, ops, ins.operand_count_visible,
                                        text, sizeof(text), a + off, ZYAN_NULL);
        std::string bytes;
        for (int b = 0; b < ins.length; ++b) {
            char hb[8];
            snprintf(hb, sizeof(hb), "%02X ", code[off + b]);
            bytes += hb;
        }
        char line[400];
        snprintf(line, sizeof(line), "%016llX  %-22s %s", (unsigned long long)(a + off), bytes.c_str(), text);
        uintptr_t tgt = 0;
        for (int k = 0; k < ins.operand_count_visible; ++k) {
            if (ops[k].type == ZYDIS_OPERAND_TYPE_IMMEDIATE && ops[k].imm.is_relative) {
                ZyanU64 abs = 0;
                if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&ins, &ops[k], a + off, &abs))) tgt = (uintptr_t)abs;
                break;
            }
        }
        app.disasmLines.push_back(line);
        app.disasmMeta.push_back({a + off, ins.length});
        app.disasmTarget.push_back(tgt);
        off += ins.length;
    }
}

static std::wstring xref_file(const App& app) {
    if (!app.projectXrefPath.empty()) return app.projectXrefPath;
    std::string name = "hexforge_xrefs";
    std::string clean = hx::canonical_exe_name(app.attachedName);
    if (!clean.empty()) {
        for (char c : clean) {
            const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                            (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
            name.push_back(ok ? c : '_');
        }
    }
    return exe_dir() + widen(name + ".hxx");
}

hx::XrefBuildStamp module_stamp(const hx::Target& target, const hx::ModuleEntry& m) {
    hx::XrefBuildStamp stamp;
    uint8_t dos[64] = {};
    if (!target.read(m.base, dos, sizeof(dos))) return stamp;
    uint32_t lfanew = 0;
    memcpy(&lfanew, dos + 0x3C, 4);
    if (lfanew < 0x40 || lfanew > 0x1000) return stamp;
    uint8_t nt[264] = {};
    if (!target.read(m.base + lfanew, nt, sizeof(nt))) return stamp;
    if (memcmp(nt, "PE\0\0", 4) != 0) return stamp;
    // TimeDateStamp is at nt+8; OptionalHeader starts at nt+24, CheckSum at
    // optional+64, SizeOfImage at optional+56.
    memcpy(&stamp.timestamp, nt + 8, 4);
    memcpy(&stamp.checksum, nt + 24 + 64, 4);
    memcpy(&stamp.imageSize, nt + 24 + 56, 4);
    stamp.known = true;
    return stamp;
}

void xref_load(App& app) {
    std::string bytes;
    const std::wstring path = xref_file(app);
    if (!hx::read_file(path, hx::XrefStore::kMaxFileBytes, bytes, nullptr)) {
        app.xrefs.clear();
        app.xrefStale.clear();
        app.xrefLoaded = true;
        return;
    }
    hx::XrefStore loaded;
    std::string error;
    if (!hx::XrefStore::parse(bytes, loaded, &error)) {
        app.addlog("annotations not loaded (" + error + "); file left untouched");
        app.xrefs.clear();
        app.xrefStale.clear();
        app.xrefLoaded = true;
        return;
    }
    app.xrefs = std::move(loaded);
    // Record the live build stamps so a later save keeps them, then report any
    // module whose recorded build differs from what is loaded now.
    std::map<std::wstring, hx::XrefBuildStamp> live;
    for (const auto& m : app.modules) {
        std::wstring key = m.name;
        for (wchar_t& c : key) c = (wchar_t)towlower(c);
        live[key] = module_stamp(app.target, m);
    }
    app.xrefStale = app.xrefs.stale_modules(live);
    app.xrefLoaded = true;
    app.addlog("annotations loaded: " + std::to_string(app.xrefs.entry_count()) + " entries" +
               (app.xrefStale.empty() ? std::string() : ", " +
                std::to_string(app.xrefStale.size()) + " module(s) are a different build"));
}

void xref_save(App& app) {
    // Refresh the stamp of every module we have annotations for, using the live
    // image, so a save always describes the build the annotations were made on.
    for (const auto& m : app.modules) {
        if (app.xrefs.entries_for(m.name).empty()) continue;
        app.xrefs.set_module(m.name, module_stamp(app.target, m), nullptr);
    }
    std::string error;
    if (!hx::save_file(xref_file(app), app.xrefs.serialize(), &error)) {
        app.addlog("annotations not saved: " + error);
        return;
    }
    app.addlog("annotations saved: " + std::to_string(app.xrefs.entry_count()) + " entries");
}

std::wstring widen(const std::string& s) {
    return u2w(s);
}

std::string pick_file(bool save, const wchar_t* filter, const wchar_t* defExt,
                      const wchar_t* initialName) {
    wchar_t buf[MAX_PATH] = L"";
    if (initialName && *initialName) wcsncpy_s(buf, initialName, _TRUNCATE);
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = defExt;
    ofn.Flags = OFN_NOCHANGEDIR | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST);
    BOOL ok = save ? GetSaveFileNameW(&ofn) : GetOpenFileNameW(&ofn);
    if (!ok) return "";
    return w2u(buf);
}

std::string read_whole_file(const std::wstring& path) {
    std::string text;
    if (!hx::read_file(path, 1u << 20, text)) return {};
    return text;
}

void save_settings(App& app) {
    std::wstring path = exe_dir() + L"hexforge.ini";
    char text[1024];
    int count = snprintf(text, sizeof(text),
        "theme=%s\nwritableOnly=%d\nluaRunOnConnect=%d\nexpertMode=%d\nluaScriptPath=%s\nsnapshotCapMb=%zu\ntraceRingCap=%d\nscanCapMillions=%d\n",
        hx::theme_slug(app.theme), app.writableOnly ? 1 : 0, app.luaRunOnConnect ? 1 : 0,
        app.expertMode ? 1 : 0, app.luaScriptPath, app.snapshotCapMb, app.traceRingCap, app.scanCapMillions);
    std::string error;
    if (count < 0 || (size_t)count >= sizeof(text) ||
        !hx::save_file(path, std::string_view(text, (size_t)count), &error))
        app.addlog("settings save failed: " + (error.empty() ? "could not serialize settings" : error));
}

void StyleHexforge(hx::ThemeId theme) {
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 8.0f;
    s.FrameRounding = 5.0f;
    s.GrabRounding = 4.0f;
    s.TabRounding = 5.0f;
    s.ChildRounding = 6.0f;
    s.PopupRounding = 7.0f;
    s.FrameBorderSize = 1.0f;
    s.ChildBorderSize = 1.0f;
    s.PopupBorderSize = 1.0f;
    s.WindowPadding = ImVec2(14.0f, 12.0f);
    s.FramePadding = ImVec2(10.0f, 5.0f);
    s.ItemSpacing = ImVec2(8.0f, 6.0f);
    s.ItemInnerSpacing = ImVec2(6.0f, 4.0f);
    s.CellPadding = ImVec2(8.0f, 5.0f);
    s.ScrollbarSize = 12.0f;
    hx::apply_theme(theme);
}

void ui_section_header(const char* title, const char* subtitle) {
    ImGui::Spacing();
    const hx::Theme& t = hx::active_theme();
    ImGui::TextColored(t.text, "%s", title ? title : "");
    if (subtitle && subtitle[0]) {
        ImGui::SameLine(0.0f, 10.0f);
        ImGui::TextDisabled("%s", subtitle);
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    const ImVec4 ac = hx::brand_accent();
    dl->AddLine(ImVec2(p.x, p.y), ImVec2(p.x + 28.0f, p.y),
                ImGui::GetColorU32(ImVec4(ac.x, ac.y, ac.z, 0.85f)), 2.0f);
    dl->AddLine(ImVec2(p.x + 30.0f, p.y), ImVec2(p.x + (w > 30.0f ? w : 30.0f), p.y),
                ImGui::GetColorU32(t.border), 1.0f);
    ImGui::Dummy(ImVec2(0.0f, 5.0f));
}

bool ui_primary_button(const char* label, const ImVec2& size) {
    const ImVec4 ac = hx::brand_accent();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(ac.x, ac.y, ac.z, 0.92f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(
        ac.x + (1.0f - ac.x) * 0.16f, ac.y + (1.0f - ac.y) * 0.16f, ac.z + (1.0f - ac.z) * 0.16f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ac);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.98f, 0.98f, 1.0f, 1.0f));
    const bool clicked = ImGui::Button(label, size);
    ImGui::PopStyleColor(4);
    return clicked;
}

bool ui_danger_button(const char* label, const ImVec2& size) {
    const hx::Theme& t = hx::active_theme();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(t.error.x * 0.45f, t.error.y * 0.28f, t.error.z * 0.28f, 0.90f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(t.error.x * 0.72f, t.error.y * 0.36f, t.error.z * 0.36f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, t.error);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.94f, 0.94f, 1.0f));
    const bool clicked = ImGui::Button(label, size);
    ImGui::PopStyleColor(4);
    return clicked;
}

void ui_empty_state(const char* headline, const char* hint) {
    const hx::Theme& t = hx::active_theme();
    ImGui::Dummy(ImVec2(0.0f, 14.0f));
    ImGui::Indent(12.0f);
    ImGui::TextColored(t.text, "%s", headline ? headline : "");
    if (hint && hint[0]) {
        ImGui::Spacing();
        ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + 560.0f);
        ImGui::TextDisabled("%s", hint);
        ImGui::PopTextWrapPos();
    }
    ImGui::Unindent(12.0f);
}

void ui_disabled_tooltip(const char* reason) {
    if (reason && reason[0] && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", reason);
}
