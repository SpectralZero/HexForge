// fonts.cpp — load Inter and JetBrains Mono from assets/fonts next to the exe.
#include "fonts.hpp"

#include <windows.h>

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

} // namespace

void load_ui_fonts() {
    if (g_fonts.ui || g_fonts.code) return;   // once per process
    ImGuiIO& io = ImGui::GetIO();
    const std::wstring dir = exe_directory();
    if (dir.empty()) return;
    const std::string uiPath = utf8(dir + L"assets\\fonts\\Inter-Regular.ttf");
    const std::string codePath = utf8(dir + L"assets\\fonts\\JetBrainsMono-Regular.ttf");

    g_fonts.ui = io.Fonts->AddFontFromFileTTF(uiPath.c_str(), 14.0f);
    if (g_fonts.ui) io.FontDefault = g_fonts.ui;
    g_fonts.code = io.Fonts->AddFontFromFileTTF(codePath.c_str(), 13.0f);
    if (!g_fonts.code) g_fonts.code = g_fonts.ui;
}

const UiFonts& ui_fonts() { return g_fonts; }

} // namespace hx
