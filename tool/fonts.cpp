// fonts.cpp — load Inter and JetBrains Mono. Resource-first (embedded RCDATA
// for exported trainers, ADR-035), disk fallback for the Studio.
#include "fonts.hpp"
#include "embedded_runtime.hpp"

#include <windows.h>

#include <cstring>
#include <string>

namespace hx {
namespace {

UiFonts g_fonts;

std::wstring exe_directory() {
    wchar_t path[MAX_PATH]{};
    const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!n || n == MAX_PATH) return {};
    wchar_t* slash = wcsrchr(path, L'\\');
    if (!slash) return {};
    *slash = L'\0';
    return std::wstring(path) + L"\\";
}

std::string utf8(const std::wstring& text) {
    if (text.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), (int)text.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), (int)text.size(), out.data(), n, nullptr, nullptr);
    return out;
}

ImFont* add_from_memory(int resourceId, float size) {
    EmbeddedBytes bytes;
    if (!embedded_resource(resourceId, bytes) || !bytes.size) return nullptr;
    ImFontConfig cfg;
    cfg.FontDataOwnedByAtlas = false;   // RCDATA lives in the module image
    return ImGui::GetIO().Fonts->AddFontFromMemoryTTF(const_cast<uint8_t*>(bytes.data),
                                                     (int)bytes.size, size, &cfg);
}

} // namespace

void load_ui_fonts() {
    if (g_fonts.ui || g_fonts.code) return;   // once per process
    ImGuiIO& io = ImGui::GetIO();

    // Resource-first: an exported trainer (and any build with the RCDATA font
    // resources) never depends on an assets folder. Disk next to the exe is the
    // Studio fallback, then ImGui's built-in font.
    g_fonts.ui = add_from_memory(kResInterFont, 14.0f);
    if (g_fonts.ui) io.FontDefault = g_fonts.ui;
    g_fonts.code = add_from_memory(kResMonoFont, 13.0f);

    if (!g_fonts.ui || !g_fonts.code) {
        const std::wstring dir = exe_directory();
        if (!dir.empty()) {
            if (!g_fonts.ui) {
                const std::string uiPath = utf8(dir + L"assets\\fonts\\Inter-Regular.ttf");
                g_fonts.ui = io.Fonts->AddFontFromFileTTF(uiPath.c_str(), 14.0f);
                if (g_fonts.ui) io.FontDefault = g_fonts.ui;
            }
            if (!g_fonts.code) {
                const std::string codePath = utf8(dir + L"assets\\fonts\\JetBrainsMono-Regular.ttf");
                g_fonts.code = io.Fonts->AddFontFromFileTTF(codePath.c_str(), 13.0f);
            }
        }
    }
    if (!g_fonts.code) g_fonts.code = g_fonts.ui;
}

const UiFonts& ui_fonts() { return g_fonts; }

} // namespace hx
