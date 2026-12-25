// update_check.cpp — WinHTTP HTTPS-only update check & topmost window toggle.
#include "update_check.hpp"

#include <winhttp.h>
#include <shellapi.h>

#include <cctype>
#include <cstdio>
#include <vector>

#pragma comment(lib, "winhttp.lib")

namespace hx {

bool parse_semver(const std::string& text, int& major, int& minor, int& patch) {
    size_t i = 0;
    while (i < text.size() && std::isspace((unsigned char)text[i])) ++i;
    if (i < text.size() && (text[i] == 'v' || text[i] == 'V')) ++i;
    auto readNum = [&](int& out) -> bool {
        if (i >= text.size() || !std::isdigit((unsigned char)text[i])) return false;
        long long v = 0;
        while (i < text.size() && std::isdigit((unsigned char)text[i])) {
            v = v * 10 + (text[i] - '0');
            if (v > 999999) return false;
            ++i;
        }
        out = (int)v;
        return true;
    };
    int a = 0, b = 0, c = 0;
    if (!readNum(a)) return false;
    if (i < text.size() && text[i] == '.') {
        ++i;
        if (!readNum(b)) return false;
        if (i < text.size() && text[i] == '.') {
            ++i;
            if (!readNum(c)) return false;
        }
    }
    major = a; minor = b; patch = c;
    return true;
}

int compare_semver(const std::string& a, const std::string& b) {
    int a1 = 0, a2 = 0, a3 = 0, b1 = 0, b2 = 0, b3 = 0;
    if (!parse_semver(a, a1, a2, a3) || !parse_semver(b, b1, b2, b3)) return 0;
    if (a1 != b1) return a1 < b1 ? -1 : 1;
    if (a2 != b2) return a2 < b2 ? -1 : 1;
    if (a3 != b3) return a3 < b3 ? -1 : 1;
    return 0;
}

static bool extract_json_string_field(const std::string& json, const char* key, std::string& out) {
    const std::string needle = std::string("\"") + key + "\"";
    size_t pos = 0;
    while ((pos = json.find(needle, pos)) != std::string::npos) {
        pos += needle.size();
        while (pos < json.size() && std::isspace((unsigned char)json[pos])) ++pos;
        if (pos >= json.size() || json[pos] != ':') continue;
        ++pos;
        while (pos < json.size() && std::isspace((unsigned char)json[pos])) ++pos;
        if (pos >= json.size() || json[pos] != '"') continue;
        ++pos;
        std::string val;
        while (pos < json.size() && json[pos] != '"' && val.size() < 512) {
            if (json[pos] == '\\' && pos + 1 < json.size()) {
                ++pos;
                if (json[pos] == '/' || json[pos] == '"' || json[pos] == '\\')
                    val.push_back(json[pos]);
            } else {
                val.push_back(json[pos]);
            }
            ++pos;
        }
        if (pos < json.size() && json[pos] == '"') {
            out = std::move(val);
            return true;
        }
    }
    return false;
}

bool extract_github_release_info(const std::string& json,
                                 std::string& tagOut,
                                 std::string& htmlUrlOut) {
    std::string tag, html;
    if (!extract_json_string_field(json, "tag_name", tag) || tag.empty()) return false;
    extract_json_string_field(json, "html_url", html);
    tagOut = std::move(tag);
    htmlUrlOut = std::move(html);
    return true;
}

static std::string normalize_release_api_url(const std::string& input) {
    if (input.rfind("https://api.github.com/", 0) == 0) return input;
    const std::string gh = "https://github.com/";
    if (input.rfind(gh, 0) == 0) {
        std::string rest = input.substr(gh.size());
        while (!rest.empty() && rest.back() == '/') rest.pop_back();
        size_t s1 = rest.find('/');
        if (s1 != std::string::npos) {
            size_t s2 = rest.find('/', s1 + 1);
            std::string ownerRepo = (s2 == std::string::npos) ? rest : rest.substr(0, s2);
            if (!ownerRepo.empty())
                return "https://api.github.com/repos/" + ownerRepo + "/releases/latest";
        }
    }
    return input;
}

UpdateCheckResult check_for_update_https(const std::string& url,
                                         const std::string& currentVersion) {
    UpdateCheckResult res;
    res.state = UpdateState::Error;
    if (url.rfind("https://", 0) != 0) {
        res.message = "update URL must use https://";
        return res;
    }
    const std::string apiUrl = normalize_release_api_url(url);
    std::wstring wurl(apiUrl.begin(), apiUrl.end());

    URL_COMPONENTSW uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {};
    wchar_t path[1024] = {};
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath  = path; uc.dwUrlPathLength  = 1024;
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS) {
        res.message = "invalid https:// update URL";
        return res;
    }

    HINTERNET hSession = WinHttpOpen(L"HexForge-UpdateCheck/1.0",
                                     WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME,
                                     WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) {
        res.message = "WinHTTP session failed";
        return res;
    }
    WinHttpSetTimeouts(hSession, 5000, 5000, 5000, 5000);

    HINTERNET hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
    HINTERNET hRequest = hConnect
        ? WinHttpOpenRequest(hConnect, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                             WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
        : nullptr;

    std::string body;
    DWORD statusCode = 0;
    if (hRequest) {
        WinHttpAddRequestHeaders(hRequest, L"Accept: application/vnd.github+json\r\n",
                                 (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD);
        if (WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                               WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(hRequest, nullptr)) {
            DWORD sz = sizeof(statusCode);
            WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &sz, WINHTTP_NO_HEADER_INDEX);
            constexpr size_t kMaxResp = 256 * 1024;
            DWORD avail = 0;
            while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0 && body.size() < kMaxResp) {
                DWORD chunk = (avail > 8192) ? 8192 : avail;
                if (body.size() + chunk > kMaxResp) chunk = (DWORD)(kMaxResp - body.size());
                size_t oldSz = body.size();
                body.resize(oldSz + chunk);
                DWORD got = 0;
                if (!WinHttpReadData(hRequest, &body[oldSz], chunk, &got) || got == 0) {
                    body.resize(oldSz);
                    break;
                }
                body.resize(oldSz + got);
            }
        }
    }
    if (hRequest) WinHttpCloseHandle(hRequest);
    if (hConnect) WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);

    if (statusCode != 200 || body.empty()) {
        res.message = statusCode ? ("HTTP " + std::to_string(statusCode) + " from update server")
                                 : "network request failed or timed out";
        return res;
    }

    std::string tag, htmlUrl;
    if (!extract_github_release_info(body, tag, htmlUrl)) {
        res.message = "could not parse latest release version";
        return res;
    }
    res.latestVersion = tag;
    res.releaseUrl = htmlUrl.empty() ? url : htmlUrl;
    const int cmp = compare_semver(currentVersion, tag);
    if (cmp < 0) {
        res.state = UpdateState::UpdateAvailable;
        res.message = "New version " + tag + " available (current: v" + currentVersion + ")";
    } else {
        res.state = UpdateState::UpToDate;
        res.message = "Up to date (v" + currentVersion + ")";
    }
    return res;
}

bool open_https_url(const std::string& url) {
    if (url.rfind("https://", 0) != 0) return false;
    std::wstring wurl(url.begin(), url.end());
    HINSTANCE r = ShellExecuteW(nullptr, L"open", wurl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return (intptr_t)r > 32;
}

void toggle_window_priority_front(HWND hwnd, bool& pinnedTopmost) {
    if (!hwnd || !IsWindow(hwnd)) return;
    const bool minimized = IsIconic(hwnd) != 0;
    const bool foreground = (GetForegroundWindow() == hwnd);
    if (!minimized && foreground && pinnedTopmost) {
        // Release topmost and minimize so focus returns cleanly to the game.
        SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        ShowWindow(hwnd, SW_MINIMIZE);
        pinnedTopmost = false;
        return;
    }
    if (minimized) ShowWindow(hwnd, SW_RESTORE);
    else ShowWindow(hwnd, SW_SHOW);
    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    SetForegroundWindow(hwnd);
    BringWindowToTop(hwnd);
    pinnedTopmost = true;
}

} // namespace hx
